#include <fstream>
#include <iterator>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Settings.hpp"
#include "core/Utf8.hpp"

using launcher::LoadSettings;
using launcher::SaveSettings;

namespace {

std::string ReadText(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

void WriteText(const std::filesystem::path& file, const std::string& text) {
    std::ofstream(file, std::ios::binary) << text;
}

}

TEST(MissingSettingsFileGivesDefaults) {
    fixture::TempDir temp;
    const auto loaded = LoadSettings(temp.Path() / "anyps5-launcher.json");
    CHECK(!loaded.existed);
    CHECK(loaded.error.empty());
    CHECK(loaded.settings.gamesFolder.empty());
}

TEST(SettingsRoundTripAndKeepUnknownKeys) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    WriteText(file, R"({"futureOption": [1, 2], "python": "py"})");
    launcher::Settings settings;
    settings.anyps5Folder = "C:\\dev\\AnyPS5";
    settings.gamesFolder = "D:\\Παιχνίδια";
    settings.launch = {"--aps5-report=off", {{"ANYPS5_GPU_INDEX", "1"}}};
    SaveSettings(file, settings);
    const auto loaded = LoadSettings(file);
    CHECK(loaded.existed);
    CHECK(loaded.error.empty());
    CHECK_EQ(loaded.settings.anyps5Folder, settings.anyps5Folder);
    CHECK_EQ(loaded.settings.gamesFolder, settings.gamesFolder);
    CHECK(loaded.settings.launch == settings.launch);
    CHECK(ReadText(file).find("python") == std::string::npos);
    CHECK(ReadText(file).find("futureOption") != std::string::npos);
    CHECK(!std::filesystem::exists(temp.Path() / "anyps5-launcher.json.tmp"));
}

TEST(InvalidSettingsFileReportsError) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    WriteText(file, "{ broken");
    auto loaded = LoadSettings(file);
    CHECK(loaded.existed);
    CHECK(!loaded.error.empty());
    CHECK(loaded.settings.gamesFolder.empty());
    WriteText(file, R"({"gamesFolder": 5, "anyps5Folder": "X"})");
    loaded = LoadSettings(file);
    CHECK(loaded.error.find("gamesFolder") != std::string::npos);
    CHECK_EQ(loaded.settings.anyps5Folder, std::string("X"));
}

TEST(FindsAnyPS5Tools) {
    fixture::TempDir temp;
    CHECK(!launcher::FindAnyPS5Tools(launcher::ToUtf8(temp.Path())).relinker);
#ifdef _WIN32
    const char* relinker = "build/core/relinker/relinker.exe";
#else
    const char* relinker = "build/core/relinker/relinker";
#endif
    fixture::WriteFolder(temp.Path(), {{relinker, fixture::Bytes("")}});
    const auto tools = launcher::FindAnyPS5Tools(launcher::ToUtf8(temp.Path()));
    CHECK(tools.relinker.has_value());
    CHECK(!launcher::FindAnyPS5Tools("").relinker);
}

TEST(WindowsFlagFollowsTheSystemUnlessSet) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK(launcher::UseWindowsFlag(settings, true));
    CHECK(!launcher::UseWindowsFlag(settings, false));
    SaveSettings(file, settings);
    CHECK(ReadText(file).find("windowsFlag") == std::string::npos);

    settings.windowsFlag = true;  // a Linux launcher converting games for Windows
    SaveSettings(file, settings);
    CHECK(launcher::UseWindowsFlag(LoadSettings(file).settings, false));
    settings.windowsFlag = false;
    SaveSettings(file, settings);
    CHECK(!launcher::UseWindowsFlag(LoadSettings(file).settings, true));
    settings.windowsFlag.reset();
    SaveSettings(file, settings);
    CHECK(ReadText(file).find("windowsFlag") == std::string::npos);
}

TEST(IntelFlagFollowsTheCpuUnlessSet) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK(launcher::UseIntelFlag(settings, true));
    CHECK(!launcher::UseIntelFlag(settings, false));
    SaveSettings(file, settings);
    CHECK(ReadText(file).find("intelFlag") == std::string::npos);
    CHECK(!LoadSettings(file).settings.intelFlag.has_value());

    settings.intelFlag = false;
    SaveSettings(file, settings);
    auto loaded = LoadSettings(file);
    CHECK(loaded.settings.intelFlag.has_value());
    CHECK(!launcher::UseIntelFlag(loaded.settings, true));
    settings.intelFlag = true;
    SaveSettings(file, settings);
    CHECK(launcher::UseIntelFlag(LoadSettings(file).settings, false));

    settings.intelFlag.reset();  // back to the default: the key goes
    SaveSettings(file, settings);
    CHECK(ReadText(file).find("intelFlag") == std::string::npos);

    WriteText(file, R"({"intelFlag": "yes"})");
    loaded = LoadSettings(file);
    CHECK(!loaded.settings.intelFlag.has_value());
    CHECK(!loaded.error.empty());
}

TEST(Ps5AndPs4GamesFolders) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK(launcher::GameFolders(settings).empty());
    settings.gamesFolder = (temp.Path() / "PS5").string();
    settings.ps4GamesFolder = (temp.Path() / "PS4").string();
    SaveSettings(file, settings);
    const auto loaded = LoadSettings(file).settings;
    CHECK_EQ(loaded.ps4GamesFolder, settings.ps4GamesFolder);
    CHECK(launcher::GameFolders(loaded) == (std::vector<std::filesystem::path>{temp.Path() / "PS5", temp.Path() / "PS4"}));

    // Only PS4, the same folder twice, or one inside the other: no game shows twice.
    settings.gamesFolder.clear();
    CHECK(launcher::GameFolders(settings) == (std::vector<std::filesystem::path>{temp.Path() / "PS4"}));
    settings.gamesFolder = settings.ps4GamesFolder;
    CHECK_EQ(launcher::GameFolders(settings).size(), std::size_t{1});
    settings.gamesFolder = (temp.Path() / "Games").string();
    settings.ps4GamesFolder = (temp.Path() / "Games" / "PS4").string();
    CHECK(launcher::GameFolders(settings) == (std::vector<std::filesystem::path>{temp.Path() / "Games"}));
    settings.gamesFolder = (temp.Path() / "Games" / "PS5").string();
    settings.ps4GamesFolder = (temp.Path() / "Games").string();
    CHECK(launcher::GameFolders(settings) == (std::vector<std::filesystem::path>{temp.Path() / "Games"}));
}

TEST(TheWindowOpensWhereItWasOrFitsTheScreen) {
    using launcher::PlaceWindow;
    using launcher::SavedWindow;
    const std::vector<launcher::ScreenArea> laptop{{0, 0, 1366, 728}};
    // First start: 1280x800 at 125% is too big for a small laptop screen.
    auto placed = PlaceWindow(std::nullopt, laptop, 1600, 1000);
    CHECK_EQ(placed.width, 1229);
    CHECK_EQ(placed.height, 655);
    CHECK_EQ(placed.x, (1366 - 1229) / 2);
    CHECK_EQ(placed.y, (728 - 655) / 2);
    // On a big screen the default size stays.
    placed = PlaceWindow(std::nullopt, {{0, 0, 2560, 1400}}, 1600, 1000);
    CHECK_EQ(placed.width, 1600);
    CHECK_EQ(placed.x, 480);

    // Where it was, as it was.
    const std::vector<launcher::ScreenArea> two{{0, 0, 1920, 1040}, {1920, 0, 2560, 1400}};
    placed = PlaceWindow(SavedWindow{2100, 100, 1500, 900, true}, two, 1280, 800);
    CHECK_EQ(placed.x, 2100);
    CHECK_EQ(placed.width, 1500);
    CHECK(placed.maximized);
    // Half off the screen: moved onto it.
    placed = PlaceWindow(SavedWindow{1500, 500, 1000, 800, false}, {{0, 0, 1920, 1040}}, 1280, 800);
    CHECK_EQ(placed.x, 920);
    CHECK_EQ(placed.y, 240);
    // Bigger than the screen it is on now: made to fit.
    placed = PlaceWindow(SavedWindow{0, 0, 2500, 1400, false}, laptop, 1280, 800);
    CHECK_EQ(placed.width, 1366);
    CHECK_EQ(placed.height, 728);
    // On a screen that is gone: the first start's place.
    placed = PlaceWindow(SavedWindow{2100, 100, 1500, 900, false}, laptop, 1280, 800);
    CHECK_EQ(placed.width, 1229);
    CHECK_EQ(placed.x, (1366 - 1229) / 2);
}

TEST(TheWindowPlaceIsSavedWithTheSettings) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    SaveSettings(file, settings);
    CHECK(!LoadSettings(file).settings.window.has_value());
    settings.window = launcher::SavedWindow{-1200, 40, 1400, 860, true};
    SaveSettings(file, settings);
    const auto window = LoadSettings(file).settings.window;
    CHECK(window.has_value());
    CHECK_EQ(window->x, -1200);
    CHECK_EQ(window->height, 860);
    CHECK(window->maximized);
}

TEST(TrophyCardPlaceAnimationAndStyleAreSavedAndChecked) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK_EQ(settings.trophyPosition, std::string("top-right"));
    CHECK_EQ(settings.trophyAnimation, std::string("slide"));
    CHECK_EQ(settings.trophyStyle, std::string("classic"));
    settings.trophyPosition = "bottom-left";
    settings.trophyAnimation = "fade";
    settings.trophyStyle = "medal";
    SaveSettings(file, settings);
    auto loaded = LoadSettings(file).settings;
    CHECK_EQ(loaded.trophyPosition, std::string("bottom-left"));
    CHECK_EQ(loaded.trophyAnimation, std::string("fade"));
    CHECK_EQ(loaded.trophyStyle, std::string("medal"));
    // Anything else: the defaults.
    {
        std::ofstream stream(file, std::ios::trunc);
        stream << R"({"trophyPosition": "middle", "trophyAnimation": "spin", "trophyStyle": "disco"})";
    }
    loaded = LoadSettings(file).settings;
    CHECK_EQ(loaded.trophyPosition, std::string("top-right"));
    CHECK_EQ(loaded.trophyAnimation, std::string("slide"));
    CHECK_EQ(loaded.trophyStyle, std::string("classic"));
}

TEST(HomeMusicVolumeIsSavedAndKeptInRange) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK_EQ(settings.homeMusicVolume, 50);
    settings.homeMusicVolume = 0;
    SaveSettings(file, settings);
    CHECK_EQ(LoadSettings(file).settings.homeMusicVolume, 0);
    WriteText(file, R"({"homeMusicVolume": 250})");
    CHECK_EQ(LoadSettings(file).settings.homeMusicVolume, 100);
    WriteText(file, R"({"homeMusicVolume": "loud"})");
    const auto loaded = LoadSettings(file);
    CHECK_EQ(loaded.settings.homeMusicVolume, 50);
    CHECK(!loaded.error.empty());
}

TEST(CoverSizeIsSavedAndKeptInRange) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK_EQ(settings.coverSize, 100);
    settings.coverSize = 150;
    SaveSettings(file, settings);
    CHECK_EQ(LoadSettings(file).settings.coverSize, 150);
    WriteText(file, R"({"coverSize": 5})");
    CHECK_EQ(LoadSettings(file).settings.coverSize, launcher::MinCoverSize);
    WriteText(file, R"({"coverSize": 900})");
    CHECK_EQ(LoadSettings(file).settings.coverSize, launcher::MaxCoverSize);
    WriteText(file, R"({"coverSize": "big"})");
    const auto loaded = LoadSettings(file);
    CHECK_EQ(loaded.settings.coverSize, 100);
    CHECK(!loaded.error.empty());
}

TEST(TheLogTextSizeIsSavedAndKeptInRange) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK_EQ(settings.logTextSize, 100);
    settings.logTextSize = 150;
    SaveSettings(file, settings);
    CHECK_EQ(LoadSettings(file).settings.logTextSize, 150);
    WriteText(file, R"({"logTextSize": 5})");
    CHECK_EQ(LoadSettings(file).settings.logTextSize, launcher::MinLogTextSize);
    WriteText(file, R"({"logTextSize": 900})");
    CHECK_EQ(LoadSettings(file).settings.logTextSize, launcher::MaxLogTextSize);
    WriteText(file, R"({"logTextSize": 4294967396})");  // 100 in 32 bits
    CHECK_EQ(LoadSettings(file).settings.logTextSize, launcher::MaxLogTextSize);
    WriteText(file, R"({"logTextSize": "big"})");
    const auto loaded = LoadSettings(file);
    CHECK_EQ(loaded.settings.logTextSize, 100);
    CHECK(!loaded.error.empty());
}

TEST(TheConsoleIsKeptForTheNextStart) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK(settings.console.empty());
    settings.console = "window";
    settings.consoleHeight = 400;
    settings.consoleWindow = launcher::SavedWindow{-900, 40, 800, 500, true};
    SaveSettings(file, settings);
    auto loaded = LoadSettings(file);
    CHECK_EQ(loaded.settings.console, std::string("window"));
    CHECK_EQ(loaded.settings.consoleHeight, 400);
    CHECK(loaded.settings.consoleWindow.has_value());
    CHECK_EQ(loaded.settings.consoleWindow->x, -900);
    CHECK_EQ(loaded.settings.consoleWindow->height, 500);
    CHECK(loaded.settings.consoleWindow->maximized);
    CHECK(!loaded.settings.window.has_value());
    WriteText(file, R"({"console": "ceiling", "consoleHeight": 3, "consoleWindow": {"x": 1, "y": 2, "width": 0, "height": 5}})");
    loaded = LoadSettings(file);
    CHECK(loaded.settings.console.empty());
    CHECK_EQ(loaded.settings.consoleHeight, launcher::MinConsoleHeight);
    CHECK(!loaded.settings.consoleWindow.has_value());
    CHECK(loaded.error.empty());
}

TEST(PcSettingsAreSavedAndChecked) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK_EQ(settings.pc.dateFormat, std::string("auto"));
    settings.pc = {"Radeon RX 7800", "Headset", "always", "2", "0"};
    SaveSettings(file, settings);
    CHECK(LoadSettings(file).settings.pc == settings.pc);
    // AnyPS5 refuses values it doesn't know, so they don't get that far.
    WriteText(file, R"({"padIdentify": "sometimes", "dateFormat": "7", "timeFormat": ""})");
    CHECK(LoadSettings(file).settings.pc == launcher::PcSettings());
}

TEST(LogViewerSettingIsSaved) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK(settings.logViewer);
    CHECK(settings.keepDlcPackages);
    settings.logViewer = false;
    settings.keepDlcPackages = false;
    SaveSettings(file, settings);
    CHECK(!LoadSettings(file).settings.logViewer);
    CHECK(!LoadSettings(file).settings.keepDlcPackages);
}

TEST(TheGameOverlayIsOnUntilTurnedOff) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK(settings.gameOverlay);
    settings.gameOverlay = false;
    SaveSettings(file, settings);
    CHECK(!LoadSettings(file).settings.gameOverlay);
    WriteText(file, R"({"theme": "dark"})");
    CHECK(LoadSettings(file).settings.gameOverlay);
}

TEST(TvModeIsKeptForTheNextStart) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "anyps5-launcher.json";
    launcher::Settings settings;
    CHECK(!settings.tvMode);
    settings.tvMode = true;
    SaveSettings(file, settings);
    CHECK(LoadSettings(file).settings.tvMode);
    WriteText(file, R"({"tvMode": "yes"})");
    const auto loaded = LoadSettings(file);
    CHECK(!loaded.settings.tvMode);
    CHECK(!loaded.error.empty());
}
