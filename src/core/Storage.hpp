#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "core/Profiles.hpp"

namespace launcher {

// A game of the library, for MeasureStorage: its title ID, its folder or .zar, and the
// folder it is set up in (empty when it isn't).
struct StoredGame {
    std::string serial;
    std::string name;
    std::filesystem::path location;
    std::filesystem::path home = {};
};

// What one game takes on disk, in bytes.
struct GameStorage {
    std::string serial;
    std::string name;       // empty when the game isn't in the library
    bool inLibrary = true;  // false: the launcher still keeps files of it, the game is gone
    std::uint64_t files = 0;        // the game and what setting it up added; of all its dumps when there are more
    std::uint64_t originals = 0;    // the zips Convert SELF to ELF made
    std::uint64_t dlcPackages = 0;  // kept copies of its add-ons' packages
    std::uint64_t shaderCache = 0;
    std::uint64_t logs = 0;
    std::uint64_t saves = 0;        // every profile's saves, trophies and screenshots, their backups, and the game's own data

    std::uint64_t Total() const { return files + originals + dlcPackages + shaderCache + logs + saves; }
};

// Every game with something on disk, the biggest first. A folder that can't be read
// counts as far as it could be read; links in them aren't followed. Returns early, with what it
// has, once stop is true.
std::vector<GameStorage> MeasureStorage(const Layout& layout, const std::vector<StoredGame>& games, const std::atomic<bool>& stop);

// The zips with the originals of a game, of every version of it. Throws when
// their folder is there but can't be read.
std::vector<std::filesystem::path> OriginalsZips(const std::filesystem::path& library, std::string_view serial);

struct StorageChoice {
    bool shaderCache = false;
    bool logs = false;
    bool originals = false;
    bool dlcPackages = false;
};

// Deletes, for good, what was chosen of one game. Never the game or its saves. Throws
// when serial isn't a title ID or something can't be deleted.
void FreeStorage(const Layout& layout, std::string_view serial, const StorageChoice& choice);

}
