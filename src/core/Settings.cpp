#include "core/Settings.hpp"

#include <algorithm>
#include <utility>

#include <fstream>
#include <iterator>
#include <system_error>

#include <nlohmann/json.hpp>

#include "core/FileOps.hpp"
#include "core/Utf8.hpp"

namespace launcher {

namespace {

constexpr int SettingsVersion = 1;

std::optional<nlohmann::json> ReadJson(const std::filesystem::path& file, std::string& error) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        error = "cannot open " + ToUtf8(file);
        return std::nullopt;
    }
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    auto document = nlohmann::json::parse(text, nullptr, false);
    if (document.is_discarded() || !document.is_object()) {
        error = ToUtf8(file) + " is not a valid settings file";
        return std::nullopt;
    }
    return document;
}

void ReadString(const nlohmann::json& document, const char* key, std::string& target, std::string& error) {
    const auto found = document.find(key);
    if (found == document.end()) return;
    if (!found->is_string()) {
        if (error.empty()) error = std::string("setting \"") + key + "\" is not a string and was ignored";
        return;
    }
    target = found->get<std::string>();
}

std::optional<SavedWindow> ReadWindow(const nlohmann::json& document, const char* key) {
    const auto found = document.find(key);
    if (found == document.end() || !found->is_object()) return std::nullopt;
    SavedWindow window;
    for (const auto& [name, target] : {std::pair{"x", &window.x}, std::pair{"y", &window.y}, std::pair{"width", &window.width}, std::pair{"height", &window.height}}) {
        const auto value = found->find(name);
        if (value == found->end() || !value->is_number_integer()) return std::nullopt;
        *target = value->get<int>();
    }
    if (const auto value = found->find("maximized"); value != found->end() && value->is_boolean()) window.maximized = value->get<bool>();
    if (window.width <= 0 || window.height <= 0) return std::nullopt;
    return window;
}

nlohmann::json WindowToJson(const SavedWindow& window) {
    return {{"x", window.x}, {"y", window.y}, {"width", window.width}, {"height", window.height}, {"maximized", window.maximized}};
}

std::optional<std::filesystem::path> FirstFile(const std::filesystem::path& root, std::initializer_list<const char*> candidates) {
    std::error_code error;
    for (const char* candidate : candidates) {
        const auto path = root / FromUtf8(candidate);
        if (std::filesystem::is_regular_file(path, error)) return path;
    }
    return std::nullopt;
}

}

LoadedSettings LoadSettings(const std::filesystem::path& file) {
    LoadedSettings result;
    std::error_code error;
    if (!std::filesystem::exists(file, error)) return result;
    result.existed = true;
    const auto document = ReadJson(file, result.error);
    if (!document) return result;
    ReadString(*document, "anyps5Folder", result.settings.anyps5Folder, result.error);
    ReadString(*document, "anyps5Version", result.settings.anyps5Version, result.error);
    ReadString(*document, "gamesFolder", result.settings.gamesFolder, result.error);
    ReadString(*document, "ps4GamesFolder", result.settings.ps4GamesFolder, result.error);
    ReadString(*document, "ps4TrophyKey", result.settings.ps4TrophyKey, result.error);
    ReadString(*document, "libraryFolder", result.settings.libraryFolder, result.error);
    ReadString(*document, "userdataFolder", result.settings.userdataFolder, result.error);
    ReadString(*document, "profile", result.settings.profile, result.error);
    ReadString(*document, "theme", result.settings.theme, result.error);
    ReadString(*document, "language", result.settings.language, result.error);
    ReadString(*document, "syncFolder", result.settings.syncFolder, result.error);
    ReadString(*document, "view", result.settings.view, result.error);
    ReadString(*document, "launchArguments", result.settings.launch.arguments, result.error);
    if (const auto found = document->find("launchVariables"); found != document->end()) result.settings.launch.variables = VariablesFromJson(*found);
    result.settings.window = ReadWindow(*document, "window");
    if (result.settings.view != "home") result.settings.view = "grid";
    ReadString(*document, "console", result.settings.console, result.error);
    if (result.settings.console != "panel" && result.settings.console != "window") result.settings.console.clear();
    if (const auto found = document->find("consoleHeight"); found != document->end()) {
        if (found->is_number_integer()) result.settings.consoleHeight = static_cast<int>(std::clamp<std::int64_t>(found->get<std::int64_t>(), MinConsoleHeight, MaxConsoleHeight));
        else if (result.error.empty()) result.error = "setting \"consoleHeight\" is not a number and was ignored";
    }
    if (const auto found = document->find("logTextSize"); found != document->end()) {
        if (found->is_number_integer()) result.settings.logTextSize = static_cast<int>(std::clamp<std::int64_t>(found->get<std::int64_t>(), MinLogTextSize, MaxLogTextSize));
        else if (result.error.empty()) result.error = "setting \"logTextSize\" is not a number and was ignored";
    }
    result.settings.consoleWindow = ReadWindow(*document, "consoleWindow");
    if (const auto found = document->find("coverSize"); found != document->end()) {
        if (found->is_number_integer()) result.settings.coverSize = std::clamp(found->get<int>(), MinCoverSize, MaxCoverSize);
        else if (result.error.empty()) result.error = "setting \"coverSize\" is not a number and was ignored";
    }
    if (const auto found = document->find("homeMusicVolume"); found != document->end()) {
        if (found->is_number_integer()) result.settings.homeMusicVolume = std::clamp(found->get<int>(), 0, 100);
        else if (result.error.empty()) result.error = "setting \"homeMusicVolume\" is not a number and was ignored";
    }
    auto& pc = result.settings.pc;
    ReadString(*document, "graphicsCard", pc.graphicsCard, result.error);
    ReadString(*document, "microphone", pc.microphone, result.error);
    ReadString(*document, "padIdentify", pc.padIdentify, result.error);
    ReadString(*document, "dateFormat", pc.dateFormat, result.error);
    ReadString(*document, "timeFormat", pc.timeFormat, result.error);
    if (pc.padIdentify != "connect" && pc.padIdentify != "always") pc.padIdentify.clear();
    if (pc.dateFormat != "0" && pc.dateFormat != "1" && pc.dateFormat != "2") pc.dateFormat = PcSettings().dateFormat;
    if (pc.timeFormat != "0" && pc.timeFormat != "1") pc.timeFormat = PcSettings().timeFormat;
    ReadString(*document, "lastBackupFile", result.settings.lastBackupFile, result.error);
    if (const auto found = document->find("lastBackupTime"); found != document->end() && found->is_number_integer()) result.settings.lastBackupTime = found->get<std::int64_t>();
    ReadString(*document, "trophyPosition", result.settings.trophyPosition, result.error);
    ReadString(*document, "trophyAnimation", result.settings.trophyAnimation, result.error);
    ReadString(*document, "trophyStyle", result.settings.trophyStyle, result.error);
    static constexpr const char* positions[] = {"top-left", "top-center", "top-right", "bottom-left", "bottom-center", "bottom-right"};
    if (std::find(std::begin(positions), std::end(positions), result.settings.trophyPosition) == std::end(positions)) result.settings.trophyPosition = Settings().trophyPosition;
    if (result.settings.trophyAnimation != "fade" && result.settings.trophyAnimation != "none") result.settings.trophyAnimation = "slide";
    if (result.settings.trophyStyle != "glint" && result.settings.trophyStyle != "medal") result.settings.trophyStyle = Settings().trophyStyle;
    if (result.settings.theme != "dark" && result.settings.theme != "light") result.settings.theme = "system";
    for (const auto& [key, target] : {std::pair<const char*, bool*>{"onlineInfo", &result.settings.onlineInfo},
                                      std::pair<const char*, bool*>{"trophyPopups", &result.settings.trophyPopups},
                                      std::pair<const char*, bool*>{"trophySound", &result.settings.trophySound},
                                      std::pair<const char*, bool*>{"gameOverlay", &result.settings.gameOverlay},
                                      std::pair<const char*, bool*>{"hideWhilePlaying", &result.settings.hideWhilePlaying},
                                      std::pair<const char*, bool*>{"checkUpdates", &result.settings.checkUpdates},
                                      std::pair<const char*, bool*>{"logViewer", &result.settings.logViewer},
                                      std::pair<const char*, bool*>{"keepDlcPackages", &result.settings.keepDlcPackages},
                                      std::pair<const char*, bool*>{"tvMode", &result.settings.tvMode}}) {
        const auto found = document->find(key);
        if (found == document->end()) continue;
        if (found->is_boolean()) *target = found->get<bool>();
        else if (result.error.empty()) result.error = std::string("setting \"") + key + "\" is not true or false and was ignored";
    }
    for (const auto& [key, target] : {std::pair{"intelFlag", &result.settings.intelFlag}, std::pair{"windowsFlag", &result.settings.windowsFlag}}) {
        const auto found = document->find(key);
        if (found == document->end() || found->is_null()) continue;
        if (found->is_boolean()) *target = found->get<bool>();
        else if (result.error.empty()) result.error = std::string("setting \"") + key + "\" is not true or false and was ignored";
    }
    return result;
}

std::vector<std::filesystem::path> GameFolders(const Settings& settings) {
    std::vector<std::filesystem::path> folders;
    const auto inside = [](const std::filesystem::path& folder, const std::filesystem::path& parent) {
        const auto relative = folder.lexically_relative(parent);
        return !relative.empty() && ToUtf8(*relative.begin()) != "..";  // "." (the same folder) counts
    };
    for (const auto* text : {&settings.gamesFolder, &settings.ps4GamesFolder}) {
        if (text->empty()) continue;
        const auto folder = FromUtf8(*text).lexically_normal();
        bool covered = false;
        for (auto& kept : folders) {
            if (inside(folder, kept)) covered = true;
            else if (inside(kept, folder)) kept = folder;  // the wider folder takes its place
        }
        if (!covered) folders.push_back(folder);
    }
    folders.erase(std::unique(folders.begin(), folders.end()), folders.end());
    return folders;
}

bool UseIntelFlag(const Settings& settings, bool hostIsIntel) {
    return settings.intelFlag.value_or(hostIsIntel);
}

bool UseWindowsFlag(const Settings& settings, bool onWindows) {
    return settings.windowsFlag.value_or(onWindows);
}

void SaveSettings(const std::filesystem::path& file, const Settings& settings) {
    nlohmann::json document = nlohmann::json::object();
    std::error_code error;
    if (std::filesystem::exists(file, error)) {
        std::string ignored;
        if (auto existing = ReadJson(file, ignored)) document = std::move(*existing);
    }
    document["version"] = SettingsVersion;
    document["anyps5Folder"] = settings.anyps5Folder;
    document["anyps5Version"] = settings.anyps5Version;
    document["gamesFolder"] = settings.gamesFolder;
    document["ps4GamesFolder"] = settings.ps4GamesFolder;
    if (settings.ps4TrophyKey.empty()) document.erase("ps4TrophyKey");
    else document["ps4TrophyKey"] = settings.ps4TrophyKey;
    document["libraryFolder"] = settings.libraryFolder;
    document["userdataFolder"] = settings.userdataFolder;
    document["profile"] = settings.profile;
    document["theme"] = settings.theme;
    if (settings.language.empty()) document.erase("language");
    else document["language"] = settings.language;
    document["onlineInfo"] = settings.onlineInfo;
    document["trophyPopups"] = settings.trophyPopups;
    document["gameOverlay"] = settings.gameOverlay;
    document["trophySound"] = settings.trophySound;
    if (settings.lastBackupFile.empty()) {
        document.erase("lastBackupFile");
        document.erase("lastBackupTime");
    } else {
        document["lastBackupFile"] = settings.lastBackupFile;
        document["lastBackupTime"] = settings.lastBackupTime;
    }
    document["trophyPosition"] = settings.trophyPosition;
    document["trophyAnimation"] = settings.trophyAnimation;
    document["trophyStyle"] = settings.trophyStyle;
    document["hideWhilePlaying"] = settings.hideWhilePlaying;
    document["checkUpdates"] = settings.checkUpdates;
    document["logViewer"] = settings.logViewer;
    document["keepDlcPackages"] = settings.keepDlcPackages;
    document["syncFolder"] = settings.syncFolder;
    document["view"] = settings.view;
    if (settings.launch.arguments.empty()) document.erase("launchArguments");
    else document["launchArguments"] = settings.launch.arguments;
    if (UsableVariables(settings.launch.variables).empty()) document.erase("launchVariables");
    else document["launchVariables"] = VariablesToJson(settings.launch.variables);
    document["console"] = settings.console;
    document["consoleHeight"] = settings.consoleHeight;
    document["logTextSize"] = settings.logTextSize;
    if (settings.consoleWindow) document["consoleWindow"] = WindowToJson(*settings.consoleWindow);
    document["graphicsCard"] = settings.pc.graphicsCard;
    document["microphone"] = settings.pc.microphone;
    document["padIdentify"] = settings.pc.padIdentify;
    document["dateFormat"] = settings.pc.dateFormat;
    document["timeFormat"] = settings.pc.timeFormat;
    document["coverSize"] = settings.coverSize;
    document["homeMusicVolume"] = settings.homeMusicVolume;
    document["tvMode"] = settings.tvMode;
    if (settings.intelFlag) document["intelFlag"] = *settings.intelFlag;
    else document.erase("intelFlag");
    if (settings.windowsFlag) document["windowsFlag"] = *settings.windowsFlag;
    else document.erase("windowsFlag");
    if (settings.window) document["window"] = WindowToJson(*settings.window);
    document.erase("python");
    WriteFileAtomically(file, document.dump(4) + "\n");
}

SavedWindow PlaceWindow(const std::optional<SavedWindow>& saved, const std::vector<ScreenArea>& screens, int defaultWidth, int defaultHeight) {
    if (screens.empty()) return saved.value_or(SavedWindow{0, 0, defaultWidth, defaultHeight, false});
    if (saved && saved->width > 0 && saved->height > 0) {
        // The screen showing most of it.
        const ScreenArea* best = nullptr;
        long long bestArea = 0;
        int bestWide = 0, bestTall = 0;
        for (const auto& screen : screens) {
            const int wide = std::min(saved->x + saved->width, screen.x + screen.width) - std::max(saved->x, screen.x);
            const int tall = std::min(saved->y + saved->height, screen.y + screen.height) - std::max(saved->y, screen.y);
            if (wide <= 0 || tall <= 0) continue;
            const long long area = static_cast<long long>(wide) * tall;
            if (area > bestArea) {
                best = &screen;
                bestArea = area;
                bestWide = wide;
                bestTall = tall;
            }
        }
        // Enough of it to see and grab.
        if (best != nullptr && bestWide >= 160 && bestTall >= 100) {
            SavedWindow placed = *saved;
            placed.width = std::min(placed.width, best->width);
            placed.height = std::min(placed.height, best->height);
            placed.x = std::clamp(placed.x, best->x, best->x + best->width - placed.width);
            placed.y = std::clamp(placed.y, best->y, best->y + best->height - placed.height);
            return placed;
        }
    }
    // The first start (or a place no longer on any screen): the default size, at most
    // nine tenths of the screen, in its middle.
    const auto& screen = screens.front();
    SavedWindow placed;
    placed.width = std::min(defaultWidth, screen.width * 9 / 10);
    placed.height = std::min(defaultHeight, screen.height * 9 / 10);
    placed.x = screen.x + (screen.width - placed.width) / 2;
    placed.y = screen.y + (screen.height - placed.height) / 2;
    placed.maximized = saved && saved->maximized;
    return placed;
}

std::filesystem::path EffectiveLibrary(const Settings& settings, const std::filesystem::path& launcherFolder) {
    return settings.libraryFolder.empty() ? launcherFolder / "library" : FromUtf8(settings.libraryFolder);
}

std::filesystem::path EffectiveUserdata(const Settings& settings, const std::filesystem::path& launcherFolder) {
    return settings.userdataFolder.empty() ? launcherFolder / "userdata" : FromUtf8(settings.userdataFolder);
}

AnyPS5Tools FindAnyPS5Tools(const std::string& anyps5Folder) {
    AnyPS5Tools tools;
    if (anyps5Folder.empty()) return tools;
    const auto root = FromUtf8(anyps5Folder);
#ifdef _WIN32
    tools.relinker = FirstFile(root, {"build/core/relinker/relinker.exe", "build-relinker/core/relinker/relinker.exe", "relinker.exe"});
#else
    tools.relinker = FirstFile(root, {"build/core/relinker/relinker", "build-relinker/core/relinker/relinker", "relinker"});
#endif
    return tools;
}

}
