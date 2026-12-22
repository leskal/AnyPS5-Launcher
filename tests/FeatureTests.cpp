#include <filesystem>
#include <fstream>
#include <string>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Diagnosis.hpp"
#include "core/FileOps.hpp"
#include "core/GameSettings.hpp"
#include "core/Launch.hpp"
#include "core/LaunchOptions.hpp"
#include "core/Job.hpp"
#include "core/SaveBackup.hpp"

namespace {

void WriteText(const std::filesystem::path& file, const std::string& text) {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string ReadText(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

std::string EnvValue(const std::vector<std::pair<std::string, std::string>>& env, const std::string& name) {
    for (const auto& [key, value] : env) {
        if (key == name) return value;
    }
    return "<unset>";
}

}

TEST(PcSettingsReachEveryGame) {
    launcher::PcSettings pc;
    launcher::GameSettings game;
    auto env = launcher::RunSettingsEnvironment(pc, game);
    CHECK_EQ(env.size(), std::size_t(2));  // only the clock, like the system's
    CHECK_EQ(EnvValue(env, "ANYPS5_DATE_FORMAT"), std::string("auto"));
    CHECK_EQ(EnvValue(env, "ANYPS5_TIME_FORMAT"), std::string("auto"));
    pc = {"Radeon RX 7800", "Headset", "connect", "1", "1"};
    env = launcher::RunSettingsEnvironment(pc, game);
    CHECK_EQ(EnvValue(env, "ANYPS5_GPU"), std::string("Radeon RX 7800"));
    CHECK_EQ(EnvValue(env, "ANYPS5_AUDIO_IN_DEVICE"), std::string("Headset"));
    CHECK_EQ(EnvValue(env, "ANYPS5_PAD_IDENTIFY"), std::string("connect"));
    CHECK_EQ(EnvValue(env, "ANYPS5_ASPECT"), std::string("<unset>"));
    // One game on another card, and one on whichever AnyPS5 picks.
    game.graphicsCard = "Intel Arc";
    game.aspect = "stretch";
    env = launcher::RunSettingsEnvironment(pc, game);
    CHECK_EQ(EnvValue(env, "ANYPS5_GPU"), std::string("Intel Arc"));
    CHECK_EQ(EnvValue(env, "ANYPS5_ASPECT"), std::string("stretch"));
    game.graphicsCard = launcher::AutomaticCard;
    CHECK_EQ(EnvValue(launcher::RunSettingsEnvironment(pc, game), "ANYPS5_GPU"), std::string("<unset>"));

    fixture::TempDir temp;
    const auto file = temp.Path() / "PPSA00001.json";
    launcher::SaveGameSettings(file, game);
    CHECK(launcher::LoadGameSettings(file) == game);
}

TEST(GameSettingsBecomeEnvironment) {
    launcher::GameSettings settings;
    CHECK(launcher::GameSettingsEnvironment(settings).empty());
    settings.screen = "borderless";
    settings.presentMode = "mailbox";
    settings.fpsLimit = "59.94";
    settings.upscale = "fsr";
    settings.fsrSharpness = "0.5";
    settings.overlay = "1";
    settings.overlayPosition = "br";
    settings.language = "25";
    settings.volume = "100";  // the default: not passed
    settings.rumble = "0";
    settings.muteOnFocusLoss = true;
    settings.shaderCache = false;
    const auto env = launcher::GameSettingsEnvironment(settings);
    CHECK_EQ(EnvValue(env, "ANYPS5_FULLSCREEN"), std::string("borderless"));
    CHECK_EQ(EnvValue(env, "ANYPS5_PRESENT_MODE"), std::string("mailbox"));
    CHECK_EQ(EnvValue(env, "ANYPS5_FPS_LIMIT"), std::string("59.94"));
    CHECK_EQ(EnvValue(env, "ANYPS5_FSR_SHARPNESS"), std::string("0.5"));
    CHECK_EQ(EnvValue(env, "ANYPS5_OVERLAY_POS"), std::string("br"));
    CHECK_EQ(EnvValue(env, "ANYPS5_LANGUAGE"), std::string("25"));
    CHECK_EQ(EnvValue(env, "ANYPS5_VOLUME"), std::string("<unset>"));
    CHECK_EQ(EnvValue(env, "ANYPS5_RUMBLE"), std::string("0"));
    CHECK_EQ(EnvValue(env, "ANYPS5_MUTE_ON_FOCUS_LOSS"), std::string("1"));
    CHECK_EQ(EnvValue(env, "ANYPS5_NO_SHADER_CACHE"), std::string("1"));

    fixture::TempDir temp;
    const auto file = temp.Path() / "settings" / "PPSA00001.json";
    launcher::SaveGameSettings(file, settings);
    CHECK(launcher::LoadGameSettings(file) == settings);
    // A value AnyPS5 would refuse is dropped, so the game still starts.
    WriteText(file, R"({"presentMode":"vsync","fpsLimit":"0.1","volume":"150","screen":"borderless"})");
    const auto loaded = launcher::LoadGameSettings(file);
    CHECK(loaded.presentMode.empty());
    CHECK(loaded.fpsLimit.empty());
    CHECK(loaded.volume.empty());
    CHECK_EQ(loaded.screen, std::string("borderless"));
    CHECK(launcher::ValidFpsLimit("30"));
    CHECK(!launcher::ValidFpsLimit("30.1234"));
    CHECK(!launcher::ValidSharpness("2.5"));
}

TEST(SplitsLaunchArguments) {
    using List = std::vector<std::string>;
    CHECK(launcher::SplitArguments("") == List{});
    CHECK(launcher::SplitArguments("  -a   --b=1\t-c ") == (List{"-a", "--b=1", "-c"}));
    CHECK(launcher::SplitArguments("--name=\"my value\" 'x y' \"\"") == (List{"--name=my value", "x y", ""}));
    CHECK(launcher::SplitArguments("C:\\Games\\a.ini \"D:\\My Games\\b\"") == (List{"C:\\Games\\a.ini", "D:\\My Games\\b"}));
    CHECK(launcher::SplitArguments("-x \"not closed") == (List{"-x", "not closed"}));
    CHECK(launcher::SplitArguments("it's") == (List{"its"}));
}

TEST(ChecksLaunchVariables) {
    using launcher::VariableProblem;
    CHECK(launcher::ValidVariableName("ANYPS5_GPU_INDEX"));
    CHECK(launcher::ValidVariableName("_x1"));
    CHECK(!launcher::ValidVariableName("1X"));
    CHECK(!launcher::ValidVariableName("A-B"));
    CHECK(!launcher::ValidVariableName(""));
    CHECK(launcher::LauncherVariable("ANYPS5_LOG_FILE"));
    CHECK(launcher::LauncherVariable("anyps5_log_file"));
    CHECK(!launcher::LauncherVariable("ANYPS5_GPU_INDEX"));
    CHECK(launcher::CheckVariables({{"ANYPS5_GPU_INDEX", "1"}, {"", ""}}).problem == VariableProblem::None);
    CHECK(launcher::CheckVariables({{"", "1"}}).problem == VariableProblem::NoName);
    CHECK(launcher::CheckVariables({{"A B", "1"}}).problem == VariableProblem::BadName);
    CHECK(launcher::CheckVariables({{"ANYPS5_SCREENSHOTS", "x"}}).problem == VariableProblem::Locked);
    const auto twice = launcher::CheckVariables({{"A", "1"}, {"A", "2"}});
    CHECK(twice.problem == VariableProblem::Twice);
    CHECK_EQ(twice.name, std::string("A"));
    const launcher::LaunchVariables usable{{"A", "2"}, {"B", ""}};
    CHECK(launcher::UsableVariables({{"A", "1"}, {"", "x"}, {"B", ""}, {"ANYPS5_LOG_FILE", "y"}, {"A", "2"}}) == usable);
}

TEST(LaunchOptionsReachTheGame) {
    launcher::RunPlan plan;
    plan.environment = {{"ANYPS5_LOG_FILE", "game.log"}, {"ANYPS5_VOLUME", "50"}, {"APS5_TITLE_SETTING", "7"}};
    launcher::LaunchOptions everyGame{"--aps5-report=off", {{"ANYPS5_GPU_INDEX", "1"}, {"ANYPS5_VOLUME", "80"}}};
    launcher::LaunchOptions game{"-nosplash \"a b\"", {{"ANYPS5_GPU_INDEX", "0"}, {"ANYPS5_LOG_FILE", "elsewhere.log"}}};
    launcher::AddLaunchOptions(plan, everyGame, game);
    CHECK(plan.arguments == (std::vector<std::string>{"--aps5-report=off", "-nosplash", "a b"}));
    CHECK_EQ(EnvValue(plan.environment, "ANYPS5_GPU_INDEX"), std::string("0"));      // the game's own wins
    CHECK_EQ(EnvValue(plan.environment, "ANYPS5_VOLUME"), std::string("80"));        // over a game setting
    CHECK_EQ(EnvValue(plan.environment, "ANYPS5_LOG_FILE"), std::string("game.log"));  // the launcher's stays
    CHECK_EQ(EnvValue(plan.environment, "APS5_TITLE_SETTING"), std::string("7"));
    std::size_t gpu = 0;
    for (const auto& entry : plan.environment) gpu += entry.first == "ANYPS5_GPU_INDEX" ? 1 : 0;
    CHECK_EQ(gpu, std::size_t(1));
    // "Play with options...": its arguments instead of both saved ones; the variables stay.
    const std::string thisTime = "--once";
    launcher::AddLaunchOptions(plan, everyGame, game, &thisTime);
    CHECK(plan.arguments == (std::vector<std::string>{"--once"}));
    CHECK_EQ(EnvValue(plan.environment, "ANYPS5_GPU_INDEX"), std::string("0"));
    CHECK_EQ(launcher::DescribeLaunchOptions(game), std::string("ANYPS5_GPU_INDEX=0 -nosplash \"a b\""));

    // Saved with the game's settings; unusable variables are dropped.
    fixture::TempDir temp;
    const auto file = temp.Path() / "PPSA00001.json";
    launcher::GameSettings settings;
    settings.launch = game;
    launcher::SaveGameSettings(file, settings);
    const auto loaded = launcher::LoadGameSettings(file);
    CHECK_EQ(loaded.launch.arguments, game.arguments);
    CHECK(loaded.launch.variables == (launcher::LaunchVariables{{"ANYPS5_GPU_INDEX", "0"}}));
    WriteText(file, R"({"arguments":"-x","variables":[{"name":"A","value":"1"},{"name":"bad name","value":"2"},{"value":"3"},"junk",{"name":"B"}]})");
    CHECK(launcher::LoadGameSettings(file).launch == (launcher::LaunchOptions{"-x", {{"A", "1"}, {"B", ""}}}));
}

TEST(DiagnosesRuns) {
    using Level = launcher::RunDiagnosis::Level;
    launcher::RunReport clean;
    clean.exit = "clean";
    clean.summary = "clean after 60 s";
    CHECK(launcher::DiagnoseRun(clean, "a host type out of memory was given a fallback", 0, false).level == Level::Fine);
    CHECK(launcher::DiagnoseRun(std::nullopt, "", std::nullopt, true).level == Level::Stopped);

    launcher::RunReport missing;
    missing.exit = "abort";
    missing.stopKind = "missing-function";
    missing.missingFunction = "libScePad::scePadBondUpdateInit";
    const auto needs = launcher::DiagnoseRun(missing, "", 3, false);
    CHECK(needs.level == Level::Problem);
    CHECK_EQ(needs.detail, std::string("libScePad::scePadBondUpdateInit"));

    const auto crash = launcher::DiagnoseRun(std::nullopt, "loading\r\n\nFATAL: unhandled exception 0xc0000005 on thread 12 'main'\r\n  rip in nvgpucomp64.dll\n",
                                            -1073741819, false);
    CHECK(crash.headline.find("access violation") != std::string::npos);
    CHECK(crash.headline.find("0xC0000005") != std::string::npos);
    CHECK(crash.hint.find("NVIDIA") != std::string::npos);
    const auto module = launcher::DiagnoseRun(std::nullopt, "FAIL: dependency module not found: libSceFoo.prx\n", 1, false);
    CHECK(module.headline.find("module") != std::string::npos);
    CHECK_EQ(module.detail, std::string("FAIL: dependency module not found: libSceFoo.prx"));
    const auto lost = launcher::DiagnoseRun(std::nullopt, "vkQueueSubmit: VK_ERROR_DEVICE_LOST\n", 1, false);
    CHECK(lost.headline.find("GPU") != std::string::npos);
    const auto code = launcher::DiagnoseRun(std::nullopt, "", 7, false);
    CHECK(code.headline.find("exit code 7") != std::string::npos);
}

TEST(LogTailAndLatestLog) {
    fixture::TempDir temp;
    launcher::Layout layout{temp.Path() / "userdata", temp.Path() / "library", "Player"};
    WriteText(layout.Logs("PPSA00001") / "install.log", "install");
    WriteText(layout.Logs("PPSA00001") / "2026-11-20_10-00-00.log", "old");
    WriteText(layout.Logs("PPSA00001") / "2026-11-24_19-00-00.log", std::string(100, 'x') + "\nlast line\n");
    const auto latest = launcher::LatestRunLog(layout, "PPSA00001");
    CHECK(latest.has_value());
    CHECK_EQ(latest->filename().string(), std::string("2026-11-24_19-00-00.log"));
    CHECK_EQ(launcher::ReadLogTail(*latest, 20), std::string("last line\n"));
    CHECK(!launcher::LatestRunLog(layout, "PPSA00002").has_value());
}

TEST(SavesAreBackedUpAndRestored) {
    fixture::TempDir temp;
    launcher::Layout layout{temp.Path() / "userdata", temp.Path() / "library", "Player"};
    launcher::JobControl control;
    CHECK(!launcher::HasSaves(layout, "PPSA00001"));
    CHECK_THROWS(launcher::BackUpSaves(layout, "PPSA00001", control));

    WriteText(layout.Saves("PPSA00001") / "_sd" / "SAVE0" / "sdimg_SAVE0", "first save");
    WriteText(layout.Saves("PPSA00001") / "_sd_mem" / "mem.bin", "memory");
    WriteText(layout.Trophies("PPSA00001") / "1_0.txt", "3 63000000000000000\n");
    const auto first = launcher::BackUpSaves(layout, "PPSA00001", control);
    CHECK(std::filesystem::is_regular_file(first));
    CHECK(first.parent_path() == temp.Path() / "userdata" / "backups" / "Player" / "PPSA00001");

    // Play on: the save changes, a new one appears, the memory file goes.
    WriteText(layout.Saves("PPSA00001") / "_sd" / "SAVE0" / "sdimg_SAVE0", "second save");
    WriteText(layout.Saves("PPSA00001") / "_sd" / "SAVE1" / "sdimg_SAVE1", "another");
    std::filesystem::remove_all(layout.Saves("PPSA00001") / "_sd_mem");

    const auto kept = launcher::RestoreSaves(layout, "PPSA00001", first, control);
    CHECK(kept.has_value());
    CHECK_EQ(ReadText(layout.Saves("PPSA00001") / "_sd" / "SAVE0" / "sdimg_SAVE0"), std::string("first save"));
    CHECK(!std::filesystem::exists(layout.Saves("PPSA00001") / "_sd" / "SAVE1"));
    CHECK_EQ(ReadText(layout.Saves("PPSA00001") / "_sd_mem" / "mem.bin"), std::string("memory"));
    CHECK_EQ(ReadText(layout.Trophies("PPSA00001") / "1_0.txt"), std::string("3 63000000000000000\n"));
    CHECK(!std::filesystem::exists(layout.Saves("PPSA00001").parent_path() / "PPSA00001.restoring"));

    // The state before the restore was kept, and lists with the first.
    const auto backups = launcher::ListSaveBackups(layout, "PPSA00001");
    CHECK_EQ(backups.size(), std::size_t{2});
    CHECK(backups[0].file.filename() >= backups[1].file.filename());
    launcher::RestoreSaves(layout, "PPSA00001", *kept, control);
    CHECK_EQ(ReadText(layout.Saves("PPSA00001") / "_sd" / "SAVE1" / "sdimg_SAVE1"), std::string("another"));
    CHECK_EQ(backups[1].created.size(), std::size_t{19});
}

#include <chrono>
#include <thread>

#include "core/LaunchLinks.hpp"
#include "core/SaveSync.hpp"
#include "core/Session.hpp"
#include "core/SelfUpdate.hpp"
#include "core/Playtime.hpp"
#include "core/Versions.hpp"
#include "core/ZipStore.hpp"

TEST(LinksAndArguments) {
    using Kind = launcher::LaunchRequest::Kind;
    const auto play = launcher::ParseLink("anyps5://play/ppsa01234/");
    CHECK(play.has_value());
    CHECK(play->kind == Kind::Play);
    CHECK_EQ(play->titleId, std::string("PPSA01234"));
    CHECK(launcher::ParseLink("ANYPS5://game/PPSA01234")->kind == Kind::Select);
    CHECK(!launcher::ParseLink("anyps5://play/../etc").has_value());
    CHECK(!launcher::ParseLink("anyps5://delete/PPSA01234").has_value());
    CHECK(!launcher::ParseLink("https://play/PPSA01234").has_value());
    const auto args = launcher::ParseArguments({"anyps5-launcher.exe", "--play", "PPSA00001"});
    CHECK(args.has_value());
    CHECK_EQ(launcher::LinkFor(*args), std::string("anyps5://play/PPSA00001"));
    CHECK(launcher::ParseRequest(launcher::FormatRequest(*args)) == args);
    CHECK(!launcher::ParseArguments({"anyps5-launcher.exe"}).has_value());
}

TEST(FindsLauncherUpdates) {
    std::vector<launcher::Release> releases(3);
    releases[0].tag = "v0.2.0";
    releases[0].assets.push_back({launcher::LauncherAssetName("v0.2.0"), "https://example/a", 10, ""});
    releases[1].tag = "v0.3.0";
    releases[1].prerelease = true;
    releases[1].assets.push_back({launcher::LauncherAssetName("v0.3.0"), "https://example/b", 10, ""});
    releases[2].tag = "v0.2.1";  // no Windows zip
    const auto update = launcher::FindLauncherUpdate(releases, "0.1.0");
    CHECK(update.has_value());
    CHECK_EQ(update->release.tag, std::string("v0.2.0"));
    CHECK(!launcher::FindLauncherUpdate(releases, "0.2.0").has_value());
    CHECK(!launcher::FindLauncherUpdate(releases, "v0.10.0").has_value());
}

TEST(SwapsTheLauncherExe) {
    fixture::TempDir temp;
    const auto current = temp.Path() / "anyps5-launcher.exe";
    const auto fresh = temp.Path() / "update" / "v0.2.0" / "files" / "anyps5-launcher.exe";
    WriteText(current, "old");
    WriteText(fresh, "new");
    launcher::SwapLauncherExe(current, fresh);
    CHECK_EQ(ReadText(current), std::string("new"));
    CHECK_EQ(ReadText(temp.Path() / "anyps5-launcher.exe.old"), std::string("old"));
    launcher::CleanUpLauncherUpdate(current, temp.Path());
    CHECK(!std::filesystem::exists(temp.Path() / "anyps5-launcher.exe.old"));
    CHECK(!std::filesystem::exists(temp.Path() / "update"));
}

TEST(PlaytimeAddsUpAndSurvivesBadFiles) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "profile" / "playtime.json";
    CHECK(launcher::LoadPlaytimes(file).empty());
    auto record = launcher::AddPlaytime(file, "PPSA01001", 125, true, 1795000000);
    CHECK_EQ(record.seconds, std::uint64_t{125});
    CHECK_EQ(record.sessions, 1);
    record = launcher::AddPlaytime(file, "PPSA01001", 60, false, 1795000060);  // same session, a minute later
    CHECK_EQ(record.seconds, std::uint64_t{185});
    CHECK_EQ(record.sessions, 1);
    launcher::AddPlaytime(file, "PPSA01002", 30, true, 1795000100);
    const auto loaded = launcher::LoadPlaytimes(file);
    CHECK_EQ(loaded.size(), std::size_t{2});
    CHECK_EQ(loaded.at("PPSA01001").seconds, std::uint64_t{185});
    CHECK_EQ(loaded.at("PPSA01001").lastPlayed, std::int64_t{1795000060});
    CHECK(!std::filesystem::exists(temp.Path() / "profile" / "playtime.json.partial"));

    WriteText(file, R"({"games": {"PPSA1": {"seconds": -5}, "PPSA2": {"seconds": 90, "sessions": 2}, "PPSA3": "x"}})");
    const auto mixed = launcher::LoadPlaytimes(file);
    CHECK_EQ(mixed.size(), std::size_t{1});
    CHECK_EQ(mixed.at("PPSA2").sessions, 2);
    WriteText(file, "not json");
    CHECK(launcher::LoadPlaytimes(file).empty());
}

TEST(PlaytimeReadsLikeAPerson) {
    CHECK_EQ(launcher::FormatPlaytime(0), std::string("Under a minute"));
    CHECK_EQ(launcher::FormatPlaytime(59), std::string("Under a minute"));
    CHECK_EQ(launcher::FormatPlaytime(45 * 60 + 30), std::string("45 min"));
    CHECK_EQ(launcher::FormatPlaytime(3 * 3600), std::string("3 h"));
    CHECK_EQ(launcher::FormatPlaytime(3 * 3600 + 10 * 60), std::string("3 h 10 min"));
    CHECK_EQ(launcher::FormatPlaytime(120 * 3600 + 59 * 60), std::string("120 h"));
}

TEST(AllSavesGoInOneZip) {
    fixture::TempDir temp;
    const auto userdata = temp.Path() / "userdata";
    launcher::Layout player{userdata, temp.Path() / "library", "Player"};
    launcher::Layout guest{userdata, temp.Path() / "library", "Guest"};
    launcher::JobControl control;
    const auto zip = temp.Path() / "out" / "saves.zip";
    std::filesystem::create_directories(zip.parent_path());
    CHECK_THROWS(launcher::BackUpAllSaves(userdata, {"Player"}, zip, control));

    WriteText(player.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", "one");
    WriteText(player.Trophies("PPSA00002") / "1_0.txt", "3 63000000000000000\n");  // trophies only
    WriteText(guest.Saves("PPSA00001") / "_sd_mem" / "mem.bin", "guest");
    std::filesystem::create_directories(guest.Saves("PPSA00009"));  // an empty folder isn't a game with saves

    launcher::JobControl progress;
    auto result = launcher::BackUpAllSaves(userdata, {"Player"}, zip, progress);
    // Copied in, then read back whole and compared: the progress counts both.
    CHECK_EQ(progress.Done(), progress.Total());
    CHECK(progress.Total() >= 2 * (std::string("one").size() + std::string("3 63000000000000000\n").size()));
    CHECK_EQ(result.profiles, 1);
    CHECK_EQ(result.games, 2);
    {
        launcher::ZipReader reader(zip);
        CHECK(reader.Find("Player/PPSA00001/_sd/SAVE0/data") != nullptr);
        CHECK(reader.Find("Player/PPSA00002/_trophy/1_0.txt") != nullptr);
        CHECK(reader.Find("Guest/PPSA00001/_sd_mem/mem.bin") == nullptr);
    }
    // All profiles, over the same file.
    result = launcher::BackUpAllSaves(userdata, {"Guest", "Player"}, zip, control);
    CHECK_EQ(result.profiles, 2);
    CHECK_EQ(result.games, 3);
    launcher::ZipReader reader(zip);
    CHECK_EQ(reader.Entries().size(), std::size_t{3});
    const auto* guestSave = reader.Find("Guest/PPSA00001/_sd_mem/mem.bin");
    CHECK(guestSave != nullptr);
    const auto bytes = reader.ReadAll(*guestSave);
    CHECK_EQ(std::string(bytes.begin(), bytes.end()), std::string("guest"));
    CHECK(!std::filesystem::exists(temp.Path() / "out" / "saves.zip.partial"));
}

TEST(ABackupZipIsReadAndRestoredGameByGame) {
    fixture::TempDir temp;
    const auto userdata = temp.Path() / "userdata";
    launcher::Layout player{userdata, temp.Path() / "library", "Player"};
    launcher::Layout guest{userdata, temp.Path() / "library", "Guest"};
    launcher::CreateProfile(player);
    WriteText(player.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", "one");
    WriteText(player.Trophies("PPSA00002") / "1_0.txt", "3 63000000000000000\n");
    WriteText(guest.Saves("PPSA00001") / "_sd_mem" / "mem.bin", "guest");
    launcher::JobControl control;
    const auto zip = temp.Path() / "saves.zip";
    launcher::BackUpAllSaves(userdata, {"Guest", "Player"}, zip, control);

    // What it holds.
    const auto games = launcher::ReadSavesBackup(zip);
    CHECK_EQ(games.size(), std::size_t{3});
    CHECK_EQ(games[0].profile, std::string("Guest"));
    CHECK_EQ(games[0].serial, std::string("PPSA00001"));
    CHECK(games[0].saves && !games[0].trophies);
    CHECK_EQ(games[2].serial, std::string("PPSA00002"));
    CHECK(!games[2].saves && games[2].trophies);
    CHECK_EQ(games[1].size, std::uint64_t{3});

    // Played on since: the restore puts the backup's back, and keeps what was there.
    WriteText(player.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", "later");
    WriteText(player.Saves("PPSA00001") / "_sd" / "SAVE1" / "data", "new slot");
    launcher::JobControl restore;
    CHECK_EQ(launcher::RestoreFromBackup(userdata, zip, {{games[1], "Player"}}, restore), 1);
    CHECK_EQ(ReadText(player.Saves("PPSA00001") / "_sd" / "SAVE0" / "data"), std::string("one"));
    CHECK(!std::filesystem::exists(player.Saves("PPSA00001") / "_sd" / "SAVE1"));
    CHECK_EQ(launcher::ListSaveBackups(player, "PPSA00001").size(), std::size_t{1});
    CHECK_EQ(restore.Done(), restore.Total());

    // Into another profile, one that doesn't exist yet: it is made.
    launcher::JobControl into;
    CHECK_EQ(launcher::RestoreFromBackup(userdata, zip, {{games[0], "Friend"}, {games[2], "Friend"}}, into), 2);
    const launcher::Layout friendLayout{userdata, {}, "Friend"};
    CHECK(std::filesystem::exists(friendLayout.ProfileFile()));
    CHECK_EQ(ReadText(friendLayout.Saves("PPSA00001") / "_sd_mem" / "mem.bin"), std::string("guest"));
    CHECK(std::filesystem::exists(friendLayout.Trophies("PPSA00002") / "1_0.txt"));

    // A game's own backup is read too: its folders say which profile and game.
    const auto own = launcher::ListSaveBackups(player, "PPSA00001").front().file;
    const auto ownGames = launcher::ReadSavesBackup(own);
    CHECK_EQ(ownGames.size(), std::size_t{1});
    CHECK_EQ(ownGames[0].profile, std::string("Player"));
    CHECK_EQ(ownGames[0].serial, std::string("PPSA00001"));
    CHECK_EQ(ownGames[0].prefix, std::string());

    // Any other zip isn't a backup.
    const auto other = temp.Path() / "other.zip";
    {
        launcher::ZipWriter writer(other);
        const std::string text = "hello";
        writer.AddBytes("readme.txt", std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
        writer.Finish();
    }
    CHECK_THROWS(launcher::ReadSavesBackup(other));
}

TEST(ReleaseNotesBecomePlainLines) {
    const auto lines = launcher::ReleaseNoteLines(
        "## What's Changed\r\n* **Faster** Game settings by [leskal](https://github.com/leskal)\r\n- Fix uninstall\r\n\r\n\r\n"
        "**Full Changelog**: https://github.com/x/y/compare/v0.1.3...v0.1.4\r\n");
    CHECK_EQ(lines.size(), std::size_t{3});
    CHECK(lines[0] == (launcher::NoteLine{"What's Changed", true}));
    CHECK(lines[1] == (launcher::NoteLine{"\xE2\x80\xA2 Faster Game settings by leskal", false}));
    CHECK(lines[2] == (launcher::NoteLine{"\xE2\x80\xA2 Fix uninstall", false}));
    // The notes the release workflow writes: New and Fixed, each a heading.
    const auto grouped = launcher::ReleaseNoteLines("## New\n- Pad test\n## Fixed\n- Saves\n\n**Full Changelog**: https://x\n");
    CHECK_EQ(grouped.size(), std::size_t{5});
    CHECK(grouped[0] == (launcher::NoteLine{"New", true}));
    CHECK(grouped[2].text.empty());
    CHECK(grouped[3] == (launcher::NoteLine{"Fixed", true}));
    CHECK_EQ(grouped[4].text, std::string("\xE2\x80\xA2 Saves"));
    CHECK(launcher::ReleaseNoteLines("").empty());
    CHECK_EQ(launcher::ReleaseNoteLines("a\nb\nc\nd", 2).size(), std::size_t{2});
}

TEST(WindowPlacementRoundTrips) {
    const launcher::WindowPlacement placement{-1200, 40, 1600, 900, true};
    const auto argument = launcher::FormatWindowArgument(placement);
    CHECK_EQ(argument, std::string("--window=-1200,40,1600,900,max"));
    const auto parsed = launcher::ParseWindowArgument({"anyps5-launcher.exe", "--updated", argument});
    CHECK(parsed.has_value());
    CHECK_EQ(parsed->x, -1200);
    CHECK_EQ(parsed->height, 900);
    CHECK(parsed->maximized);
    CHECK(!launcher::ParseWindowArgument({"--window=1,2,3"}).has_value());
    CHECK(!launcher::ParseWindowArgument({"--window=1,2,10,10"}).has_value());
    CHECK(!launcher::ParseWindowArgument({"--window=1,2,800,x00"}).has_value());
    CHECK(!launcher::ParseWindowArgument({"--window=1,2,800,600,min"}).has_value());
    CHECK(!launcher::ParseWindowArgument({"--game", "PPSA01234"}).has_value());
}

TEST(VersionPinsAreKept) {
    fixture::TempDir temp;
    launcher::VersionStore store;
    launcher::VersionEntry entry;
    entry.id = "boykopovar/AnyPS5@v0.1.5";
    entry.folder = temp.Path() / "boykopovar" / "AnyPS5" / "v0.1.5";
    store.versions.push_back(entry);
    store.pins["PPSA01234"] = entry.id;
    launcher::SaveVersions(temp.Path(), store);
    auto loaded = launcher::LoadVersions(temp.Path());
    CHECK_EQ(loaded.pins.at("PPSA01234"), entry.id);
    launcher::RemoveVersion(temp.Path(), loaded, entry.id);
    CHECK(loaded.pins.empty());
}

TEST(LocalVersionsHaveNamesNotPaths) {
    fixture::TempDir temp;
    launcher::VersionStore store;
    launcher::VersionEntry local;
    local.id = "local:H:/Games/PS5/AnyPS5/anyps5/leskal/AnyPS5";
    local.folder = temp.Path() / "builds" / "AnyPS5";
    store.versions.push_back(local);
    launcher::VersionEntry release;
    release.id = "boykopovar/AnyPS5@v0.1.5";
    release.repository = "boykopovar/AnyPS5";
    release.tag = "v0.1.5";
    release.folder = temp.Path() / "boykopovar" / "AnyPS5" / "v0.1.5";
    store.versions.push_back(release);

    CHECK_EQ(store.versions[0].Label(), std::string("AnyPS5"));  // the folder's name, not the path
    launcher::RenameVersion(store, local.id, "  My nightly build  ");
    CHECK_EQ(store.versions[0].Label(), std::string("My nightly build"));
    launcher::SaveVersions(temp.Path(), store);
    auto loaded = launcher::LoadVersions(temp.Path());
    CHECK_EQ(loaded.versions[0].name, std::string("My nightly build"));
    CHECK(loaded.versions[1].name.empty());

    // Adding the same folder again keeps the name.
    launcher::PutVersion(loaded, local);
    CHECK_EQ(launcher::FindVersion(loaded, local.id)->Label(), std::string("My nightly build"));

    launcher::RenameVersion(loaded, local.id, std::string(60, 'x'));
    CHECK_EQ(launcher::FindVersion(loaded, local.id)->name.size(), std::size_t{40});
    launcher::RenameVersion(loaded, local.id, "   ");
    CHECK_EQ(launcher::FindVersion(loaded, local.id)->Label(), std::string("AnyPS5"));
    CHECK_THROWS(launcher::RenameVersion(loaded, release.id, "x"));
    CHECK_THROWS(launcher::RenameVersion(loaded, "local:nowhere", "x"));
}

TEST(SavesSyncThroughAFolder) {
    fixture::TempDir temp;
    launcher::JobControl control;
    const auto sync = temp.Path() / "sync";
    launcher::Layout pc1{temp.Path() / "pc1", temp.Path() / "lib1", "Player"};
    launcher::Layout pc2{temp.Path() / "pc2", temp.Path() / "lib2", "Player"};
    using Action = launcher::SyncResult::Action;
    const auto setTime = [](const std::filesystem::path& file, int secondsAgo) {
        std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() - std::chrono::seconds(secondsAgo));
    };

    // PC 1 plays and pushes.
    CHECK(launcher::PullSaves(pc1, "PPSA00001", sync, control).action == Action::Nothing);
    WriteText(pc1.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", "from pc1");
    setTime(pc1.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", 100);
    CHECK(launcher::PushSaves(pc1, "PPSA00001", sync, control).action == Action::Pushed);
    CHECK_EQ(ReadText(launcher::SyncFolderFor(sync, pc1, "PPSA00001") / "_sd" / "SAVE0" / "data"), std::string("from pc1"));
    CHECK(launcher::PushSaves(pc1, "PPSA00001", sync, control).action == Action::Nothing);

    // PC 2 has an older save of its own: it is backed up, then replaced.
    WriteText(pc2.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", "old on pc2");
    setTime(pc2.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", 1000);
    const auto pulled = launcher::PullSaves(pc2, "PPSA00001", sync, control);
    CHECK(pulled.action == Action::Pulled);
    CHECK(pulled.backup.has_value());
    CHECK_EQ(ReadText(pc2.Saves("PPSA00001") / "_sd" / "SAVE0" / "data"), std::string("from pc1"));

    // PC 2 plays on and pushes; the folder's older copy is backed up first.
    WriteText(pc2.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", "pc2 later");
    const auto pushed = launcher::PushSaves(pc2, "PPSA00001", sync, control);
    CHECK(pushed.action == Action::Pushed);
    CHECK(pushed.backup.has_value());
    // PC 1 gets it back.
    CHECK(launcher::PullSaves(pc1, "PPSA00001", sync, control).action == Action::Pulled);
    CHECK_EQ(ReadText(pc1.Saves("PPSA00001") / "_sd" / "SAVE0" / "data"), std::string("pc2 later"));
}

// Windows neither deletes a read-only file nor dates it the usual way.
TEST(ReadOnlySavesSyncBothWays) {
    fixture::TempDir temp;
    launcher::JobControl control;
    const auto sync = temp.Path() / "sync";
    launcher::Layout pc1{temp.Path() / "pc1", temp.Path() / "lib1", "Player"};
    launcher::Layout pc2{temp.Path() / "pc2", temp.Path() / "lib2", "Player"};
    using Action = launcher::SyncResult::Action;
    const auto place = [](const launcher::Layout& pc) { return pc.Saves("PPSA00001") / "_sd" / "SAVE0" / "data"; };
    const auto lock = [](const std::filesystem::path& file, int secondsAgo) {
        std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() - std::chrono::seconds(secondsAgo));
        std::filesystem::permissions(file, std::filesystem::perms::owner_write | std::filesystem::perms::group_write | std::filesystem::perms::others_write, std::filesystem::perm_options::remove);
    };
    const auto rewrite = [&](const launcher::Layout& pc, const std::string& text, int secondsAgo) {
        launcher::RemoveTree(place(pc));
        WriteText(place(pc), text);
        lock(place(pc), secondsAgo);
    };
    rewrite(pc1, "first", 1000);
    // An earlier sync that stopped halfway left a read-only copy.
    const auto left = launcher::SyncFolderFor(sync, pc1, "PPSA00001") / "_sd.partial" / "SAVE0" / "data";
    WriteText(left, "half");
    lock(left, 2000);
    CHECK(launcher::PushSaves(pc1, "PPSA00001", sync, control).action == Action::Pushed);
    CHECK(launcher::PushSaves(pc1, "PPSA00001", sync, control).action == Action::Nothing);  // the date went along
    CHECK(launcher::PullSaves(pc2, "PPSA00001", sync, control).action == Action::Pulled);
    rewrite(pc2, "second", 500);
    CHECK(launcher::PushSaves(pc2, "PPSA00001", sync, control).action == Action::Pushed);
    CHECK(launcher::PullSaves(pc1, "PPSA00001", sync, control).action == Action::Pulled);
    CHECK_EQ(ReadText(place(pc1)), std::string("second"));
}

// The zips syncing makes don't pile up; the ones made otherwise are never touched.
TEST(OnlyTheLastSyncBackupsAreKept) {
    fixture::TempDir temp;
    launcher::JobControl control;
    const auto sync = temp.Path() / "sync";
    launcher::Layout pc{temp.Path() / "pc", temp.Path() / "lib", "Player"};
    const auto folder = launcher::SaveBackupFolder(pc, "PPSA00001");
    std::vector<std::string> others{"2020-01-01_10-00-00.zip", "2020-01-01_10-00-00-2.zip", "2020-01-01_10-00-01-before-sync.zip.partial", "my-sync-folder.zip", "2020-01-01_10-00-00-sync-folder-mine.zip",
                                    "2020-01-01_10-00-00-before-sync2.zip", "2020-01-01_10-00-00-before-sync-.zip", "2020-01-01_10-00-00-before-sync-1.zip", "2020-01-01_10-00-00-before-sync-02.zip"};
    for (const auto& name : others) WriteText(folder / name, "x");
    for (int i = 10; i < 22; ++i) WriteText(folder / ("2021-01-01_10-00-" + std::to_string(i) + (i % 2 ? "-before-sync.zip" : "-sync-folder.zip")), "x");
    WriteText(folder / "2021-01-01_10-00-21-before-sync-2.zip", "x");
    const auto save = pc.Saves("PPSA00001") / "_sd" / "SAVE0" / "data";
    WriteText(save, "one");
    CHECK(launcher::PushSaves(pc, "PPSA00001", sync, control).action == launcher::SyncResult::Action::Pushed);  // replaced nothing: nothing to tidy
    CHECK(std::filesystem::exists(folder / "2021-01-01_10-00-10-sync-folder.zip"));
    WriteText(save, "second");
    const auto pushed = launcher::PushSaves(pc, "PPSA00001", sync, control);
    CHECK(pushed.backup && std::filesystem::exists(*pushed.backup));
    for (const auto& name : others) CHECK(std::filesystem::exists(folder / name));
    std::size_t made = 0;
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        const auto name = entry.path().filename().string();
        if (std::find(others.begin(), others.end(), name) == others.end()) ++made;
    }
    CHECK_EQ(made, launcher::KeptSyncBackups);
    CHECK(!std::filesystem::exists(folder / "2021-01-01_10-00-12-sync-folder.zip"));
    CHECK(std::filesystem::exists(folder / "2021-01-01_10-00-14-sync-folder.zip"));
    // The one just made stays even when the PC's clock went back.
    launcher::PruneSyncBackups(pc, "PPSA00001", 1, folder / "2021-01-01_10-00-14-sync-folder.zip");
    CHECK(std::filesystem::exists(folder / "2021-01-01_10-00-14-sync-folder.zip"));
    CHECK(std::filesystem::exists(*pushed.backup));
    CHECK(!std::filesystem::exists(folder / "2021-01-01_10-00-21-before-sync-2.zip"));
    // Made in the same second: the higher number is the newer one.
    const auto other = launcher::SaveBackupFolder(pc, "PPSA00002");
    for (const char* end : {"", "-2", "-9", "-10"}) WriteText(other / (std::string("2021-01-01_10-00-00-before-sync") + end + ".zip"), "x");
    launcher::PruneSyncBackups(pc, "PPSA00002", 2);
    CHECK(!std::filesystem::exists(other / "2021-01-01_10-00-00-before-sync.zip"));
    CHECK(!std::filesystem::exists(other / "2021-01-01_10-00-00-before-sync-2.zip"));
    CHECK(std::filesystem::exists(other / "2021-01-01_10-00-00-before-sync-9.zip"));
    CHECK(std::filesystem::exists(other / "2021-01-01_10-00-00-before-sync-10.zip"));
}

// The side that changed since the last sync wins, not only the one with the newest file.
TEST(DeletedSavesStayDeletedWhenSynced) {
    fixture::TempDir temp;
    launcher::JobControl control;
    const auto sync = temp.Path() / "sync";
    const std::string serial = "PPSA00001";
    launcher::Layout pc1{temp.Path() / "pc1", temp.Path() / "lib1", "Player"};
    launcher::Layout pc2{temp.Path() / "pc2", temp.Path() / "lib2", "Player"};
    using Action = launcher::SyncResult::Action;
    const auto save = [&](const launcher::Layout& pc, const std::string& name) { return pc.Saves(serial) / "_sd" / name / "data"; };
    const auto write = [&](const launcher::Layout& pc, const std::string& name, const std::string& text, int secondsAgo) {
        WriteText(save(pc, name), text);
        std::filesystem::last_write_time(save(pc, name), std::filesystem::file_time_type::clock::now() - std::chrono::seconds(secondsAgo));
    };
    const auto inFolder = [&](const std::string& name) { return std::filesystem::exists(launcher::SyncFolderFor(sync, pc1, serial) / "_sd" / name / "data"); };

    write(pc1, "SAVE0", "one", 1000);
    write(pc1, "SAVE1", "two", 500);
    CHECK(launcher::PushSaves(pc1, serial, sync, control).action == Action::Pushed);
    CHECK(launcher::PullSaves(pc2, serial, sync, control).action == Action::Pulled);

    // The newest save is deleted on PC 1: Play doesn't bring it back, and it goes from the folder after the run.
    std::filesystem::remove_all(save(pc1, "SAVE1").parent_path());
    CHECK(launcher::PullSaves(pc1, serial, sync, control).action == Action::Nothing);
    CHECK(!std::filesystem::exists(save(pc1, "SAVE1")));
    const auto pushed = launcher::PushSaves(pc1, serial, sync, control);
    CHECK(pushed.action == Action::Pushed);
    CHECK(pushed.backup.has_value());
    CHECK(!inFolder("SAVE1"));

    // The cloud hasn't brought all of it to PC 2 yet: nothing is taken for deleted.
    const auto there = launcher::SyncFolderFor(sync, pc1, serial) / "_sd" / "SAVE0";
    std::filesystem::rename(there, temp.Path() / "late");
    CHECK(launcher::PullSaves(pc2, serial, sync, control).action == Action::Nothing);
    CHECK(std::filesystem::exists(save(pc2, "SAVE0")));
    std::filesystem::create_directories(there.parent_path());
    std::filesystem::rename(temp.Path() / "late", there);
    // Now it has: PC 2 loses the deleted save too, after a backup.
    const auto pulled = launcher::PullSaves(pc2, serial, sync, control);
    CHECK(pulled.action == Action::Pulled);
    CHECK(pulled.backup.has_value());
    CHECK(std::filesystem::exists(save(pc2, "SAVE0")));
    CHECK(!std::filesystem::exists(save(pc2, "SAVE1")));

    // An older save put back from a backup isn't replaced by the folder's either.
    write(pc2, "SAVE0", "from a backup", 5000);
    CHECK(launcher::PullSaves(pc2, serial, sync, control).action == Action::Nothing);
    CHECK(launcher::PushSaves(pc2, serial, sync, control).action == Action::Pushed);
    CHECK(launcher::PullSaves(pc1, serial, sync, control).action == Action::Pulled);
    CHECK_EQ(ReadText(save(pc1, "SAVE0")), std::string("from a backup"));

    // The only save deleted: still not brought back.
    std::filesystem::remove_all(save(pc1, "SAVE0").parent_path());
    CHECK(launcher::PullSaves(pc1, serial, sync, control).action == Action::Nothing);
    CHECK(launcher::PushSaves(pc1, serial, sync, control).action == Action::Pushed);
    CHECK(!inFolder("SAVE0"));

    // Both changed: the newest file decides, as before.
    write(pc1, "SAVE2", "pc1", 300);
    CHECK(launcher::PushSaves(pc1, serial, sync, control).action == Action::Pushed);
    write(pc2, "SAVE3", "pc2", 100);
    CHECK(launcher::PullSaves(pc2, serial, sync, control).action == Action::Nothing);
    CHECK(launcher::PushSaves(pc2, serial, sync, control).action == Action::Pushed);

    // A profile whose folders are gone altogether gets the saves from the folder.
    std::filesystem::remove_all(pc2.Saves(serial));
    CHECK(launcher::PullSaves(pc2, serial, sync, control).action == Action::Pulled);
    CHECK_EQ(ReadText(save(pc2, "SAVE3")), std::string("pc2"));
}

// Synced by a launcher that kept no note of it: the note is made before the deletion.
TEST(ADeletedSaveSyncedByAnOlderLauncherStaysDeleted) {
    fixture::TempDir temp;
    launcher::JobControl control;
    const auto sync = temp.Path() / "sync";
    launcher::Layout pc{temp.Path() / "pc", temp.Path() / "lib", "Player"};
    WriteText(pc.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", "one");
    WriteText(pc.Saves("PPSA00001") / "_sd" / "SAVE1" / "data", "two");
    std::filesystem::last_write_time(pc.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", std::filesystem::file_time_type::clock::now() - std::chrono::seconds(100));
    launcher::PushSaves(pc, "PPSA00001", sync, control);
    std::filesystem::remove_all(pc.Profile() / "sync");
    std::filesystem::remove(launcher::SyncFolderFor(sync, pc, "PPSA00001") / "anyps5-sync.json");

    launcher::RememberSync(pc, "PPSA00001", sync);
    std::filesystem::remove_all(pc.Saves("PPSA00001") / "_sd" / "SAVE1");
    CHECK(launcher::PullSaves(pc, "PPSA00001", sync, control).action == launcher::SyncResult::Action::Nothing);
    CHECK(!std::filesystem::exists(pc.Saves("PPSA00001") / "_sd" / "SAVE1"));
}

// A sync copied the saves but couldn't write its note: the next one makes up for it.
TEST(ASyncNoteThatWasNotWrittenIsMadeLater) {
    fixture::TempDir temp;
    launcher::JobControl control;
    const auto sync = temp.Path() / "sync";
    launcher::Layout pc{temp.Path() / "pc", temp.Path() / "lib", "Player"};
    const auto saves = pc.Saves("PPSA00001") / "_sd";
    const auto note = pc.Profile() / "sync" / "PPSA00001.json";
    using Action = launcher::SyncResult::Action;
    WriteText(saves / "SAVE0" / "data", "one");
    std::filesystem::last_write_time(saves / "SAVE0" / "data", std::filesystem::file_time_type::clock::now() - std::chrono::seconds(100));
    CHECK(launcher::PushSaves(pc, "PPSA00001", sync, control).action == Action::Pushed);
    const auto old = ReadText(note);
    WriteText(saves / "SAVE1" / "data", "two");
    CHECK(launcher::PushSaves(pc, "PPSA00001", sync, control).action == Action::Pushed);
    WriteText(note, old);

    CHECK(launcher::PullSaves(pc, "PPSA00001", sync, control).action == Action::Nothing);
    std::filesystem::remove_all(saves / "SAVE1");
    CHECK(launcher::PullSaves(pc, "PPSA00001", sync, control).action == Action::Nothing);
    CHECK(!std::filesystem::exists(saves / "SAVE1"));
}

// Saves left beside the exe go back before the sync looks: they are the newest.
TEST(SavesLeftByACrashGoBackBeforeTheSync) {
    fixture::TempDir temp;
    launcher::JobControl control;
    const auto sync = temp.Path() / "sync";
    const auto home = temp.Path() / "game";
    launcher::Layout pc{temp.Path() / "pc", temp.Path() / "lib", "Player"};
    const auto saves = pc.Saves("PPSA00001") / "_sd";
    WriteText(saves / "SAVE0" / "data", "before");
    std::filesystem::last_write_time(saves / "SAVE0" / "data", std::filesystem::file_time_type::clock::now() - std::chrono::seconds(100));
    launcher::PushSaves(pc, "PPSA00001", sync, control);
    std::filesystem::create_directories(home);
    launcher::MoveInSession(home, {{"_sd", saves}});
    WriteText(home / "_sd" / "SAVE0" / "data", "progress");

    CHECK_EQ(launcher::MoveOutSession(home).size(), std::size_t{1});
    CHECK(launcher::PullSaves(pc, "PPSA00001", sync, control).action == launcher::SyncResult::Action::Nothing);
    CHECK_EQ(ReadText(saves / "SAVE0" / "data"), std::string("progress"));
    CHECK(launcher::PushSaves(pc, "PPSA00001", sync, control).action == launcher::SyncResult::Action::Pushed);
}

// A file that is there but can't be read is never taken for a missing one.
TEST(FilesThatCannotBeReadAreNotWrittenOver) {
    fixture::TempDir temp;
    const auto playtime = temp.Path() / "playtime.json";
    launcher::AddPlaytime(playtime, "PPSA00001", 360000, true, 1795000000);
    launcher::VersionStore store;
    store.pins["PPSA00001"] = "local:x";
    launcher::SaveVersions(temp.Path(), store);
    const auto versions = temp.Path() / launcher::VersionsFileName;
    {
        const fixture::Unreadable a(playtime);
        const fixture::Unreadable b(versions);
        if (!a.Works()) return;  // root reads everything
        CHECK_THROWS(launcher::LoadPlaytimes(playtime));
        CHECK_THROWS(launcher::AddPlaytime(playtime, "PPSA00002", 60, true, 1795000100));
        const auto unread = launcher::LoadVersions(temp.Path());
        CHECK(unread.unread);
        CHECK_THROWS(launcher::SaveVersions(temp.Path(), unread));
    }
    const auto kept = launcher::LoadPlaytimes(playtime);
    CHECK_EQ(kept.at("PPSA00001").seconds, std::uint64_t{360000});
    CHECK_EQ(launcher::LoadVersions(temp.Path()).pins.size(), std::size_t{1});
}

#ifndef _WIN32
// A backup or a sync that would leave a folder out says so instead.
TEST(SavesInAFolderThatCannotBeReadStopTheBackup) {
    fixture::TempDir temp;
    launcher::JobControl control;
    launcher::Layout pc{temp.Path() / "pc", temp.Path() / "lib", "Player"};
    WriteText(pc.Saves("PPSA00001") / "_sd" / "SAVE0" / "data", "one");
    WriteText(pc.Saves("PPSA00001") / "_sd_mem" / "u1" / "slot0.bin", "two");
    const fixture::Unreadable locked(pc.Saves("PPSA00001") / "_sd_mem" / "u1");
    if (!locked.Works()) return;  // root reads everything
    CHECK(launcher::HasSaves(pc, "PPSA00001"));
    CHECK_THROWS(launcher::BackUpSaves(pc, "PPSA00001", control));
    CHECK_THROWS(launcher::BackUpAllSaves(pc.userdata, {"Player"}, temp.Path() / "all.zip", control));
    CHECK(!std::filesystem::exists(temp.Path() / "all.zip"));
    CHECK_THROWS(launcher::PushSaves(pc, "PPSA00001", temp.Path() / "sync", control));
    CHECK_EQ(launcher::SummarizeSaves(pc.userdata, {"Player"}).games, 1);
}
#endif

// A message with our UTF-8 text and the system's ANSI text after it: the UTF-8 part
// stays as it is (it was read as ANSI as a whole before, and Greek showed as garbage).
TEST(ReadableTextKeepsTheUtf8PartOfAMixedMessage) {
    const std::string utf8 = "cannot move: \xCE\x94\xCE\xB5\xCE\xBD";  // "Δεν"
    CHECK_EQ(launcher::ReadableText(utf8), utf8);
    const auto mixed = launcher::ReadableText(utf8 + ": \xC4\xE5\xED");  // "Δεν" in Windows-1253
    CHECK(mixed.rfind(utf8 + ": ", 0) == 0);
    CHECK(launcher::ReadableText(mixed) == mixed);  // valid UTF-8 now
}
