#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/AmprPack.hpp"
#include "core/Executable.hpp"
#include "core/Metadata.hpp"
#include "core/Package.hpp"

namespace launcher {

enum class PackageFormat {
    Folder,
    Zar,
};

enum class ZarLayout {
    NotApplicable,
    Root,
    Nested,
};

// Files directly inside sce_module, sce_modules and prx, by first bytes.
// Launcher backups (*.self) are not counted.
struct ModuleSummary {
    int elf = 0;
    int self = 0;

    bool operator==(const ModuleSummary&) const = default;
};

// A game folder the launcher has set up for AnyPS5 holds this file. Beside it:
//   <serial>.exe   the relinker's output
//   app0\          the game's files (folder game), or only the files the
//                  relinker and start-up need (.zar game)
//   app0.zar       the archive, moved here unchanged (.zar game)
inline constexpr const char* GameHomeMarker = "anyps5-launcher-install.json";

// In a folder while .zar to folder is still writing it: the scan skips such a folder.
inline constexpr const char* UnfinishedExtractMarker = "anyps5-launcher-extracting";

struct GameEntry {
    std::filesystem::path location;  // the game folder, its app0\ or the .zar
    std::filesystem::path home;      // the set-up folder; empty when not set up
    // A game folder named app0, or a .zar named app0.zar, whose parent isn't the
    // games folder and holds no second app0 or app0.zar: the parent, which already
    // has AnyPS5's layout and becomes the set-up folder without moving the game.
    // Other files in the parent stay where they are. Empty otherwise.
    std::filesystem::path app0Parent;
    PackageFormat format = PackageFormat::Folder;
    ZarLayout layout = ZarLayout::NotApplicable;
    std::string innerPrefix;
    GameMetadata metadata;
    ExecutableInfo executable;
    std::optional<ExecutableInfo> unwrapped;
    ModuleSummary modules;
    // Folders besides sce_module/sce_modules/prx that hold the game's own modules,
    // such as "." (beside eboot.bin) and Unity's Media/Modules and Media/Plugins: relinked
    // with --module-dir.
    std::vector<std::string> moduleDirs;
    std::vector<std::uint8_t> icon;
    std::vector<ChangeNote> changes;  // from sce_sys/changeinfo/changeinfo.xml, newest first
    // The dump was repacked for ampr_emu: app0 has ampr_assets.index, and files are in
    // its packs instead of app0. Install puts them back (AmprPack.hpp).
    std::optional<AmprPackSummary> amprPack;
    // How many add-ons are installed for it (Dlc.hpp). Read at every scan, not cached.
    int dlc = 0;

    bool operator==(const GameEntry&) const = default;
};

// The folders, relative to the game's root with "/", that hold modules (.prx, .sprx)
// outside sce_module, sce_modules and prx: "." when the game keeps modules beside
// eboot.bin (PPSA03671), a Unity game's Media/Modules and Media/Plugins, for example.
// Only files named .prx, .sprx or .suprx count. Looks at most a few levels deep, so it
// takes a while on a big game: Install and Convert SELF to ELF use it, not the scan. Sorted.
std::vector<std::string> FindModuleDirectories(PackageReader& package);

// The scan's quick look: only the game's own folder (".") and the folders where engines
// are known to keep modules (Unity's Media/Modules and Media/Plugins).
std::vector<std::string> KnownModuleDirectories(PackageReader& package);

// Opens the game's files for reading: its folder, or its .zar (with innerPrefix).
std::unique_ptr<PackageReader> OpenGamePackage(const GameEntry& game);

struct ScanProblem {
    std::filesystem::path location;
    std::string message;

    bool operator==(const ScanProblem&) const = default;
};

struct ScanOptions {
    std::vector<std::filesystem::path> roots;
    std::vector<std::filesystem::path> excluded;
    std::string preferredLocale;
    std::uint64_t maxMetadataSize = 1u << 20;
    std::uint64_t maxIconSize = 8u << 20;
    // Where the scan keeps what it read from each game (ScanCacheIndex and icons\), so the
    // next scan reads only the games whose files changed. Empty: no cache.
    std::filesystem::path cacheFolder;
    // The launcher's version: a cache written by another version is not used, since its
    // parsers may have read the games differently.
    std::string cacheTag;
};

inline constexpr const char* ScanCacheIndex = "scan.json";

struct ScanResult {
    std::vector<GameEntry> games;
    std::vector<ScanProblem> problems;
    // The folders whose changes can change this result, for FolderWatch where it can't
    // watch a whole tree: the games folders and the folders between them and the games,
    // and each game's own folder, sce_sys, module folders and set-up folder.
    std::vector<std::filesystem::path> folders;
    std::size_t fromCache = 0;  // games taken from the cache without reading them
};

// Scans the roots for games. With options.cacheFolder, a game whose files (param, icon,
// changeinfo, eboot, module folders; a .zar's size and time) are as the cache saw them
// is taken from the cache, and the cache is rewritten with what this scan found.
ScanResult Scan(const ScanOptions& options);

// The same games, read the same, in the same places, and the same problems: a scan
// that found nothing new.
bool SameScan(const ScanResult& left, const ScanResult& right);

// Whether a change at this path (a file or folder made, changed, renamed or deleted)
// can make a new scan find something different from known: false for changes inside a
// game that the scan doesn't read (its data files, the saves beside its exe while it
// runs) and inside the excluded folders.
bool AffectsScan(const std::filesystem::path& changed, const ScanResult& known, const std::vector<std::filesystem::path>& excluded);

std::map<std::string, std::vector<std::size_t>> GroupByTitleId(const std::vector<GameEntry>& games);

// The names of AnyPS5's layout, compared the way the file system does: in any
// letter case on Windows (App0.zar is app0.zar there), exactly elsewhere.
bool IsApp0Name(const std::filesystem::path& name);
bool IsApp0ZarName(const std::filesystem::path& name);

std::string_view ToString(PackageFormat format);
std::string_view ToString(ZarLayout layout);

}
