#include "core/SaveBackup.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <stdexcept>
#include <system_error>
#include <tuple>
#include <utility>

#include "core/FileOps.hpp"
#include "core/Utf8.hpp"
#include "core/ZipStore.hpp"

namespace launcher {

namespace {

// Every file under roots; throws when one of the folders can't be read, so a backup never leaves files out unnoticed.
std::vector<std::pair<std::string, std::filesystem::path>> FilesUnder(const std::vector<std::pair<std::string, std::filesystem::path>>& roots) {
    std::vector<std::pair<std::string, std::filesystem::path>> files;
    for (const auto& [name, root] : roots) {
        if (!FolderThere(root)) continue;
        for (const auto& entry : EntriesUnder(root)) {
            std::error_code error;
            if (!entry.is_regular_file(error)) continue;
            auto relative = ToUtf8(entry.path().lexically_relative(root));
            std::replace(relative.begin(), relative.end(), '\\', '/');
            files.emplace_back(name + "/" + relative, entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::vector<std::pair<std::string, std::filesystem::path>> FilesIn(const Layout& layout, std::string_view serial) {
    return FilesUnder(SaveRoots(layout, serial));
}

std::string Stamp() {
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%d_%H-%M-%S", &local);
    return text;
}

}

bool SafeZipName(const std::string& name) {
    if (name.empty() || name.front() == '/' || name.find('\\') != std::string::npos || name.find(':') != std::string::npos) return false;
    std::size_t start = 0;
    while (start <= name.size()) {
        auto end = name.find('/', start);
        if (end == std::string::npos) end = name.size();
        const auto part = name.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = end + 1;
    }
    return true;
}

std::vector<std::pair<std::string, std::filesystem::path>> SaveRoots(const Layout& layout, std::string_view serial) {
    return {{"_sd", layout.Saves(serial) / "_sd"}, {"_sd_mem", layout.Saves(serial) / "_sd_mem"}, {"_sd_backup", layout.Saves(serial) / "_sd_backup"},
            {"_trophy", layout.Trophies(serial)}};
}

std::filesystem::path SaveBackupFolder(const Layout& layout, std::string_view serial) {
    return layout.userdata / "backups" / FromUtf8(layout.profile) / std::string(serial);
}

bool HasSaves(const Layout& layout, std::string_view serial) {
    try {
        return !FilesIn(layout, serial).empty();
    } catch (const std::exception&) {
        return true;  // something is there that can't be read: whoever backs it up says so
    }
}

std::filesystem::path ZipFolders(const std::vector<std::pair<std::string, std::filesystem::path>>& roots, const std::filesystem::path& folder,
                                 const std::string& suffix, JobControl& control) {
    std::filesystem::create_directories(folder);
    const auto stamp = Stamp();
    auto target = folder / (stamp + suffix + ".zip");
    for (int n = 2; std::filesystem::exists(target); ++n) target = folder / (stamp + suffix + "-" + std::to_string(n) + ".zip");
    ZipFoldersTo(roots, target, control);
    return target;
}

void ZipFoldersTo(const std::vector<std::pair<std::string, std::filesystem::path>>& roots, const std::filesystem::path& target, JobControl& control) {
    ZipFilesTo(FilesUnder(roots), target, control);
}

void ZipFilesTo(const std::vector<std::pair<std::string, std::filesystem::path>>& files, const std::filesystem::path& target, JobControl& control) {
    if (files.empty()) throw std::runtime_error("there is nothing to back up");
    std::uint64_t total = 0;
    std::error_code error;
    for (const auto& [name, file] : files) total += std::filesystem::file_size(file, error);
    control.SetTotal(control.Total() + total * 2 + 1);  // copying in, then reading it all back
    auto partial = target;
    partial += ".partial";
    try {
        // Each file's size and MD5, taken from the original as it is copied in.
        struct Copied {
            std::string name;
            std::uint64_t size = 0;
            std::string md5;
        };
        std::vector<Copied> copied;
        {
            ZipWriter writer(partial);
            for (const auto& [name, file] : files) {
                const auto md5 = writer.AddFile(name, file, control);
                copied.push_back({name, std::filesystem::file_size(file, error), md5});
                if (error) throw std::system_error(error, "cannot read " + ToUtf8(file));
            }
            writer.Finish();
        }
        // A backup that can't be read back is no backup: every file read back from the
        // zip on the disk, its CRC-32 checked and its MD5 compared with the original's.
        {
            ZipReader check(partial);
            if (check.Entries().size() != copied.size()) {
                throw std::runtime_error("the backup zip holds " + std::to_string(check.Entries().size()) + " files instead of " + std::to_string(copied.size()));
            }
            for (const auto& file : copied) {
                const auto* entry = check.Find(file.name);
                if (entry == nullptr) throw std::runtime_error(file.name + " is missing from the backup zip");
                if (entry->size != file.size) throw std::runtime_error(file.name + " has " + std::to_string(entry->size) + " bytes in the backup zip instead of " + std::to_string(file.size));
                if (check.Md5Of(*entry, control) != file.md5) throw std::runtime_error(file.name + " in the backup zip isn't the same as the original");
            }
        }
        // The user may pick an existing file to overwrite: it goes only once the new one reads back.
        std::filesystem::remove(target, error);
        RenameNew(partial, target);
    } catch (...) {
        std::filesystem::remove(partial, error);
        throw;
    }
    control.Advance(1);
}

namespace {

// The games a profile has anything saved for.
std::vector<std::string> SavedGames(const Layout& layout) {
    std::vector<std::string> serials;
    std::error_code error;
    for (const auto& folder : {layout.Profile() / "saves", layout.Profile() / "_trophy"}) {
        for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
            if (it->is_directory(error)) serials.push_back(ToUtf8(it->path().filename()));
        }
        error.clear();
    }
    std::sort(serials.begin(), serials.end());
    serials.erase(std::unique(serials.begin(), serials.end()), serials.end());
    std::erase_if(serials, [&](const std::string& serial) { return serial.ends_with(".restoring") || !HasSaves(layout, serial); });
    return serials;
}

}

SavesSummary SummarizeSaves(const std::filesystem::path& userdata, const std::vector<std::string>& profiles) {
    SavesSummary summary;
    for (const auto& profile : profiles) {
        const Layout layout{userdata, {}, profile};
        const auto serials = SavedGames(layout);
        if (serials.empty()) continue;
        ++summary.profiles;
        summary.games += static_cast<int>(serials.size());
        for (const auto& serial : serials) {
            try {
                for (const auto& [name, file] : FilesIn(layout, serial)) {
                    std::error_code error;
                    const auto size = std::filesystem::file_size(file, error);
                    if (!error) summary.bytes += size;
                }
            } catch (const std::exception&) {
                // Counted as a game without its size; the backup itself says what can't be read.
            }
        }
    }
    return summary;
}

AllSavesBackup BackUpAllSaves(const std::filesystem::path& userdata, const std::vector<std::string>& profiles, const std::filesystem::path& target,
                              JobControl& control) {
    AllSavesBackup result;
    std::vector<std::pair<std::string, std::filesystem::path>> roots;
    for (const auto& profile : profiles) {
        const Layout layout{userdata, {}, profile};
        std::vector<std::string> serials;
        for (const auto& folder : {layout.Profile() / "saves", layout.Profile() / "_trophy"}) {
            if (!FolderThere(folder)) continue;
            std::error_code error;
            for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
                std::error_code entryError;
                if (it->is_directory(entryError)) serials.push_back(ToUtf8(it->path().filename()));
            }
            if (error) throw std::system_error(error, "cannot read " + ToUtf8(folder));
        }
        std::sort(serials.begin(), serials.end());
        serials.erase(std::unique(serials.begin(), serials.end()), serials.end());
        bool any = false;
        for (const auto& serial : serials) {
            if (!HasSaves(layout, serial)) continue;
            for (const auto& [name, folder] : SaveRoots(layout, serial)) roots.emplace_back(profile + "/" + serial + "/" + name, folder);
            ++result.games;
            any = true;
        }
        if (any) ++result.profiles;
    }
    if (roots.empty()) throw std::runtime_error(profiles.size() == 1 ? "this profile has no saves yet" : "no profile has saves yet");
    ZipFoldersTo(roots, target, control);
    return result;
}

std::filesystem::path BackUpSaves(const Layout& layout, std::string_view serial, JobControl& control) {
    if (!HasSaves(layout, serial)) throw std::runtime_error("profile " + layout.profile + " has no saves or trophies of " + std::string(serial) + " yet");
    return ZipFolders(SaveRoots(layout, serial), SaveBackupFolder(layout, serial), "", control);
}

std::vector<SaveBackup> ListSaveBackups(const Layout& layout, std::string_view serial) {
    std::vector<SaveBackup> backups;
    std::error_code error;
    for (std::filesystem::directory_iterator it(SaveBackupFolder(layout, serial), error), end; !error && it != end; it.increment(error)) {
        if (!it->is_regular_file(error) || it->path().extension() != ".zip") continue;
        SaveBackup backup;
        backup.file = it->path();
        backup.size = it->file_size(error);
        auto stem = ToUtf8(it->path().stem());
        // 2026-11-24_19-42-10 -> 2026-11-24 19:42:10
        if (stem.size() >= 19 && stem[10] == '_') {
            backup.created = stem.substr(0, 10) + " " + stem.substr(11, 2) + ":" + stem.substr(14, 2) + ":" + stem.substr(17, 2);
        } else {
            backup.created = stem;
        }
        backups.push_back(std::move(backup));
    }
    std::sort(backups.begin(), backups.end(), [](const SaveBackup& a, const SaveBackup& b) { return a.file.filename() > b.file.filename(); });
    return backups;
}

namespace {

// One game's restore, its progress counted into control's total by the caller.
std::optional<std::filesystem::path> RestoreGame(const Layout& layout, std::string_view serial, ZipReader& reader, std::string_view prefix, JobControl& control) {
    const auto roots = SaveRoots(layout, serial);
    const auto staging = layout.Saves(serial).parent_path() / (std::string(serial) + ".restoring");
    std::error_code error;
    std::filesystem::remove_all(staging, error);

    // 1. Unpack the backup beside the saves, every file checked.
    try {
        for (const auto& entry : reader.Entries()) {
            if (!entry.name.starts_with(prefix)) continue;
            const auto name = entry.name.substr(prefix.size());
            if (!SafeZipName(entry.name) || !SafeZipName(name)) throw std::runtime_error("the backup holds an unsafe name: " + entry.name);
            const auto slash = name.find('/');
            const auto root = name.substr(0, slash);
            if (std::none_of(roots.begin(), roots.end(), [&](const auto& known) { return known.first == root; })) continue;
            const auto target = staging / FromUtf8(name);
            std::filesystem::create_directories(target.parent_path());
            reader.Extract(entry, target, control);
        }
    } catch (...) {
        std::filesystem::remove_all(staging, error);
        throw;
    }

    // 2. Keep what is there now.
    std::optional<std::filesystem::path> kept;
    try {
        if (HasSaves(layout, serial)) kept = BackUpSaves(layout, serial, control);
    } catch (...) {
        std::filesystem::remove_all(staging, error);
        throw;
    }

    // 3. Swap: each folder is replaced by the backup's (or removed when the backup has none).
    for (const auto& [name, root] : roots) {
        std::filesystem::remove_all(root, error);
        if (error) throw std::system_error(error, "cannot clear " + ToUtf8(root) + "; the backup of the current saves is " + (kept ? ToUtf8(*kept) : std::string("not needed")));
        const auto unpacked = staging / name;
        if (std::filesystem::is_directory(unpacked, error)) {
            std::filesystem::create_directories(root.parent_path());
            MoveTree(unpacked, root);
        }
    }
    std::filesystem::remove_all(staging, error);
    control.Advance(1);
    return kept;
}

std::uint64_t SizeUnder(const ZipReader& reader, std::string_view prefix) {
    std::uint64_t total = 0;
    for (const auto& entry : reader.Entries()) {
        if (entry.name.starts_with(prefix)) total += entry.size;
    }
    return total;
}

bool IsSaveRoot(std::string_view name) {
    return name == "_sd" || name == "_sd_mem" || name == "_sd_backup" || name == "_trophy";
}

}

std::optional<std::filesystem::path> RestoreSaves(const Layout& layout, std::string_view serial, const std::filesystem::path& backup, JobControl& control,
                                                  std::string_view prefix) {
    ZipReader reader(backup);
    control.SetTotal(SizeUnder(reader, prefix) + 1);
    return RestoreGame(layout, serial, reader, prefix, control);
}

std::vector<BackupGame> ReadSavesBackup(const std::filesystem::path& zip) {
    ZipReader reader(zip);
    std::vector<BackupGame> games;
    const auto add = [&](const std::string& profile, const std::string& serial, const std::string& prefix, std::string_view root, std::uint64_t size) {
        auto found = std::find_if(games.begin(), games.end(), [&](const BackupGame& game) { return game.prefix == prefix; });
        if (found == games.end()) {
            games.push_back({profile, serial, prefix});
            found = games.end() - 1;
        }
        if (root == "_trophy") found->trophies = true;
        else found->saves = true;
        ++found->files;
        found->size += size;
    };
    bool own = false;
    for (const auto& entry : reader.Entries()) {
        if (!SafeZipName(entry.name)) throw std::runtime_error("the backup holds an unsafe name: " + entry.name);
        const auto first = entry.name.find('/');
        if (first == std::string::npos) continue;
        const auto top = entry.name.substr(0, first);
        if (IsSaveRoot(top)) {
            own = true;
            continue;
        }
        const auto second = entry.name.find('/', first + 1);
        const auto third = second == std::string::npos ? std::string::npos : entry.name.find('/', second + 1);
        if (third == std::string::npos) continue;
        const auto serial = entry.name.substr(first + 1, second - first - 1);
        const auto root = entry.name.substr(second + 1, third - second - 1);
        if (!IsSaveRoot(root) || !IsValidProfileName(top)) continue;
        add(top, serial, top + "/" + serial + "/", root, entry.size);
    }
    // A game's own backup: <profile>/<title ID>/<date>.zip.
    if (own && games.empty()) {
        const auto serial = ToUtf8(zip.parent_path().filename());
        const auto profile = ToUtf8(zip.parent_path().parent_path().filename());
        if (serial.empty() || !IsValidProfileName(profile)) throw std::runtime_error("this is a game's own backup, but its folder doesn't say which game: keep it in backups\\<profile>\\<title ID>");
        for (const auto& entry : reader.Entries()) {
            const auto top = entry.name.substr(0, entry.name.find('/'));
            if (IsSaveRoot(top) && entry.name.find('/') != std::string::npos) add(profile, serial, "", top, entry.size);
        }
    }
    if (games.empty()) throw std::runtime_error("this zip holds no saves or trophies made by the launcher");
    std::sort(games.begin(), games.end(), [](const BackupGame& a, const BackupGame& b) { return std::tie(a.profile, a.serial) < std::tie(b.profile, b.serial); });
    return games;
}

int RestoreFromBackup(const std::filesystem::path& userdata, const std::filesystem::path& zip, const std::vector<RestoreChoice>& choices, JobControl& control) {
    ZipReader reader(zip);
    std::uint64_t total = 0;
    for (const auto& choice : choices) total += SizeUnder(reader, choice.game.prefix) + 1;
    control.SetTotal(total);
    int restored = 0;
    for (const auto& choice : choices) {
        ThrowIfCancelled(control);
        if (!IsValidProfileName(choice.intoProfile)) throw std::runtime_error("\"" + choice.intoProfile + "\" isn't a profile name");
        const Layout layout{userdata, {}, choice.intoProfile};
        std::error_code error;
        if (!std::filesystem::exists(layout.ProfileFile(), error)) CreateProfile(layout);
        RestoreGame(layout, choice.game.serial, reader, choice.game.prefix, control);
        ++restored;
    }
    return restored;
}

}
