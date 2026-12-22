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

// The saves a game made, one by one, as AnyPS5 keeps them in a profile:
//   saves/<serial>/_sd/<name>/          a save's files (sce_sys/icon0.png, when the game gave one)
//   saves/<serial>/_sd/<name>.param     what the game called it: title, subtitle, detail, time
//   saves/<serial>/_sd/<name>.blocks    its size on the console
//   saves/<serial>/_sd_backup/<name>/   the game's own backup of it (sceSaveDataBackup)
//   saves/<serial>/_sd_mem/u<user>/slot<n>.bin, .param, .journal   a memory save
struct SaveSlot {
    enum class Kind { Folder, Memory };
    Kind kind = Kind::Folder;
    std::string name;      // "SAVEDATA00", or "u1/slot0" for a memory save
    std::string title;     // from the .param; may be empty
    std::string subTitle;
    std::string detail;
    std::int64_t savedAt = 0;  // Unix seconds: the .param's time, else the newest file's
    std::uint64_t size = 0;    // every file of it, the game's backup included
    std::uint64_t files = 0;
    std::filesystem::path icon;  // sce_sys/icon0.png when there is one
    bool gameBackup = false;     // the game keeps a backup of it in _sd_backup
};

// The profile's saves of the game, newest first.
std::vector<SaveSlot> ListSaveSlots(const Layout& layout, std::string_view serial);

// A save's files: (name in a zip, file), the name relative to the game's saves
// folder (_sd/<name>/..., _sd/<name>.param, _sd_backup/<name>/..., _sd_mem/...).
// Throws when one of its folders can't be read.
std::vector<std::pair<std::string, std::filesystem::path>> SaveSlotFiles(const Layout& layout, std::string_view serial, const SaveSlot& slot);

// What one game of a profile has saved, for the list of every game's saves.
struct SavedGame {
    std::string serial;
    int saves = 0;  // folder and memory saves
    std::uint64_t size = 0;
    std::int64_t savedAt = 0;  // the newest save's time
    int backups = 0;
};

// Every game the profile has saves of (trophies alone don't count), newest first.
std::vector<SavedGame> ListSavedGames(const Layout& layout);

// Deletes one save, after zipping all of the game's saves and trophies into its
// backups (returned), so it can be put back from there.
std::filesystem::path DeleteSaveSlot(const Layout& layout, std::string_view serial, const SaveSlot& slot, JobControl& control);

// Copies one save into another profile, replacing a save of the same name there,
// which is zipped into that profile's backups first (returned, or nullopt when
// there was nothing to replace). The profile must exist (as ListProfiles finds it).
std::optional<std::filesystem::path> CopySaveSlot(const Layout& layout, std::string_view serial, const SaveSlot& slot, const std::string& toProfile,
                                                  JobControl& control);

// One save in a zip of its own, to keep or give to someone: its files under
// the names of SaveSlotFiles, and anyps5-save.json saying whose save it is.
// Read back before it's kept.
inline constexpr const char* SaveExportInfo = "anyps5-save.json";
void ExportSaveSlot(const Layout& layout, std::string_view serial, const SaveSlot& slot, const std::filesystem::path& target, JobControl& control);

// What an exported save holds.
struct ExportedSave {
    std::string serial;
    std::string name;
    SaveSlot::Kind kind = SaveSlot::Kind::Folder;
    std::string title;
    std::uint64_t size = 0;
};
// Throws for any other zip.
ExportedSave ReadExportedSave(const std::filesystem::path& zip);

// Puts an exported save into the profile, replacing one of the same name: when
// one was there, all of the game's saves and trophies are zipped into its
// backups first (returned). Every file is checked before anything is replaced.
// Throws when the save belongs to another game.
std::optional<std::filesystem::path> ImportSaveSlot(const Layout& layout, std::string_view serial, const std::filesystem::path& zip, JobControl& control);

}
