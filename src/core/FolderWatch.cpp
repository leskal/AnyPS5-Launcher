#include "core/FolderWatch.hpp"

#include <algorithm>
#include <cstdint>
#include <set>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <map>
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace launcher {

namespace {

// More than this many changed paths between two calls count as "anything changed".
constexpr std::size_t MaxPaths = 4096;

void Note(FolderWatch::Changes& changes, std::set<std::filesystem::path>& seen, std::filesystem::path path) {
    if (changes.overflowed) return;
    if (seen.size() >= MaxPaths) {
        changes.overflowed = true;
        changes.paths.clear();
        return;
    }
    if (seen.insert(path).second) changes.paths.push_back(std::move(path));
}

}

#ifdef _WIN32

namespace {

constexpr DWORD NotifyFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;

struct RootWatch {
    std::filesystem::path root;
    HANDLE folder = INVALID_HANDLE_VALUE;
    OVERLAPPED overlapped{};
    std::vector<DWORD> buffer = std::vector<DWORD>(16 * 1024);  // 64 KiB, DWORD-aligned as the call needs
    bool pending = false;

    bool Arm() {
        ResetEvent(overlapped.hEvent);
        pending = ReadDirectoryChangesW(folder, buffer.data(), static_cast<DWORD>(buffer.size() * sizeof(DWORD)), TRUE, NotifyFilter, nullptr, &overlapped, nullptr) != 0;
        return pending;
    }

    ~RootWatch() {
        if (pending) {
            CancelIoEx(folder, &overlapped);
            DWORD bytes = 0;
            GetOverlappedResult(folder, &overlapped, &bytes, TRUE);
        }
        if (folder != INVALID_HANDLE_VALUE) CloseHandle(folder);
        if (overlapped.hEvent != nullptr) CloseHandle(overlapped.hEvent);
    }
};

}

struct FolderWatch::State {
    std::vector<std::unique_ptr<RootWatch>> roots;
};

FolderWatch::FolderWatch() : state_(std::make_unique<State>()) {}
FolderWatch::~FolderWatch() = default;

void FolderWatch::Watch(const std::vector<std::filesystem::path>& roots, const std::vector<std::filesystem::path>&) {
    // The same roots: keep watching, so nothing that changes meanwhile is missed.
    if (state_->roots.size() == roots.size() &&
        std::equal(roots.begin(), roots.end(), state_->roots.begin(), [](const auto& root, const auto& watch) { return watch->root == root; })) {
        return;
    }
    Stop();
    for (const auto& root : roots) {
        auto watch = std::make_unique<RootWatch>();
        watch->root = root;
        watch->folder = CreateFileW(root.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (watch->folder == INVALID_HANDLE_VALUE) continue;
        watch->overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (watch->overlapped.hEvent == nullptr || !watch->Arm()) continue;
        state_->roots.push_back(std::move(watch));
    }
}

void FolderWatch::Stop() {
    state_->roots.clear();
}

bool FolderWatch::Active() const {
    return !state_->roots.empty();
}

FolderWatch::Changes FolderWatch::Take() {
    Changes changes;
    std::set<std::filesystem::path> seen;
    for (auto it = state_->roots.begin(); it != state_->roots.end();) {
        auto& watch = **it;
        DWORD bytes = 0;
        if (!GetOverlappedResult(watch.folder, &watch.overlapped, &bytes, FALSE)) {
            const DWORD error = GetLastError();
            if (error == ERROR_IO_INCOMPLETE) {
                ++it;
                continue;
            }
            watch.pending = false;
            changes.overflowed = true;
            if (error == ERROR_NOTIFY_ENUM_DIR && watch.Arm()) {
                ++it;
                continue;
            }
            it = state_->roots.erase(it);  // the folder went away, or can't be watched any more
            continue;
        }
        watch.pending = false;
        if (bytes == 0) {
            changes.overflowed = true;  // the system's buffer ran over
        } else {
            const auto* at = reinterpret_cast<const std::byte*>(watch.buffer.data());
            for (;;) {
                const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(at);
                Note(changes, seen, watch.root / std::wstring(info->FileName, info->FileNameLength / sizeof(WCHAR)));
                if (info->NextEntryOffset == 0) break;
                at += info->NextEntryOffset;
            }
        }
        if (!watch.Arm()) {
            changes.overflowed = true;
            it = state_->roots.erase(it);
            continue;
        }
        ++it;
    }
    if (changes.overflowed) changes.paths.clear();
    return changes;
}

#else

struct FolderWatch::State {
    int fd = -1;
    std::map<int, std::filesystem::path> folders;  // by watch descriptor
};

FolderWatch::FolderWatch() : state_(std::make_unique<State>()) {}

FolderWatch::~FolderWatch() {
    Stop();
}

void FolderWatch::Watch(const std::vector<std::filesystem::path>&, const std::vector<std::filesystem::path>& folders) {
    Stop();
    state_->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (state_->fd < 0) return;
    constexpr std::uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_DELETE_SELF | IN_MOVE_SELF;
    for (const auto& folder : folders) {
        const int descriptor = inotify_add_watch(state_->fd, folder.c_str(), mask);
        if (descriptor >= 0) state_->folders[descriptor] = folder;
    }
    if (state_->folders.empty()) Stop();
}

void FolderWatch::Stop() {
    if (state_->fd >= 0) close(state_->fd);
    state_->fd = -1;
    state_->folders.clear();
}

bool FolderWatch::Active() const {
    return state_->fd >= 0;
}

FolderWatch::Changes FolderWatch::Take() {
    Changes changes;
    if (state_->fd < 0) return changes;
    std::set<std::filesystem::path> seen;
    alignas(inotify_event) char buffer[64 * 1024];
    for (;;) {
        const auto length = read(state_->fd, buffer, sizeof buffer);
        if (length <= 0) {
            if (length < 0 && errno == EINTR) continue;
            break;  // EAGAIN: nothing more for now
        }
        for (ssize_t at = 0; at < length;) {
            const auto* event = reinterpret_cast<const inotify_event*>(buffer + at);
            at += static_cast<ssize_t>(sizeof(inotify_event) + event->len);
            if (event->mask & IN_Q_OVERFLOW) {
                changes.overflowed = true;
                continue;
            }
            const auto found = state_->folders.find(event->wd);
            if (found == state_->folders.end()) continue;
            if (event->mask & IN_IGNORED) {
                state_->folders.erase(found);  // its folder was deleted or moved
                continue;
            }
            Note(changes, seen, event->len > 0 ? found->second / event->name : found->second);
        }
    }
    if (changes.overflowed) changes.paths.clear();
    return changes;
}

#endif

}
