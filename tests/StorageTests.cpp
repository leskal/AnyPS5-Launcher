#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Storage.hpp"

namespace {

void WriteBytes(const std::filesystem::path& file, std::size_t size) {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << std::string(size, 'x');
}

const launcher::GameStorage* Find(const std::vector<launcher::GameStorage>& games, const std::string& serial) {
    for (const auto& game : games) {
        if (game.serial == serial) return &game;
    }
    return nullptr;
}

}

TEST(StorageIsCountedPerGame) {
    fixture::TempDir temp;
    const auto root = temp.Path();
    const launcher::Layout layout{root / "userdata", root / "library", "Player"};
    WriteBytes(root / "games/A/app0/eboot.bin", 1000);
    WriteBytes(root / "games/A/app0/Media/data.bin", 500);
    WriteBytes(root / "games/B.zar", 700);
    WriteBytes(root / "games/B2.zar", 30);
    WriteBytes(layout.library / "originals/PPSA00001-01.000.000.originals.zip", 40);
    WriteBytes(layout.library / "originals/PPSA00001-01.002.000.originals.zip", 2);
    WriteBytes(layout.library / "originals/notes.zip", 9999);
    WriteBytes(layout.userdata / "dlc-packages/PPSA00001/EP0001-PPSA00001_00-LEVELS0000000000.pkg", 60);
    WriteBytes(layout.ShaderCache("PPSA00001") / "x/pipelines.journal", 300);
    WriteBytes(layout.Logs("CUSA00002") / "run.log", 20);
    WriteBytes(layout.library / "logs/relinker-version.txt", 9999);
    WriteBytes(layout.Saves("PPSA00001") / "_sd/save/data", 5);
    WriteBytes(layout.userdata / "profiles/Other/saves/PPSA00001/_sd/save/data", 6);
    WriteBytes(layout.userdata / "backups/Player/PPSA00001/a.zip", 7);
    WriteBytes(layout.GameData("PPSA00001") / "data/x", 8);
    WriteBytes(layout.ShaderCache("PPSA00009") / "left", 11);  // no longer in the library
    const std::atomic<bool> stop = false;
    const auto games = launcher::MeasureStorage(layout,
                                                {{"PPSA00001", "A", root / "games/A/app0"}, {"CUSA00002", "B", root / "games/B.zar"}, {"CUSA00002", "B again", root / "games/B2.zar"}}, stop);
    CHECK_EQ(games.size(), std::size_t(3));
    const auto* a = Find(games, "PPSA00001");
    const auto* b = Find(games, "CUSA00002");
    const auto* gone = Find(games, "PPSA00009");
    CHECK(a != nullptr && b != nullptr && gone != nullptr);
    CHECK_EQ(a->files, std::uint64_t(1500));
    CHECK_EQ(a->originals, std::uint64_t(42));
    CHECK_EQ(a->dlcPackages, std::uint64_t(60));
    CHECK_EQ(a->shaderCache, std::uint64_t(300));
    CHECK_EQ(a->logs, std::uint64_t(0));
    CHECK_EQ(a->saves, std::uint64_t(26));
    CHECK_EQ(b->files, std::uint64_t(730));
    CHECK_EQ(b->name, std::string("B"));
    CHECK_EQ(b->logs, std::uint64_t(20));
    CHECK(!gone->inLibrary);
    CHECK_EQ(gone->Total(), std::uint64_t(11));
    CHECK_EQ(games.front().serial, std::string("PPSA00001"));  // the biggest first
    const std::atomic<bool> stopped = true;
    CHECK(launcher::MeasureStorage(layout, {{"PPSA00001", "A", root / "games/A/app0"}}, stopped).empty());
}

TEST(ASetUpGameCountsWithItsConvertedFiles) {
    fixture::TempDir temp;
    const auto home = temp.Path() / "games/A";
    const launcher::Layout layout{temp.Path() / "userdata", temp.Path() / "library", "Player"};
    WriteBytes(home / "app0.zar", 1000);
    WriteBytes(home / "app0/eboot.elf", 200);
    WriteBytes(home / "PPSA00001.exe", 30);
    // Moved in while the game runs.
    WriteBytes(home / "_sd/save/data", 4);
    WriteBytes(home / "devlog/app/debug.log", 5);
    const std::atomic<bool> stop = false;
    const auto games = launcher::MeasureStorage(layout, {{"PPSA00001", "A", home / "app0.zar", home}}, stop);
    CHECK_EQ(games.size(), std::size_t(1));
    CHECK_EQ(games.front().files, std::uint64_t(1230));
    CHECK_EQ(games.front().saves, std::uint64_t(4));
    CHECK_EQ(games.front().logs, std::uint64_t(5));
}

TEST(FreeingStorageDeletesOnlyWhatWasChosen) {
    fixture::TempDir temp;
    const launcher::Layout layout{temp.Path() / "userdata", temp.Path() / "library", "Player"};
    const auto zip = layout.library / "originals/PPSA00001-01.000.000.originals.zip";
    const auto otherZip = layout.library / "originals/PPSA00002-01.000.000.originals.zip";
    const auto fingerprint = layout.library / "originals/PPSA00001/PPSA00001_01_elf.json";
    const auto cache = layout.ShaderCache("PPSA00001") / "a";
    const auto log = layout.Logs("PPSA00001") / "run.log";
    const auto save = layout.Saves("PPSA00001") / "_sd/save";
    const auto package = layout.userdata / "dlc-packages/PPSA00001/a.pkg", otherPackage = layout.userdata / "dlc-packages/PPSA00002/a.pkg";
    for (const auto& file : {package, otherPackage, zip, otherZip, fingerprint, cache, log, save}) WriteBytes(file, 10);
    launcher::FreeStorage(layout, "PPSA00001", {true, false, false});
    CHECK(!std::filesystem::exists(cache));
    CHECK(std::filesystem::exists(log));
    CHECK(std::filesystem::exists(zip));
    launcher::FreeStorage(layout, "PPSA00001", {true, true, true});  // the cache is gone already
    CHECK(std::filesystem::exists(package));
    launcher::FreeStorage(layout, "PPSA00001", {.dlcPackages = true});
    CHECK(!std::filesystem::exists(package));
    CHECK(std::filesystem::exists(otherPackage));
    CHECK(!std::filesystem::exists(log));
    CHECK(!std::filesystem::exists(zip));
    CHECK(std::filesystem::exists(otherZip));
    CHECK(std::filesystem::exists(fingerprint));
    CHECK(std::filesystem::exists(save));
    CHECK_THROWS(launcher::FreeStorage(layout, "..", {true, true, true}));
    CHECK_THROWS(launcher::FreeStorage(layout, "", {true, true, true}));
    CHECK(std::filesystem::exists(otherZip));
}
