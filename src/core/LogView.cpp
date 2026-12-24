#include "core/LogView.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <system_error>

#include "core/Utf8.hpp"

namespace launcher {

namespace {

bool Contains(std::string_view lower, std::string_view word) {
    return lower.find(word) != std::string_view::npos;
}

void SplitFrom(LogText& log, std::size_t from) {
    while (from < log.text.size()) {
        const auto end = log.text.find('\n', from);
        const auto stop = end == std::string::npos ? log.text.size() : end;
        log.starts.push_back(static_cast<std::uint32_t>(from));
        log.levels.push_back(ClassifyLogLine(std::string_view(log.text).substr(from, stop - from)));
        if (end == std::string::npos) break;
        from = end + 1;
    }
}

}

LogLevel ClassifyLogLine(std::string_view line) {
    std::string lower(line.substr(0, 512));
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const char* word : {"error", "fatal", "fail", "unhandled exception", "terminate called", "missing", "not found", "crash"}) {
        if (Contains(lower, word)) return LogLevel::Error;
    }
    if (Contains(lower, "warn")) return LogLevel::Warning;
    for (const char* word : {"debug", "trace", "verbose"}) {
        if (Contains(lower, word)) return LogLevel::Debug;
    }
    return LogLevel::Normal;
}

std::string_view LogText::Line(std::size_t index) const {
    const std::size_t start = starts[index];
    std::size_t end = index + 1 < starts.size() ? starts[index + 1] : text.size();
    while (end > start && (text[end - 1] == '\n' || text[end - 1] == '\r')) --end;
    return std::string_view(text).substr(start, end - start);
}

LogText ReadLog(const std::filesystem::path& file, std::uint64_t maxBytes) {
    LogText log;
    log.file = file;
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    if (!stream) {
        log.error = "can't open " + ToUtf8(file);
        return log;
    }
    const auto size = static_cast<std::uint64_t>(stream.tellg());
    std::uint64_t from = size > maxBytes ? size - maxBytes : 0;
    stream.seekg(static_cast<std::streamoff>(from));
    log.text.resize(static_cast<std::size_t>(size - from));
    stream.read(log.text.data(), static_cast<std::streamsize>(log.text.size()));
    log.text.resize(static_cast<std::size_t>(stream.gcount()));
    if (from > 0) {
        // Start at a whole line.
        const auto newline = log.text.find('\n');
        const auto cut = newline == std::string::npos ? log.text.size() : newline + 1;
        log.text.erase(0, cut);
        from += cut;
    }
    log.skipped = from;
    log.fileSize = from + log.text.size();
    SplitFrom(log, 0);
    return log;
}

namespace {

// Lets go of the oldest lines: to three quarters of the limit, so it isn't done for every new line.
// The last line stays, as it may still be being written; one longer than the limit keeps its end.
void DropOldest(LogText& log, std::uint64_t maxBytes) {
    const auto wanted = log.text.size() - static_cast<std::size_t>(maxBytes - maxBytes / 4);
    auto first = std::lower_bound(log.starts.begin(), log.starts.end(), wanted);
    const bool lastOnly = first == log.starts.end();
    if (lastOnly) --first;
    const auto lines = first - log.starts.begin();
    const bool cut = lastOnly && log.text.size() - *first > maxBytes;
    const std::size_t bytes = cut ? wanted : *first;
    log.text.erase(0, bytes);
    log.starts.erase(log.starts.begin(), first);
    log.levels.erase(log.levels.begin(), log.levels.begin() + lines);
    for (auto& start : log.starts) start = cut ? 0 : start - static_cast<std::uint32_t>(bytes);
    log.skipped += bytes;
    log.dropped += static_cast<std::uint64_t>(lines);
}

}

bool RefreshLog(LogText& log, std::uint64_t maxBytes) {
    // The size of the opened file: what the folder says lags behind on Windows while the game
    // still has the file open.
    std::ifstream stream(log.file, std::ios::binary | std::ios::ate);
    if (!stream) return false;
    const auto end = stream.tellg();
    if (end < 0) return false;
    const auto size = static_cast<std::uint64_t>(end);
    if (size == log.fileSize) return false;
    if (size < log.fileSize || size - log.fileSize > maxBytes) {
        const auto restarts = log.restarts + 1;
        log = ReadLog(log.file, maxBytes);
        log.restarts = restarts;
        return true;
    }
    stream.seekg(static_cast<std::streamoff>(log.fileSize));
    std::string added(static_cast<std::size_t>(size - log.fileSize), '\0');
    stream.read(added.data(), static_cast<std::streamsize>(added.size()));
    added.resize(static_cast<std::size_t>(stream.gcount()));
    if (added.empty()) return false;
    std::size_t from = log.text.size();
    if (!log.text.empty() && log.text.back() != '\n' && !log.starts.empty()) {
        // The last line was still being written: split it again with what follows.
        from = log.starts.back();
        log.starts.pop_back();
        log.levels.pop_back();
    }
    log.text += added;
    log.fileSize += added.size();
    log.error.clear();
    SplitFrom(log, from);
    if (log.text.size() > maxBytes) DropOldest(log, maxBytes);
    return true;
}

std::vector<std::filesystem::path> ListGameLogs(const Layout& layout, std::string_view serial) {
    std::vector<std::filesystem::path> runs;
    std::filesystem::path install;
    std::error_code error;
    for (std::filesystem::directory_iterator it(layout.Logs(serial), error), end; !error && it != end; it.increment(error)) {
        const auto name = ToUtf8(it->path().filename());
        if (name == "install.log") install = it->path();
        else if (name.size() > 4 && name.ends_with(".log") && std::isdigit(static_cast<unsigned char>(name[0]))) runs.push_back(it->path());
    }
    std::sort(runs.begin(), runs.end(), [](const auto& a, const auto& b) { return a.filename() > b.filename(); });
    if (!install.empty()) runs.push_back(install);
    return runs;
}

}
