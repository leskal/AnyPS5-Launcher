#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "core/Job.hpp"
#include "core/Profiles.hpp"

namespace launcher {

// Keeps a game's saves and trophies the same on several PCs through a folder
// they all see (OneDrive, Dropbox, a USB stick, a network share):
//   <sync folder>/<profile>/<serial>/_sd, _sd_mem, _sd_backup, _trophy
// Each PC remembers how both sides were after its last sync
// (<userdata>/profiles/<profile>/sync/<serial>.json): the side that changed since
// then wins, so a deleted save stays deleted. When both changed, or there is
// nothing to go by, the one with the newest file wins. Whatever is about
// to be replaced is zipped into the profile's save backups first, so nothing
// is lost when two PCs played without syncing in between.
struct SyncResult {
    enum class Action { Nothing, Pulled, Pushed };
    Action action = Action::Nothing;
    std::optional<std::filesystem::path> backup;  // what was replaced, zipped
};

std::filesystem::path SyncFolderFor(const std::filesystem::path& syncRoot, const Layout& layout, std::string_view serial);

// Before saves are deleted here: notes that both sides are the same now, when they are
// and no earlier sync noted it (one by a launcher up to 0.2.8, or one that couldn't).
void RememberSync(const Layout& layout, std::string_view serial, const std::filesystem::path& syncRoot);

// How many of the zips that syncing makes are kept for each game and profile, both
// kinds together. A push or pull that made one deletes the older ones.
inline constexpr std::size_t KeptSyncBackups = 10;

// Deletes all but the newest keep of the zips named <stamp>-before-sync.zip and
// <stamp>-sync-folder.zip, never the one just made. Other backups (made by hand, or
// before a delete or a restore) are left alone; so is one that can't be deleted now.
void PruneSyncBackups(const Layout& layout, std::string_view serial, std::size_t keep, const std::filesystem::path& made = {});

// Before a game starts: newer saves in the sync folder replace this PC's.
SyncResult PullSaves(const Layout& layout, std::string_view serial, const std::filesystem::path& syncRoot, JobControl& control);

// After a game ends: this PC's saves replace older ones in the sync folder.
SyncResult PushSaves(const Layout& layout, std::string_view serial, const std::filesystem::path& syncRoot, JobControl& control);

}
