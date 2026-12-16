#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

// While a game runs, the folders AnyPS5 keeps beside the exe (_sd, _sd_mem, _sd_backup,
// _trophy, data, download0, temp0, devlog, ...) are the launcher's own folders, moved there. This
// file beside the exe lists where each came from, so they can be moved back
// after the game exits, or the next time the launcher starts if it didn't.
inline constexpr const char* SessionMarker = "anyps5-launcher-session.json";

struct SessionItem {
    std::string name;               // folder name beside the exe
    std::filesystem::path origin;   // where it lives between runs
    // Only written by the game (devlog): an empty folder is made beside the exe
    // instead of moving origin in, and after the run its files are added to origin,
    // replacing ones of the same name. So whatever holds a file in origin open (an
    // editor, Explorer, the antivirus) can't stop the game from starting.
    bool collect = false;
    // Made by the game only now and then (_sd_backup, _sd_transaction, ...): nothing is
    // made in origin for it, it is moved in only when origin exists, and moved back
    // only when it is beside the exe after the run.
    bool optional = false;
};

bool HasSession(const std::filesystem::path& home);

// Moves each origin to home/name (makes an empty home/name for a collect item; an
// optional item whose origin isn't there is left out). A
// folder already at home/name is removed when empty; one with files stops the
// start and is named. On failure everything moved so far is moved back.
void MoveInSession(const std::filesystem::path& home, const std::vector<SessionItem>& items);

// Moves everything listed in the marker back (a collect item's files are added to
// its origin) and deletes the marker. Returns the names it moved.
std::vector<std::string> MoveOutSession(const std::filesystem::path& home);

}
