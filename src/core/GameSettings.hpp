#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "core/LaunchOptions.hpp"

namespace launcher {

// What belongs to this PC rather than to a game: the same for every game, set in
// Settings > While playing. A value AnyPS5 would refuse stops the game, so only what the
// launcher offers is kept.
struct PcSettings {
    std::string graphicsCard;         // ANYPS5_GPU, a card's name: "" the one AnyPS5 picks
    std::string microphone;           // ANYPS5_AUDIO_IN_DEVICE, SDL's name of it: "" the system's default
    std::string padIdentify;          // ANYPS5_PAD_IDENTIFY: "" off, "connect", "always"
    std::string dateFormat = "auto";  // ANYPS5_DATE_FORMAT: "auto" the system's, "0" y/m/d, "1" d/m/y, "2" m/d/y
    std::string timeFormat = "auto";  // ANYPS5_TIME_FORMAT: "auto" the system's, "0" 12-hour, "1" 24-hour

    bool operator==(const PcSettings&) const = default;
};

// GameSettings::graphicsCard for the card AnyPS5 picks, whatever every game uses.
inline constexpr const char* AutomaticCard = "auto";

// One game's own settings in a profile, applied at each start as the AnyPS5
// environment variables docs/user/USAGE.md describes. Empty means AnyPS5's
// default, so only what was changed reaches the game.
struct GameSettings {
    std::string screen;            // ANYPS5_FULLSCREEN: "" windowed, "borderless"
    std::string displayIndex;      // ANYPS5_DISPLAY_INDEX: "" the first display, "0".."n"
    std::string presentMode;       // ANYPS5_PRESENT_MODE: "" fifo (vertical sync), "fifo_latest_ready", "mailbox", "immediate"
    std::string fpsLimit;          // ANYPS5_FPS_LIMIT: "" no limit, "30", "59.94", ...
    std::string upscale;           // ANYPS5_UPSCALE: "" bilinear, "fsr"
    std::string fsrSharpness;      // ANYPS5_FSR_SHARPNESS: "" (0.2), "0.0".."2.0"
    std::string outputResolution;  // APS5_OUTPUT_RESOLUTION: "" the display's class, "1920x1080", "3840x2160"
    std::string aspect;            // ANYPS5_ASPECT: "" the game's own shape, "stretch" fills the window
    std::string graphicsCard;      // ANYPS5_GPU: "" as every game (PcSettings), AutomaticCard, or a card's name
    std::string overlay;           // ANYPS5_OVERLAY: "" off, "1" page 1, "2" page 2
    std::string overlayPosition;   // ANYPS5_OVERLAY_POS: "" top left, "tr", "bl", "br"
    std::string language;          // ANYPS5_LANGUAGE for this game: "" the profile's, "auto", "0".."30"
    std::string volume;            // ANYPS5_VOLUME: "" 100, "0".."100"
    bool muteOnFocusLoss = false;  // ANYPS5_MUTE_ON_FOCUS_LOSS=1
    std::string rumble;            // ANYPS5_RUMBLE: "" 100, "0".."100"
    bool shaderCache = true;       // false: ANYPS5_NO_SHADER_CACHE=1
    LaunchOptions launch;          // arguments and variables of the game's own, after Settings > While playing's

    bool operator==(const GameSettings&) const = default;
};

// Reads a game's settings; missing or unreadable files give the defaults, and
// a value AnyPS5 would refuse is dropped (so the game still starts).
GameSettings LoadGameSettings(const std::filesystem::path& file);
void SaveGameSettings(const std::filesystem::path& file, const GameSettings& settings);

// The environment for the settings that differ from AnyPS5's defaults.
std::vector<std::pair<std::string, std::string>> GameSettingsEnvironment(const GameSettings& settings);

// The same with the PC's settings under them: all the variables a game starts with
// from both windows.
std::vector<std::pair<std::string, std::string>> RunSettingsEnvironment(const PcSettings& pc, const GameSettings& settings);

// Checks a value as AnyPS5 does: empty or one AnyPS5 accepts.
bool ValidFpsLimit(const std::string& value);
bool ValidSharpness(const std::string& value);
bool ValidPercent(const std::string& value);

}
