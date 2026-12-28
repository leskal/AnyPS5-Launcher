#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "core/GameSettings.hpp"
#include "core/LaunchOptions.hpp"

namespace launcher {

inline constexpr const char* SettingsFileName = "anyps5-launcher.json";

// The launcher window's place and size when it last closed (its size before it was
// maximized, if it was).
struct SavedWindow {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool maximized = false;
};

// A screen's usable area (without the taskbar), in the same units as SavedWindow.
struct ScreenArea {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

// Where the window opens. The saved place when enough of it is on one of the screens
// (a screen unplugged since can't hide it), made no bigger than that screen and moved
// onto it; otherwise, as on the first start, the default size, made to fit the first
// screen, in its middle.
SavedWindow PlaceWindow(const std::optional<SavedWindow>& saved, const std::vector<ScreenArea>& screens, int defaultWidth, int defaultHeight);

// The smallest and largest Settings::coverSize.
constexpr int MinCoverSize = 50;
constexpr int MaxCoverSize = 200;

// The smallest and largest Settings::consoleHeight.
constexpr int MinConsoleHeight = 140;
constexpr int MaxConsoleHeight = 1200;

// The smallest and largest Settings::logTextSize.
constexpr int MinLogTextSize = 50;
constexpr int MaxLogTextSize = 300;

struct Settings {
    std::string anyps5Folder;   // the chosen AnyPS5 version's folder
    std::string anyps5Version;  // its id in <launcher>/anyps5/versions.json
    std::string gamesFolder;     // PS5 games
    std::string ps4GamesFolder;  // PS4 games; empty: none
    std::string ps4TrophyKey;    // the user's own PS4 trophy key (32 hex digits) to read PS4 trophy lists
    // Empty means <launcher folder>/library and <launcher folder>/userdata.
    std::string libraryFolder;
    std::string userdataFolder;
    std::string profile;
    std::string theme = "system";  // "system" follows Windows, or "dark" / "light"
    std::string language;          // the launcher's language: a code ("en", "el"), or empty to follow Windows
    bool onlineInfo = true;        // look up each game's update list on PROSPEROPatches / ORBISPatches
    bool trophyPopups = true;      // a card over the game when it earns a trophy
    bool trophySound = true;       // and a short chime with it
    bool gameOverlay = true;       // the PS / Guide button (Share+Options, Shift+F1) opens a bar over the running game
    // Where the card shows: "top-left", "top-center", "top-right", "bottom-left",
    // "bottom-center" or "bottom-right" of the game's window.
    std::string trophyPosition = "top-right";
    std::string trophyAnimation = "slide";  // how it comes and goes: "slide", "fade" or "none"
    // What it looks and sounds like: "classic" (the same look for every
    // trophy, a chime for each grade), "glint" or
    // "medal" (both more festive the higher the trophy's grade).
    std::string trophyStyle = "classic";
    bool hideWhilePlaying = false; // minimize the launcher once the game's window is up
    std::string syncFolder;        // saves shared with other PCs; empty: off
    std::string view = "grid";     // "grid" or "home" (a row of tiles)
    int coverSize = 100;           // the grid's covers in percent of the default size, whatever the window's size
    int homeMusicVolume = 50;      // the selected game's snd0.at9 on the Home view, 0-100; 0: off
    bool tvMode = false;           // full screen, larger, for a controller (the Home row with tabs); kept for the next start
    bool checkUpdates = true;      // look for a newer launcher at start
    bool logViewer = true;         // logs open in the launcher's own viewer; false: in the app that opens .log files
    bool keepDlcPackages = true;   // installing an add-on keeps a copy of its package in userdata
    std::string console;           // the running game's log, live: "panel" (under the games), "window" (its own) or empty: closed
    int consoleHeight = 270;       // the panel's height in points
    int logTextSize = 100;         // the lines in the console and the log viewer, in percent of the default size
    std::optional<SavedWindow> consoleWindow;  // where the console's own window was
    PcSettings pc;                 // the graphics card, microphone, pads and clock every game gets
    LaunchOptions launch;          // arguments and variables every game starts with; a game's own come after them
    std::optional<SavedWindow> window;  // where the window was when it last closed
    std::string lastBackupFile;          // the last zip "Back up" made, and when
    std::int64_t lastBackupTime = 0;
    // Relink games with AnyPS5's --to-intel. Unset: on for an Intel CPU, off otherwise.
    std::optional<bool> intelFlag;
    // Relink games with AnyPS5's --windows. Unset: on in the Windows launcher, off in the Linux one.
    std::optional<bool> windowsFlag;
};

// The games folders to scan: PS5 then PS4, the empty ones left out, and one that is
// the same as or inside the other left out too (its games would show twice).
std::vector<std::filesystem::path> GameFolders(const Settings& settings);

// Whether installs pass --to-intel: the setting, or else whether the CPU is Intel.
bool UseIntelFlag(const Settings& settings, bool hostIsIntel);

// Whether installs pass --windows: the setting, or else whether this is the Windows launcher.
bool UseWindowsFlag(const Settings& settings, bool onWindows);

std::filesystem::path EffectiveLibrary(const Settings& settings, const std::filesystem::path& launcherFolder);
std::filesystem::path EffectiveUserdata(const Settings& settings, const std::filesystem::path& launcherFolder);

struct LoadedSettings {
    Settings settings;
    bool existed = false;
    std::string error;
};

LoadedSettings LoadSettings(const std::filesystem::path& file);

void SaveSettings(const std::filesystem::path& file, const Settings& settings);

struct AnyPS5Tools {
    std::optional<std::filesystem::path> relinker;
};

AnyPS5Tools FindAnyPS5Tools(const std::string& anyps5Folder);

}
