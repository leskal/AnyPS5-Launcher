#include <fstream>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/LogView.hpp"

using launcher::LogLevel;

namespace {

void Append(const std::filesystem::path& file, const std::string& text) {
    std::ofstream(file, std::ios::binary | std::ios::app) << text;
}

}

TEST(LogLinesAreSortedByLevel) {
    CHECK(launcher::ClassifyLogLine("[Loader] loaded libc.prx") == LogLevel::Normal);
    CHECK(launcher::ClassifyLogLine("FATAL: unhandled exception 0xC0000005") == LogLevel::Error);
    CHECK(launcher::ClassifyLogLine("vkQueueSubmit: VK_ERROR_DEVICE_LOST") == LogLevel::Error);
    CHECK(launcher::ClassifyLogLine("dependency module not found: libSceFoo") == LogLevel::Error);
    CHECK(launcher::ClassifyLogLine("[Warning] shader cache is old") == LogLevel::Warning);
    CHECK(launcher::ClassifyLogLine("[debug] map 0x1000") == LogLevel::Debug);
}

TEST(ReadsALogInLines) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "run.log";
    Append(file, "one\r\ntwo warning\nthree error\n");
    const auto log = launcher::ReadLog(file);
    CHECK(log.error.empty());
    CHECK_EQ(log.Lines(), std::size_t{3});
    CHECK_EQ(std::string(log.Line(0)), std::string("one"));
    CHECK(log.levels[1] == LogLevel::Warning);
    CHECK(log.levels[2] == LogLevel::Error);
    CHECK(!launcher::ReadLog(temp.Path() / "none.log").error.empty());
}

TEST(AGrowingLogIsFollowed) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "run.log";
    Append(file, "first\nsecond, still being wri");
    auto log = launcher::ReadLog(file);
    CHECK_EQ(log.Lines(), std::size_t{2});
    CHECK(!launcher::RefreshLog(log));
    Append(file, "tten\nthird error\n");
    CHECK(launcher::RefreshLog(log));
    CHECK_EQ(log.Lines(), std::size_t{3});
    CHECK_EQ(std::string(log.Line(1)), std::string("second, still being written"));
    CHECK(log.levels[2] == LogLevel::Error);
    // A new, shorter log in its place is read from the start.
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "new\n";
    CHECK(launcher::RefreshLog(log));
    CHECK_EQ(log.Lines(), std::size_t{1});
}

TEST(ALongLogKeepsItsEnd) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "run.log";
    std::string text;
    for (int i = 0; i < 100; ++i) text += "line " + std::to_string(i) + "\n";
    Append(file, text);
    const auto log = launcher::ReadLog(file, 50);
    CHECK(log.skipped > 0);
    CHECK(log.text.size() <= 50);
    CHECK_EQ(std::string(log.Line(log.Lines() - 1)), std::string("line 99"));
    CHECK_EQ(std::string(log.Line(0)).substr(0, 5), std::string("line "));  // starts at a whole line
}

TEST(ALogThatGrowsPastTheLimitLetsItsOldestLinesGo) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "run.log";
    launcher::LogText log;
    log.file = file;
    CHECK(!launcher::RefreshLog(log, 200));  // the game hasn't made it yet
    CHECK(log.error.empty());
    std::uint64_t written = 0;
    for (int round = 0; round < 20; ++round) {
        for (int i = 0; i < 3; ++i) Append(file, "line " + std::to_string(written++) + "\n");
        CHECK(launcher::RefreshLog(log, 200));
        CHECK(log.text.size() <= 200);
        // Every line keeps its number, whatever was let go before it.
        CHECK_EQ(log.dropped + log.Lines(), written);
        CHECK_EQ(log.starts.size(), log.levels.size());
        CHECK_EQ(std::string(log.Line(0)), "line " + std::to_string(log.dropped));
        CHECK_EQ(std::string(log.Line(log.Lines() - 1)), "line " + std::to_string(written - 1));
    }
    CHECK(log.dropped > 0);
    CHECK_EQ(log.skipped + log.text.size(), log.fileSize);
    CHECK_EQ(log.restarts, 0u);
    // One line longer than the limit.
    Append(file, std::string(150, 'x'));
    CHECK(launcher::RefreshLog(log, 200));
    Append(file, std::string(150, 'x'));
    CHECK(launcher::RefreshLog(log, 200));
    CHECK(log.text.size() <= 200);
    // A new log in its place counts as another one.
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "new\n";
    CHECK(launcher::RefreshLog(log, 200));
    CHECK_EQ(log.restarts, 1u);
    CHECK_EQ(log.dropped, std::uint64_t{0});
}

TEST(AnUnfinishedLastLineKeepsItsNumber) {
    fixture::TempDir temp;
    const auto file = temp.Path() / "run.log";
    launcher::LogText log;
    log.file = file;
    Append(file, std::string(99, 'a') + "\n");
    CHECK(launcher::RefreshLog(log, 200));
    // Most of the limit, but it fits: all of it stays.
    Append(file, std::string(160, 'b'));
    CHECK(launcher::RefreshLog(log, 200));
    CHECK_EQ(log.dropped, std::uint64_t{1});
    CHECK_EQ(std::string(log.Line(0)), std::string(160, 'b'));
    Append(file, "tail\nnext\n");
    CHECK(launcher::RefreshLog(log, 200));
    CHECK_EQ(log.dropped + log.Lines(), std::uint64_t{3});
    CHECK_EQ(std::string(log.Line(0)), std::string(160, 'b') + "tail");
    // Longer than the limit: its end stays, still as one line.
    for (int i = 0; i < 5; ++i) {
        Append(file, std::string(150, 'c'));
        CHECK(launcher::RefreshLog(log, 200));
        CHECK(log.text.size() <= 200);
        CHECK_EQ(log.dropped + log.Lines(), std::uint64_t{4});
    }
    Append(file, "end\nlast\n");
    CHECK(launcher::RefreshLog(log, 200));
    CHECK_EQ(log.dropped + log.Lines(), std::uint64_t{5});
    CHECK(log.Line(log.Lines() - 2).ends_with("cend"));
    CHECK_EQ(std::string(log.Line(log.Lines() - 1)), std::string("last"));
    CHECK_EQ(log.skipped + log.text.size(), log.fileSize);
    CHECK_EQ(log.restarts, 0u);
}

TEST(GameLogsNewestFirst) {
    fixture::TempDir temp;
    launcher::Layout layout;
    layout.library = temp.Path();
    const auto folder = layout.Logs("PPSA00001");
    std::filesystem::create_directories(folder);
    for (const char* name : {"2026-12-01_10-00-00.log", "install.log", "2026-12-11_09-30-00.log", "2026-12-11_09-30-00.report.json", "notes.txt"}) Append(folder / name, "x\n");
    const auto logs = launcher::ListGameLogs(layout, "PPSA00001");
    CHECK_EQ(logs.size(), std::size_t{3});
    CHECK_EQ(logs[0].filename().string(), std::string("2026-12-11_09-30-00.log"));
    CHECK_EQ(logs[1].filename().string(), std::string("2026-12-01_10-00-00.log"));
    CHECK_EQ(logs[2].filename().string(), std::string("install.log"));
}
