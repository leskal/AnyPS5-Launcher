#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "core/Job.hpp"

// Add-ons (DLC) of a set-up game. Each is a folder addcont0, addcont1, ... beside app0,
// where AnyPS5 looks for an add-on's files, so nothing is moved when the game starts.
// DlcListName beside them says which add-on each folder is.
//
// AnyPS5 reports an add-on as installed only when anyps5-entitlements.ini lists its label
// (docs/user/USAGE.md, "Add-ons"); a line "LABEL=/addcont0" also names its folder.

namespace launcher {

inline constexpr const char* DlcListName = "anyps5-launcher-dlc.json";

// The entitlements file made for a run of a game with add-ons, in the game's data folder
// (Layout::GameData) beside the player's own anyps5-entitlements.ini.
inline constexpr const char* RunEntitlementsName = "anyps5-entitlements.run.ini";

struct InstalledDlc {
    std::string folder;     // its name in the set-up folder: "addcont0"
    std::string label;      // the entitlement label the game asks for
    std::string contentId;
    std::string title;
    std::string version;

    bool operator==(const InstalledDlc&) const = default;
};

// The entitlement label in a content ID (EP0001-CUSA00001_00-LABEL00000000000): its last
// part. Empty when there is none, or it isn't 1 to 16 letters, digits, "-" and "_".
std::string DlcLabel(std::string_view contentId);

// The add-ons in a set-up folder whose folder is still there; one the player deleted is
// left out. Throws when the list is there but can't be read.
std::vector<InstalledDlc> ReadDlc(const std::filesystem::path& home);

// How many ReadDlc finds; 0 for a list that can't be read.
int DlcCount(const std::filesystem::path& home);

// The names in a set-up folder that belong to its add-ons: the list, their folders, and those
// of replaced ones that couldn't be deleted yet.
// Never throws: a list that can't be read counts as a list without folders.
std::vector<std::string> DlcNames(const std::filesystem::path& home);

// Writes the files of a fake add-on package into a new addcont folder of home and lists it.
// An add-on with the same label is replaced, once the new one is complete.
InstalledDlc InstallDlc(const std::filesystem::path& package, const std::filesystem::path& home, JobControl& control);

// An installed add-on as the DLC window shows it.
struct DlcDetails {
    InstalledDlc dlc;
    std::uint64_t size = 0;      // of its whole folder
    bool hasFiles = false;       // more than sce_sys: one without only unlocks what the game has
    std::filesystem::path icon;  // its sce_sys/icon0.png, empty when there is none
};

// ReadDlc with each folder's facts. Reads through the folders, so not for the window's thread.
std::vector<DlcDetails> ListDlc(const std::filesystem::path& home);

// What to call an add-on: its title, or its label when it has none.
std::string DlcName(const InstalledDlc& dlc);

// Deletes an installed add-on's folder and takes it off the list. When the folder can't be
// deleted whole, the add-on stays listed, so it can be removed again. Throws when home has
// no add-on with that label.
void RemoveDlc(const std::filesystem::path& home, std::string_view label);

// Where the launcher keeps copies of a game's add-on packages: <userdata>/dlc-packages/<serial>,
// which is what the player backs up (the library can be deleted).
std::filesystem::path KeptDlcFolder(const std::filesystem::path& userdata, std::string_view serial);

// Copies an add-on's package there, as <content ID>.pkg, in place of an older copy, and reads the
// copy back to check it. A package that is there already is left as it is. Returns the copy.
std::filesystem::path KeepDlcPackage(const std::filesystem::path& package, const std::filesystem::path& userdata, JobControl& control);

struct KeptDlc {
    std::filesystem::path package;
    InstalledDlc dlc;  // without a folder
    std::uint64_t size = 0;
    std::vector<std::uint8_t> icon;
};

// The kept packages of a game that can be installed. Opens each, so not for the window's thread.
std::vector<KeptDlc> ListKeptDlc(const std::filesystem::path& userdata, std::string_view serial);

// The entitlements file for a run: the player's own lines (from own, when it's there)
// followed by the add-ons installed in home. A label the player gave a folder keeps it,
// except an installed add-on's when that folder isn't there or is another add-on's or
// a replaced one's (it was its own before a reinstall, say).
std::string EntitlementsFor(const std::vector<InstalledDlc>& installed, const std::filesystem::path& home, const std::filesystem::path& own);

}
