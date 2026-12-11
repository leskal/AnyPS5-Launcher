#include <algorithm>
#include <chrono>
#include <thread>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/FolderWatch.hpp"

namespace {

// Notes can arrive a moment after the change.
launcher::FolderWatch::Changes Wait(launcher::FolderWatch& watch) {
    launcher::FolderWatch::Changes all;
    for (int attempt = 0; attempt < 40 && !all.Any(); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        auto changes = watch.Take();
        all.overflowed |= changes.overflowed;
        all.paths.insert(all.paths.end(), changes.paths.begin(), changes.paths.end());
    }
    return all;
}

bool Holds(const launcher::FolderWatch::Changes& changes, const std::filesystem::path& path) {
    return std::find(changes.paths.begin(), changes.paths.end(), path) != changes.paths.end();
}

}

TEST(FolderWatchNotesNewFiles) {
    fixture::TempDir temp;
    const auto root = temp.Path();
    std::filesystem::create_directories(root / "sub");
    launcher::FolderWatch watch;
    watch.Watch({root}, {root, root / "sub"});
    CHECK(watch.Active());
    CHECK(!watch.Take().Any());
    fixture::WriteFolder(root, {{"sub/new.zar", fixture::Bytes("x")}});
    const auto changes = Wait(watch);
    CHECK(changes.overflowed || Holds(changes, root / "sub" / "new.zar"));
    watch.Stop();
    CHECK(!watch.Active());
}
