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
