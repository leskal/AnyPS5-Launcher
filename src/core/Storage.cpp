#include "core/Storage.hpp"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <system_error>

#include "core/Dlc.hpp"
#include "core/FileOps.hpp"
#include "core/Launch.hpp"
#include "core/Metadata.hpp"
#include "core/Utf8.hpp"

namespace launcher {

namespace {

constexpr std::string_view OriginalsSuffix = ".originals.zip";

std::uint64_t SizeOf(const std::filesystem::path& path, const std::atomic<bool>& stop) {
    if (stop) return 0;
    std::error_code error;
    const auto status = std::filesystem::status(path, error);
    if (error) return 0;
    if (std::filesystem::is_regular_file(status)) {
        const auto size = std::filesystem::file_size(path, error);
        return error ? 0 : size;
    }
    if (!std::filesystem::is_directory(status)) return 0;
    std::uint64_t total = 0;
    // Folder by folder: one that can't be read leaves out only what is in it.
    std::vector<std::filesystem::path> folders{path};
    while (!folders.empty() && !stop) {
        const auto folder = std::move(folders.back());
        folders.pop_back();
        std::error_code failed;
        for (std::filesystem::directory_iterator it(folder, failed), end; !failed && it != end && !stop; it.increment(failed)) {
            std::error_code ignored;
            if (it->is_symlink(ignored)) continue;
            if (it->is_directory(ignored)) {
                folders.push_back(it->path());
            } else if (it->is_regular_file(ignored)) {
                const auto size = it->file_size(ignored);
                if (!ignored) total += size;
            }
        }
    }
    return total;
}

// The folders of a folder; none when it isn't there.
std::vector<std::filesystem::path> FoldersIn(const std::filesystem::path& folder, const std::atomic<bool>& stop) {
    std::vector<std::filesystem::path> found;
    if (stop) return found;
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end && !stop; it.increment(error)) {
        std::error_code ignored;
        if (!it->is_symlink(ignored) && it->is_directory(ignored)) found.push_back(it->path());
    }
    return found;
}

// The title ID an originals zip is named after, "" when it isn't one of those.
std::string SerialOfZip(const std::filesystem::path& zip) {
    const auto name = ToUtf8(zip.filename());
    if (name.size() < 9 + OriginalsSuffix.size() || !name.ends_with(OriginalsSuffix)) return {};
    if (name[9] != '-' && name.size() != 9 + OriginalsSuffix.size()) return {};
    auto serial = name.substr(0, 9);
    return IsTitleId(serial) ? serial : std::string();
}

// error says why the list ends early, also when there is no originals folder.
std::vector<std::filesystem::path> AllOriginalsZips(const std::filesystem::path& library, std::error_code& error, const std::atomic<bool>& stop) {
    std::vector<std::filesystem::path> zips;
    error.clear();
    if (stop) return zips;
    for (std::filesystem::directory_iterator it(library / "originals", error), end; !error && it != end && !stop; it.increment(error)) {
        std::error_code ignored;
        if (!it->is_symlink(ignored) && it->is_regular_file(ignored) && !SerialOfZip(it->path()).empty()) zips.push_back(it->path());
    }
    return zips;
}

}

std::vector<std::filesystem::path> OriginalsZips(const std::filesystem::path& library, std::string_view serial) {
    std::error_code error;
    auto zips = AllOriginalsZips(library, error, false);
    if (error && error != std::errc::no_such_file_or_directory) throw std::runtime_error("cannot read " + ToUtf8(library / "originals") + ": " + ReadableError(error));
    std::erase_if(zips, [&](const auto& zip) { return SerialOfZip(zip) != serial; });
    return zips;
}

std::vector<GameStorage> MeasureStorage(const Layout& layout, const std::vector<StoredGame>& games, const std::atomic<bool>& stop) {
    std::vector<GameStorage> result;
    std::map<std::string, std::size_t> bySerial;
    // A set-up game is all of its folder: the converted game beside its files, too. While
    // it runs, its saves and logs are in there as well; they count as what they are.
    const auto addGame = [&](GameStorage& entry, const StoredGame& game) {
        if (game.home.empty()) {
            entry.files += SizeOf(game.location, stop);
            return;
        }
        std::uint64_t moved = 0;
        for (const auto& item : RunFolders(layout, game.serial)) {
            const auto size = SizeOf(game.home / FromUtf8(item.name), stop);
            (item.collect ? entry.logs : entry.saves) += size;
            moved += size;
        }
        const auto all = SizeOf(game.home, stop);
        entry.files += all - std::min(all, moved);  // the game may write meanwhile
    };
    for (const auto& game : games) {
        if (stop) return result;
        if (IsTitleId(game.serial)) {
            const auto [found, added] = bySerial.emplace(game.serial, result.size());
            if (!added) {
                addGame(result[found->second], game);
                continue;
            }
        }
        GameStorage entry;
        entry.serial = game.serial;
        entry.name = game.name;
        addGame(entry, game);
        result.push_back(std::move(entry));
    }
    // What the launcher keeps for a title ID; one that isn't in the library gets a line of its own.
    const auto add = [&](const std::filesystem::path& path, const std::string& serial, std::uint64_t GameStorage::*part) {
        if (stop || !IsTitleId(serial)) return;
        const auto size = SizeOf(path, stop);
        if (size == 0) return;
        const auto [found, added] = bySerial.emplace(serial, result.size());
        if (added) {
            GameStorage entry;
            entry.serial = serial;
            entry.inLibrary = false;
            result.push_back(std::move(entry));
        }
        result[found->second].*part += size;
    };
    const auto addFolders = [&](const std::filesystem::path& root, std::uint64_t GameStorage::*part) {
        for (const auto& folder : FoldersIn(root, stop)) add(folder, ToUtf8(folder.filename()), part);
    };
    std::error_code unread;
    for (const auto& zip : AllOriginalsZips(layout.library, unread, stop)) add(zip, SerialOfZip(zip), &GameStorage::originals);
    addFolders(layout.userdata / "dlc-packages", &GameStorage::dlcPackages);
    addFolders(layout.library / "shader-cache", &GameStorage::shaderCache);
    addFolders(layout.library / "logs", &GameStorage::logs);
    addFolders(layout.userdata / "games", &GameStorage::saves);
    for (const auto& profile : FoldersIn(layout.ProfilesRoot(), stop)) {
        for (const char* kind : {"saves", "_trophy", "screenshots"}) addFolders(profile / kind, &GameStorage::saves);
    }
    for (const auto& profile : FoldersIn(layout.userdata / "backups", stop)) addFolders(profile, &GameStorage::saves);
    std::stable_sort(result.begin(), result.end(), [](const GameStorage& a, const GameStorage& b) { return a.Total() > b.Total(); });
    return result;
}

void FreeStorage(const Layout& layout, std::string_view serial, const StorageChoice& choice) {
    if (!IsTitleId(serial)) throw std::runtime_error("not a title ID: " + std::string(serial));
    const auto remove = [](const std::filesystem::path& path) {
        std::error_code error;
        const auto status = std::filesystem::symlink_status(path, error);
        if (status.type() == std::filesystem::file_type::not_found) return;
        if (status.type() == std::filesystem::file_type::none) throw std::runtime_error("cannot read " + ToUtf8(path) + ": " + ReadableError(error));
        RemoveTree(path);
    };
    if (choice.shaderCache) remove(layout.ShaderCache(serial));
    if (choice.logs) remove(layout.Logs(serial));
    if (choice.originals) {
        for (const auto& zip : OriginalsZips(layout.library, serial)) remove(zip);
    }
    if (choice.dlcPackages) remove(KeptDlcFolder(layout.userdata, serial));
}

}
