#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/Job.hpp"
#include "core/Profiles.hpp"

namespace launcher {

// A game's saves and trophies in one profile, kept as zip files in
// <userdata>/backups/<profile>/<serial>/<yyyy-mm-dd_hh-mm-ss>.zip with the
// entries _sd/..., _sd_mem/..., _sd_backup/... and _trophy/... (the folders AnyPS5 uses).
struct SaveBackup {
    std::filesystem::path file;
    std::string created;  // "2026-11-24 19:42:10", from the file name
    std::uint64_t size = 0;
};

std::filesystem::path SaveBackupFolder(const Layout& layout, std::string_view serial);

// The folders a backup holds, by their name in the zip: _sd, _sd_mem, _sd_backup
// (the game's own backups of its saves), _trophy.
std::vector<std::pair<std::string, std::filesystem::path>> SaveRoots(const Layout& layout, std::string_view serial);

// Zips the files under roots (name -> folder) into folder/<stamp><suffix>.zip,
// read back before it's kept. Throws when there is nothing to zip, or when a folder
// under roots can't be read.
std::filesystem::path ZipFolders(const std::vector<std::pair<std::string, std::filesystem::path>>& roots, const std::filesystem::path& folder,
                                 const std::string& suffix, JobControl& control);

// Zips the files under roots into exactly target (a .partial beside it until it reads back).
void ZipFoldersTo(const std::vector<std::pair<std::string, std::filesystem::path>>& roots, const std::filesystem::path& target, JobControl& control);

// Zips exactly these files (name in the zip, file) into target, the same way.
void ZipFilesTo(const std::vector<std::pair<std::string, std::filesystem::path>>& files, const std::filesystem::path& target, JobControl& control);

// A name inside a zip that stays inside the folder it is unpacked to: no "..", no absolute paths.
bool SafeZipName(const std::string& name);

struct AllSavesBackup {
    int profiles = 0;  // that had anything saved
    int games = 0;     // profile and title ID pairs
};

// Every game's saves and trophies of the given profiles in one zip, in folders
// <profile>/<title ID>/_sd, _sd_mem, _sd_backup and _trophy: the layout of a game's own backups
// under one folder per profile and game. Throws when none of them has anything saved.
AllSavesBackup BackUpAllSaves(const std::filesystem::path& userdata, const std::vector<std::string>& profiles, const std::filesystem::path& target,
                              JobControl& control);

// How much the given profiles have saved: for the backup's summary.
struct SavesSummary {
    int profiles = 0;  // that have anything saved
    int games = 0;
    std::uint64_t bytes = 0;
};
SavesSummary SummarizeSaves(const std::filesystem::path& userdata, const std::vector<std::string>& profiles);

// True when the profile has anything saved for the game (or something that can't be read).
bool HasSaves(const Layout& layout, std::string_view serial);

// Zips the game's saves and trophies; returns the new zip. Throws when there is nothing to back up.
std::filesystem::path BackUpSaves(const Layout& layout, std::string_view serial, JobControl& control);

// Newest first.
std::vector<SaveBackup> ListSaveBackups(const Layout& layout, std::string_view serial);

// Puts a backup's saves and trophies in place of the current ones, after backing
// those up first (returned, or nullopt when there was nothing to keep). Every
// file is checked against its CRC-32 before anything current is replaced.
// prefix: where the game's _sd, _sd_mem and _trophy are in the zip ("" for a
// game's own backup, "<profile>/<title ID>/" in a zip of every game's).
std::optional<std::filesystem::path> RestoreSaves(const Layout& layout, std::string_view serial, const std::filesystem::path& backup, JobControl& control,
                                                  std::string_view prefix = {});

// What a backup zip holds: one entry per profile and game.
struct BackupGame {
    std::string profile;  // as in the zip
    std::string serial;
    std::string prefix;   // the game's folder in the zip ("" for a game's own backup)
    bool saves = false;
    bool trophies = false;
    std::uint64_t files = 0;
    std::uint64_t size = 0;
};

// Reads a zip that BackUpAllSaves made (<profile>/<title ID>/_sd, ...), or a game's
// own backup (<userdata>/backups/<profile>/<title ID>/<date>.zip with _sd, ... at its
// top, the profile and title ID taken from its folders). Throws for any other zip.
std::vector<BackupGame> ReadSavesBackup(const std::filesystem::path& zip);

// A game of a backup to put back, and the profile it goes to.
struct RestoreChoice {
    BackupGame game;
    std::string intoProfile;
};

// Restores each chosen game in turn, as RestoreSaves (current saves kept in the
// game's own backups first). A profile that doesn't exist yet is made. Returns how
// many games were restored.
int RestoreFromBackup(const std::filesystem::path& userdata, const std::filesystem::path& zip, const std::vector<RestoreChoice>& choices, JobControl& control);

}
