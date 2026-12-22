#include "core/Http.hpp"

#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <cerrno>
#include <csignal>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "core/FileOps.hpp"
#include "core/Utf8.hpp"

namespace launcher {

namespace {

constexpr const char* UserAgent = "AnyPS5-Launcher";
constexpr std::size_t MaxText = 8u << 20;

bool IsGitHubApi(const std::string& url) {
    return url.rfind("https://api.github.com/", 0) == 0;
}

#ifdef _WIN32

std::wstring Wide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

[[noreturn]] void Fail(const std::string& what) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), what);
}

struct Handle {
    HINTERNET value = nullptr;
    ~Handle() {
        if (value != nullptr) WinHttpCloseHandle(value);
    }
};

// Sends a GET, or a POST when there is a content type. Calls sink with each block of the
// body; returns the HTTP status.
template <typename Sink>
unsigned long Send(const std::string& url, const std::string& body, const std::string& contentType, JobControl* control, Sink sink) {
    const auto wideUrl = Wide(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256]{};
    wchar_t path[4096]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    wchar_t extra[4096]{};
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
    if (!WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &parts)) Fail("bad URL " + url);
    if (parts.nScheme != INTERNET_SCHEME_HTTPS) throw std::runtime_error("only https downloads are allowed: " + url);

    Handle session{WinHttpOpen(Wide(UserAgent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (session.value == nullptr) {
        session.value = WinHttpOpen(Wide(UserAgent).c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session.value == nullptr) Fail("cannot start WinHTTP");
    }
    // A server that stops answering must not hold the launcher (or its exit) for long.
    WinHttpSetTimeouts(session.value, 15000, 15000, 30000, 60000);
    Handle connection{WinHttpConnect(session.value, host, parts.nPort, 0)};
    if (connection.value == nullptr) Fail("cannot connect to " + url);
    const std::wstring target = std::wstring(path) + extra;
    Handle request{WinHttpOpenRequest(connection.value, contentType.empty() ? L"GET" : L"POST", target.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    if (request.value == nullptr) Fail("cannot request " + url);
    std::wstring headers = IsGitHubApi(url) ? L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n" : L"";
    if (!contentType.empty()) headers += L"Content-Type: " + Wide(contentType) + L"\r\nAccept: application/json\r\n";
    void* data = body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data());
    const auto bodySize = static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(request.value, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), headers.empty() ? 0 : static_cast<DWORD>(-1L),
                            data, bodySize, bodySize, 0)) {
        Fail("cannot reach " + url);
    }
    if (!WinHttpReceiveResponse(request.value, nullptr)) Fail("no answer from " + url);
    DWORD status = 0;
    DWORD size = sizeof(status);
    WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) return status;
    if (control != nullptr) {
        wchar_t length[32]{};
        DWORD bytes = sizeof(length);
        if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, length, &bytes, WINHTTP_NO_HEADER_INDEX)) {
            if (control->Total() == 0) control->SetTotal(std::wcstoull(length, nullptr, 10));
        }
    }
    std::vector<char> buffer(1u << 16);
    for (;;) {
        if (control != nullptr) ThrowIfCancelled(*control);
        DWORD read = 0;
        if (!WinHttpReadData(request.value, buffer.data(), static_cast<DWORD>(buffer.size()), &read)) Fail("download of " + url + " broke off");
        if (read == 0) break;
        sink(buffer.data(), static_cast<std::size_t>(read));
        if (control != nullptr) control->Advance(read);
    }
    return status;
}

#else

// Linux: curl does the transfer. The body arrives on its standard output, its error
// message on standard error and the headers on descriptor 3.
struct Pipe {
    int read = -1;
    int write = -1;
    Pipe() {
        int ends[2];
        if (::pipe2(ends, O_CLOEXEC) != 0) throw std::system_error(errno, std::generic_category(), "cannot start curl");
        read = ends[0];
        write = ends[1];
    }
    ~Pipe() {
        Close(read);
        Close(write);
    }
    Pipe(const Pipe&) = delete;
    Pipe& operator=(const Pipe&) = delete;

    static void Close(int& end) {
        if (end >= 0) ::close(end);
        end = -1;
    }
};

// Stopped, if it still runs, when this goes: on Cancel, or when the disk is full.
struct Child {
    pid_t pid = -1;
    ~Child() {
        if (pid <= 0) return;
        ::kill(pid, SIGKILL);
        Wait();
    }
    int Wait() {
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        pid = -1;
        return status;
    }
};

// What the headers say so far. Each answer on the way to the last (a redirect) starts anew.
struct Headers {
    unsigned long status = 0;
    std::uint64_t length = 0;
    std::string rest;  // of a line that isn't complete yet

    void Add(const char* data, std::size_t size, JobControl* control) {
        rest.append(data, size);
        for (std::size_t end; (end = rest.find('\n')) != std::string::npos; rest.erase(0, end + 1)) {
            auto line = rest.substr(0, end);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            for (char& c : line) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            constexpr std::string_view Length = "content-length:";
            if (line.starts_with("http/")) {
                const auto space = line.find(' ');
                status = space == std::string::npos ? 0 : std::strtoul(line.c_str() + space, nullptr, 10);
                length = 0;
            } else if (line.starts_with(Length)) {
                length = std::strtoull(line.c_str() + Length.size(), nullptr, 10);
            } else if (line.empty() && status >= 200 && status < 300 && length > 0 && control != nullptr && control->Total() == 0) {
                control->SetTotal(length);
            }
        }
    }
};

// Sends a GET, or a POST when there is a content type. Calls sink with each block of the
// body; returns the HTTP status.
template <typename Sink>
unsigned long Send(const std::string& url, const std::string& body, const std::string& contentType, JobControl* control, Sink sink) {
    if (url.rfind("https://", 0) != 0) throw std::runtime_error("only https downloads are allowed: " + url);
    // As on Windows, a server that stops answering must not hold the launcher (or its exit) for long.
    std::vector<std::string> arguments{"curl", "-fsSL", "--proto", "=https", "--connect-timeout", "15", "--speed-limit", "1", "--speed-time", "60",
                                       "-A", UserAgent, "--suppress-connect-headers", "-D", "/dev/fd/3"};
    const auto header = [&](const std::string& text) { arguments.insert(arguments.end(), {"-H", text}); };
    if (IsGitHubApi(url)) {
        header("Accept: application/vnd.github+json");
        header("X-GitHub-Api-Version: 2022-11-28");
    }
    if (!contentType.empty()) {
        header("Content-Type: " + contentType);
        header("Accept: application/json");
        arguments.insert(arguments.end(), {"--data-raw", body});
    }
    arguments.insert(arguments.end(), {"--", url});
    std::vector<char*> argv;
    for (auto& argument : arguments) argv.push_back(argument.data());
    argv.push_back(nullptr);

    Pipe output, errors, headers;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, output.write, 1);
    posix_spawn_file_actions_adddup2(&actions, errors.write, 2);
    posix_spawn_file_actions_adddup2(&actions, headers.write, 3);
    Child child;
    const int failure = ::posix_spawnp(&child.pid, "curl", &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (failure != 0) {
        child.pid = -1;
        if (failure == ENOENT) throw std::runtime_error("downloads need curl, which isn't installed; install it with your distribution's package manager");
        throw std::system_error(failure, std::generic_category(), "cannot start curl");
    }
    Pipe::Close(output.write);
    Pipe::Close(errors.write);
    Pipe::Close(headers.write);

    Headers answer;
    std::string message;
    std::vector<char> buffer(1u << 16);
    // One block from a pipe; closes it at its end.
    const auto take = [&](int& end) -> std::size_t {
        const auto got = ::read(end, buffer.data(), buffer.size());
        if (got > 0) return static_cast<std::size_t>(got);
        if (got == 0 || errno != EINTR) Pipe::Close(end);
        return 0;
    };
    while (output.read >= 0 || errors.read >= 0 || headers.read >= 0) {
        if (control != nullptr) ThrowIfCancelled(*control);
        pollfd ends[] = {{headers.read, POLLIN, 0}, {errors.read, POLLIN, 0}, {output.read, POLLIN, 0}};  // closed ones are -1, which poll skips
        if (::poll(ends, std::size(ends), 100) <= 0) continue;
        // The headers first: they say how much is coming.
        if (ends[0].revents != 0) {
            const auto size = take(headers.read);
            answer.Add(buffer.data(), size, control);
        }
        if (ends[1].revents != 0) {
            const auto size = take(errors.read);
            if (message.size() < 4096) message.append(buffer.data(), size);
        }
        if (ends[2].revents != 0) {
            if (const auto size = take(output.read); size > 0) {
                sink(buffer.data(), size);
                if (control != nullptr) control->Advance(size);
            }
        }
    }
    const int code = child.Wait();
    if (code == 0) return answer.status == 0 ? 200 : answer.status;
    if (answer.status >= 400) return answer.status;
    // "curl: (6) Could not resolve host: github.com"
    message = message.substr(0, message.find('\n'));
    if (const auto end = message.find(") "); message.starts_with("curl: (") && end != std::string::npos) message.erase(0, end + 2);
    if (message.empty()) message = WIFEXITED(code) ? "curl exit code " + std::to_string(WEXITSTATUS(code)) : "curl was stopped by signal " + std::to_string(WTERMSIG(code));
    throw std::runtime_error("download of " + url + " failed: " + message);
}

#endif

std::string StatusMessage(unsigned long status, const std::string& url) {
    std::string text = "HTTP " + std::to_string(status) + " for " + url;
    if (status == 404) text += " (not found)";
    if (status == 403 && IsGitHubApi(url)) text += " (GitHub's limit for anonymous requests may be used up; try again in an hour)";
    return text;
}

}

void HttpDownload(const std::string& url, const std::filesystem::path& file, JobControl& control) {
    auto partial = file;
    partial += ".partial";
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    std::filesystem::remove(partial, error);
    try {
        std::ofstream stream(partial, std::ios::binary | std::ios::trunc);
        if (!stream) throw std::runtime_error("cannot write " + ToUtf8(partial));
        const auto status = Send(url, {}, {}, &control, [&](const char* data, std::size_t size) {
            stream.write(data, static_cast<std::streamsize>(size));
            if (!stream) throw std::runtime_error("cannot write " + ToUtf8(partial));
        });
        stream.close();
        if (status < 200 || status >= 300) throw std::runtime_error(StatusMessage(status, url));
        if (!stream) throw std::runtime_error("cannot write " + ToUtf8(partial));
        std::filesystem::remove(file, error);
        RenameNew(partial, file);
    } catch (...) {
        std::filesystem::remove(partial, error);
        throw;
    }
}

namespace {

std::string FetchText(const std::string& url, const std::string& body, const std::string& contentType) {
    std::string text;
    const auto status = Send(url, body, contentType, nullptr, [&](const char* data, std::size_t size) {
        if (text.size() + size > MaxText) throw std::runtime_error("answer from " + url + " is too large");
        text.append(data, size);
    });
    if (status < 200 || status >= 300) throw std::runtime_error(StatusMessage(status, url));
    return text;
}

}

std::string HttpGetText(const std::string& url) {
    return FetchText(url, {}, {});
}

std::string HttpPostText(const std::string& url, const std::string& body, const std::string& contentType) {
    return FetchText(url, body, contentType.empty() ? std::string("application/octet-stream") : contentType);
}

}
