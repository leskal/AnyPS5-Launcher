#include "core/SaveSync.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <iterator>
#include <map>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/FileOps.hpp"
#include "core/SaveBackup.hpp"
#include "core/Utf8.hpp"

namespace launcher {

namespace {

using Roots = std::vector<std::pair<std::string, std::filesystem::path>>;

// File times on network shares and FAT drives are coarse: two seconds apart counts as equal.
constexpr std::int64_t Tolerance = 2000;

// In the sync folder beside the saves: the files the last push left there. Another PC
// can tell by it that the cloud has brought all of them, and nothing older, before it
// takes a missing file for a deleted one.
constexpr const char* SyncListName = "anyps5-sync.json";

struct FileState {
    std::uint64_t size = 0;
    std::int64_t time = 0;  // Unix milliseconds
};
using Files = std::map<std::string, FileState>;  // "_sd/SAVE0/data" -> its state

// Throws when a folder can't be read: its files would look deleted.
Files ListFiles(const Roots& roots) {
    Files files;
    for (const auto& [name, root] : roots) {
        if (!FolderThere(root)) continue;
        for (const auto& entry : EntriesUnder(root)) {
            if (!entry.is_regular_file()) continue;
            files[name + "/" + ToUtf8(entry.path().lexically_relative(root).generic_u8string())] = {entry.file_size(), UnixMilliseconds(entry.last_write_time())};
        }
    }
    return files;
}

bool Same(const Files& a, const Files& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const auto& x, const auto& y) {
        const auto apart = x.second.time - y.second.time;
        return x.first == y.first && x.second.size == y.second.size && apart <= Tolerance && apart >= -Tolerance;
    });
}

std::optional<std::int64_t> Newest(const Files& files) {
    std::optional<std::int64_t> newest;
    for (const auto& [name, state] : files) {
        if (!newest || state.time > *newest) newest = state.time;
    }
    return newest;
}

nlohmann::json ToJson(const Files& files) {
    auto list = nlohmann::json::object();
    for (const auto& [name, state] : files) list[name] = {{"size", state.size}, {"time", state.time}};
    return list;
}

std::optional<Files> FilesFrom(const nlohmann::json& document, const char* key) {
    if (!document.is_object() || !document.contains(key) || !document[key].is_object()) return std::nullopt;
    Files files;
    for (const auto& [name, item] : document[key].items()) {
        if (!item.is_object() || !item.contains("size") || !item.contains("time") || !item["size"].is_number_unsigned() || !item["time"].is_number_integer()) return std::nullopt;
        files[name] = {item["size"].get<std::uint64_t>(), item["time"].get<std::int64_t>()};
    }
    return files;
}

nlohmann::json ReadJson(const std::filesystem::path& file) {
    try {
        if (const auto text = ReadFileIfThere(file)) return nlohmann::json::parse(*text, nullptr, false);
    } catch (const std::exception&) {
        // Without it the newest side wins.
    }
    return {};
}

void WriteJson(const std::filesystem::path& file, const nlohmann::json& document) {
    std::filesystem::create_directories(file.parent_path());
    WriteFileAtomically(file, document.dump(1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n");
}

// Both sides as the last sync left them, kept with the profile. What differs from it now changed since.
struct LastSync {
    Files local;
    Files remote;
};

std::filesystem::path LastSyncFile(const Layout& layout, std::string_view serial) {
    return layout.Profile() / "sync" / (std::string(serial) + ".json");
}

std::optional<LastSync> ReadLastSync(const Layout& layout, std::string_view serial, const std::filesystem::path& folder) {
    const auto document = ReadJson(LastSyncFile(layout, serial));
    if (!document.is_object() || !document.contains("folder") || document["folder"] != ToUtf8(folder)) return std::nullopt;  // another sync folder
    auto local = FilesFrom(document, "local");
    auto remote = FilesFrom(document, "remote");
    if (!local || !remote) return std::nullopt;
    return LastSync{std::move(*local), std::move(*remote)};
}

void WriteLastSync(const Layout& layout, std::string_view serial, const std::filesystem::path& folder, const LastSync& last) {
    WriteJson(LastSyncFile(layout, serial), {{"version", 1}, {"folder", ToUtf8(folder)}, {"local", ToJson(last.local)}, {"remote", ToJson(last.remote)}});
}

// The same folders as SaveRoots, in the same order: <sync folder>/<profile>/<serial>/<name>.
Roots RemoteRoots(const Layout& layout, std::string_view serial, const std::filesystem::path& folder) {
    Roots roots;
    for (const auto& [name, local] : SaveRoots(layout, serial)) roots.emplace_back(name, folder / name);
    return roots;
}

// Copies the files under each root of from into the same root of to, keeping
// their times, through "<to>.partial" so a half-copied folder is never used.
void CopyRoots(const Roots& from, const Roots& to, JobControl& control) {
    for (std::size_t i = 0; i < from.size(); ++i) {
        const auto& source = from[i].second;
        const auto& target = to[i].second;
        auto partial = target;
        partial += ".partial";
        // RemoveTree and CopyDate, here and below: on Windows std::filesystem can't delete
        // a read-only file or set its date.
        RemoveTree(partial);
        if (FolderThere(source)) {
            for (const auto& entry : EntriesUnder(source)) {
                ThrowIfCancelled(control);
                const auto destination = partial / entry.path().lexically_relative(source);
                if (entry.is_directory()) {
                    std::filesystem::create_directories(destination);
                } else if (entry.is_regular_file()) {
                    std::filesystem::create_directories(destination.parent_path());
                    std::filesystem::copy_file(entry.path(), destination, std::filesystem::copy_options::overwrite_existing);
                    if (!CopyDate(entry.path(), destination)) throw std::runtime_error("cannot set the date of " + ToUtf8(destination));
                    control.Advance(entry.file_size());
                }
            }
        }
        RemoveTree(target);
        if (std::filesystem::exists(partial)) {
            std::filesystem::create_directories(target.parent_path());
            std::filesystem::rename(partial, target);
        }
    }
}

enum class Winner { Neither, Local, Remote };

Winner NewestWins(const Files& local, const Files& remote) {
    const auto here = Newest(local);
    const auto there = Newest(remote);
    if (!there) return here ? Winner::Local : Winner::Neither;
    if (!here || *there > *here + Tolerance) return Winner::Remote;
    return *here > *there + Tolerance ? Winner::Local : Winner::Neither;
}

// A game's saves on this PC and in the sync folder.
struct Sides {
    std::filesystem::path folder;
    Roots localRoots;
    Roots remoteRoots;
    Files local;
    Files remote;
    std::optional<LastSync> last;
};

Sides ReadSides(const Layout& layout, std::string_view serial, const std::filesystem::path& syncRoot) {
    Sides sides;
    sides.folder = SyncFolderFor(syncRoot, layout, serial);
    sides.localRoots = SaveRoots(layout, serial);
    sides.remoteRoots = RemoteRoots(layout, serial, sides.folder);
    sides.local = ListFiles(sides.localRoots);
    sides.remote = ListFiles(sides.remoteRoots);
    sides.last = ReadLastSync(layout, serial, sides.folder);
    return sides;
}

// Both sides are the same but the note doesn't say so: there is none, or the last sync
// couldn't write it. Without it a save deleted next would look like one changed on both sides.
void NoteWhenSame(const Layout& layout, std::string_view serial, const Sides& sides) {
    if (!Same(sides.local, sides.remote) || (sides.local.empty() && !sides.last)) return;
    if (sides.last && Same(sides.local, sides.last->local) && Same(sides.remote, sides.last->remote)) return;
    WriteLastSync(layout, serial, sides.folder, {sides.local, sides.remote});
}

Winner WhoWins(const Sides& sides) {
    // No save folders at all (a new PC, a cleaned profile) isn't the same as saves deleted from them.
    const bool foldersHere = std::any_of(sides.localRoots.begin(), sides.localRoots.end(), [](const auto& root) { return FolderThere(root.second); });
    if (!foldersHere) return sides.remote.empty() ? Winner::Neither : Winner::Remote;
    if (!sides.last) return NewestWins(sides.local, sides.remote);
    const bool localChanged = !Same(sides.local, sides.last->local);
    const bool remoteChanged = !Same(sides.remote, sides.last->remote);
    if (!localChanged && !remoteChanged) return Winner::Neither;
    if (!remoteChanged) return Winner::Local;
    if (!localChanged) {
        const auto pushed = FilesFrom(ReadJson(sides.folder / SyncListName), "files");
        if (pushed && Same(*pushed, sides.remote)) return Winner::Remote;
    }
    return NewestWins(sides.local, sides.remote);  // both changed, or the sync folder isn't complete
}

}

std::filesystem::path SyncFolderFor(const std::filesystem::path& syncRoot, const Layout& layout, std::string_view serial) {
    return syncRoot / FromUtf8(layout.profile) / std::string(serial);
}

void RememberSync(const Layout& layout, std::string_view serial, const std::filesystem::path& syncRoot) {
    NoteWhenSame(layout, serial, ReadSides(layout, serial, syncRoot));
}

void PruneSyncBackups(const Layout& layout, std::string_view serial, std::size_t keep, const std::filesystem::path& made) {
    struct Zip {
        std::string stamp;
        int number = 1;  // of those made in the same second: the second one's name ends in "-2"
        std::filesystem::path file;
    };
    std::vector<Zip> zips;
    std::error_code error;
    for (std::filesystem::directory_iterator it(SaveBackupFolder(layout, serial), error), end; !error && it != end; it.increment(error)) {
        const auto name = ToUtf8(it->path().filename());
        Zip zip{std::string(StampOf(name)), 1, it->path()};
        if (zip.stamp.empty() || !name.ends_with(".zip")) continue;
        auto rest = std::string_view(name).substr(zip.stamp.size());
        rest.remove_suffix(4);
        // Exactly the names ZipFolders gives: one that only looks like them isn't ours to delete.
        constexpr std::string_view Kinds[] = {"-before-sync", "-sync-folder"};
        const auto kind = std::find_if(std::begin(Kinds), std::end(Kinds), [&](std::string_view each) { return rest.starts_with(each); });
        if (kind == std::end(Kinds)) continue;
        rest.remove_prefix(kind->size());
        if (!rest.empty()) {
            if (rest.front() != '-') continue;
            const auto [last, failure] = std::from_chars(rest.data() + 1, rest.data() + rest.size(), zip.number);
            if (failure != std::errc() || last != rest.data() + rest.size() || zip.number < 2 || rest[1] == '0') continue;
        }
        zips.push_back(std::move(zip));
    }
    if (error || zips.size() <= keep) return;
    std::sort(zips.begin(), zips.end(), [](const Zip& a, const Zip& b) { return std::tie(a.stamp, a.number, a.file) > std::tie(b.stamp, b.number, b.file); });
    for (std::size_t i = keep; i < zips.size(); ++i) {
        if (zips[i].file.filename() != made.filename()) std::filesystem::remove(zips[i].file, error);
    }
}

SyncResult PullSaves(const Layout& layout, std::string_view serial, const std::filesystem::path& syncRoot, JobControl& control) {
    SyncResult result;
    const auto sides = ReadSides(layout, serial, syncRoot);
    if (WhoWins(sides) != Winner::Remote || Same(sides.local, sides.remote)) {
        NoteWhenSame(layout, serial, sides);
        return result;
    }
    if (!sides.local.empty()) result.backup = ZipFolders(sides.localRoots, SaveBackupFolder(layout, serial), "-before-sync", control);
    CopyRoots(sides.remoteRoots, sides.localRoots, control);
    WriteLastSync(layout, serial, sides.folder, {ListFiles(sides.localRoots), sides.remote});
    if (result.backup) PruneSyncBackups(layout, serial, KeptSyncBackups, *result.backup);
    result.action = SyncResult::Action::Pulled;
    return result;
}

SyncResult PushSaves(const Layout& layout, std::string_view serial, const std::filesystem::path& syncRoot, JobControl& control) {
    SyncResult result;
    const auto sides = ReadSides(layout, serial, syncRoot);
    if (WhoWins(sides) != Winner::Local || Same(sides.local, sides.remote)) {
        NoteWhenSame(layout, serial, sides);
        return result;
    }
    if (!sides.remote.empty()) result.backup = ZipFolders(sides.remoteRoots, SaveBackupFolder(layout, serial), "-sync-folder", control);
    CopyRoots(sides.localRoots, sides.remoteRoots, control);
    const auto pushed = ListFiles(sides.remoteRoots);
    WriteLastSync(layout, serial, sides.folder, {sides.local, pushed});
    WriteJson(sides.folder / SyncListName, {{"version", 1}, {"files", ToJson(pushed)}});
    if (result.backup) PruneSyncBackups(layout, serial, KeptSyncBackups, *result.backup);
    result.action = SyncResult::Action::Pushed;
    return result;
}

}
