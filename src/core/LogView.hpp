#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "core/Profiles.hpp"

namespace launcher {

// What the built-in log viewer reads: a game's logs, split in lines and sorted by how
// much each line matters.

enum class LogLevel { Normal, Debug, Warning, Error };

// By the words in the line, as AnyPS5 and the relinker write them: "error", "fatal",
// "fail", "unhandled exception", "VK_ERROR", "missing" are errors; "warn" is a warning;
// "debug" and "trace" are details. Anything else is Normal.
LogLevel ClassifyLogLine(std::string_view line);

struct LogText {
    std::filesystem::path file;
    std::string text;
    std::vector<std::uint32_t> starts;  // where each line begins in text
    std::vector<LogLevel> levels;       // one per line
    std::uint64_t fileSize = 0;         // how much of the file has been read
    std::uint64_t skipped = 0;          // bytes left out at its start (a long log keeps its end)
    std::uint64_t dropped = 0;          // lines let go from its start by RefreshLog, so a line keeps its number
    std::uint32_t restarts = 0;         // times RefreshLog read the file from scratch: its lines are other ones then
    std::string error;                  // why it couldn't be read; empty when it could

    std::size_t Lines() const { return starts.size(); }
    std::string_view Line(std::size_t index) const;
};

// Reads a log, at most maxBytes of its end (from a line start).
LogText ReadLog(const std::filesystem::path& file, std::uint64_t maxBytes = 16u << 20);

// Adds what was written to the log since it was read; past maxBytes the oldest lines go.
// A file that got shorter (a new log in its place) is read again. True when anything
// changed. A file that isn't there yet is no error: it is read once it is.
bool RefreshLog(LogText& log, std::uint64_t maxBytes = 16u << 20);

// A game's logs, newest run first (<yyyy-mm-dd_hh-mm-ss>.log), then install.log.
std::vector<std::filesystem::path> ListGameLogs(const Layout& layout, std::string_view serial);

}
