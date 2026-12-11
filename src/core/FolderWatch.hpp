#pragma once

#include <filesystem>
#include <memory>
#include <vector>

namespace launcher {

// Tells which files and folders changed in the games folders, so the launcher can scan
// again on its own. Nothing runs in the background: Take() collects what the system
// noted since the last call.
//
// On Windows each root is watched with everything under it (ReadDirectoryChangesW).
// Elsewhere (inotify, which watches one folder at a time) each of folders is watched,
// without what is under it: pass ScanResult::folders.
class FolderWatch {
public:
    FolderWatch();
    ~FolderWatch();

    FolderWatch(const FolderWatch&) = delete;
    FolderWatch& operator=(const FolderWatch&) = delete;

    // Stops watching what was watched and starts on these. Folders that can't be watched
    // are left out.
    void Watch(const std::vector<std::filesystem::path>& roots, const std::vector<std::filesystem::path>& folders);
    void Stop();
    bool Active() const;

    struct Changes {
        std::vector<std::filesystem::path> paths;
        bool overflowed = false;  // too many to list, or a watch broke: assume anything changed

        bool Any() const { return overflowed || !paths.empty(); }
    };

    // What changed since the last call (or since Watch).
    Changes Take();

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
