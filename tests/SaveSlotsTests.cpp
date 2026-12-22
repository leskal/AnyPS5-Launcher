#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Job.hpp"
#include "core/Profiles.hpp"
#include "core/SaveBackup.hpp"
#include "core/SaveSlots.hpp"
#include "core/ZipStore.hpp"

namespace {

void WriteText(const std::filesystem::path& file, const std::string& text) {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string ReadText(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

// A .param as AnyPS5 writes it: SaveDataParam (title[128], sub_title[128],
// detail[1024], user_param, pad, mtime, reserved[32]).
void WriteParam(const std::filesystem::path& file, const std::string& title, const std::string& subTitle, const std::string& detail, std::int64_t time) {
    std::string bytes(1328, '\0');
    std::memcpy(bytes.data(), title.data(), title.size());
    std::memcpy(bytes.data() + 128, subTitle.data(), subTitle.size());
    std::memcpy(bytes.data() + 256, detail.data(), detail.size());
    std::memcpy(bytes.data() + 1288, &time, sizeof(time));
    WriteText(file, bytes);
}

const launcher::SaveSlot* Find(const std::vector<launcher::SaveSlot>& slots, const std::string& name) {
    for (const auto& slot : slots) {
        if (slot.name == name) return &slot;
    }
    return nullptr;
}

struct SavesFixture {
    fixture::TempDir temp;
    launcher::Layout player{temp.Path() / "userdata", temp.Path() / "library", "Player"};
    launcher::Layout guest{temp.Path() / "userdata", temp.Path() / "library", "Guest"};
    std::filesystem::path sd = player.Saves("PPSA01001") / "_sd";

    SavesFixture() {
        launcher::CreateProfile(player);
        launcher::CreateProfile(guest);
        WriteText(sd / "SAVEDATA00" / "sdimg_SAVEDATA00", "chapter four");
        WriteText(sd / "SAVEDATA00" / "sce_sys" / "icon0.png", "icon");
        WriteParam(sd / "SAVEDATA00.param", "Autosave", "Chapter 4: The Shallows", "Two hours in", 1900000000);
        WriteText(sd / "SAVEDATA00.blocks", "32768");
        WriteText(player.Saves("PPSA01001") / "_sd_backup" / "SAVEDATA00" / "save" / "sdimg_SAVEDATA00", "chapter three");
        WriteText(sd / "SAVEDATA01" / "sdimg_SAVEDATA01", "chapter three");
        WriteParam(sd / "SAVEDATA01.param", "Slot 1", "Chapter 3: Glasswood", "", 1899900000);
        WriteText(player.Saves("PPSA01001") / "_sd_mem" / "u1" / "slot0.bin", "settings");
        WriteText(player.Trophies("PPSA01001") / "1_0.txt", "3 63000000000000000\n");
    }
};

}

TEST(SavesAreListedOneByOne) {
    SavesFixture f;
    const auto slots = launcher::ListSaveSlots(f.player, "PPSA01001");
    CHECK_EQ(slots.size(), std::size_t{3});
    // Newest first, by the time the game gave each (here, in 2030).
    CHECK_EQ(slots[0].name, std::string("SAVEDATA00"));
    CHECK_EQ(slots[1].name, std::string("SAVEDATA01"));
    const auto& autosave = slots[0];
    CHECK_EQ(autosave.title, std::string("Autosave"));
    CHECK_EQ(autosave.subTitle, std::string("Chapter 4: The Shallows"));
    CHECK_EQ(autosave.detail, std::string("Two hours in"));
    CHECK_EQ(autosave.savedAt, std::int64_t{1900000000});
    CHECK(autosave.gameBackup);
    CHECK(autosave.icon == f.sd / "SAVEDATA00" / "sce_sys" / "icon0.png");
    CHECK_EQ(autosave.files, std::uint64_t{5});  // two in the folder, .param, .blocks, the game's backup
    CHECK(!slots[1].gameBackup);
    CHECK(slots[1].icon.empty());

    // A memory save has no .param here: its file's time stands in.
    const auto* memory = Find(slots, "u1/slot0");
    CHECK(memory != nullptr);
    CHECK(memory->kind == launcher::SaveSlot::Kind::Memory);
    CHECK(memory->title.empty());
    CHECK(memory->savedAt > 0);
    CHECK_EQ(memory->size, std::uint64_t{8});

    // The files of one save, by their names in a zip.
    const auto files = launcher::SaveSlotFiles(f.player, "PPSA01001", autosave);
    std::vector<std::string> names;
    for (const auto& [name, file] : files) names.push_back(name);
    CHECK(names == (std::vector<std::string>{"_sd/SAVEDATA00.blocks", "_sd/SAVEDATA00.param", "_sd/SAVEDATA00/sce_sys/icon0.png", "_sd/SAVEDATA00/sdimg_SAVEDATA00",
                                             "_sd_backup/SAVEDATA00/save/sdimg_SAVEDATA00"}));

    // Every game with saves, trophies alone not counted.
    WriteText(f.player.Trophies("PPSA02002") / "1_0.txt", "x");
    WriteText(f.player.Saves("PPSA03003") / "_sd" / "A" / "a", "a");
    const auto games = launcher::ListSavedGames(f.player);
    CHECK_EQ(games.size(), std::size_t{2});
    CHECK_EQ(games[0].serial, std::string("PPSA01001"));  // newest save first
    CHECK_EQ(games[0].saves, 3);
    CHECK_EQ(games[0].savedAt, std::int64_t{1900000000});
    CHECK_EQ(games[0].backups, 0);
    CHECK_EQ(games[1].serial, std::string("PPSA03003"));
    CHECK_EQ(games[1].saves, 1);
    CHECK(launcher::ListSavedGames(f.guest).empty());
}

TEST(ADeletedSaveCanBePutBack) {
    SavesFixture f;
    launcher::JobControl control;
    const auto slots = launcher::ListSaveSlots(f.player, "PPSA01001");
    const auto kept = launcher::DeleteSaveSlot(f.player, "PPSA01001", *Find(slots, "SAVEDATA00"), control);
    CHECK(std::filesystem::is_regular_file(kept));
    CHECK(!std::filesystem::exists(f.sd / "SAVEDATA00"));
    CHECK(!std::filesystem::exists(f.sd / "SAVEDATA00.param"));
    CHECK(!std::filesystem::exists(f.sd / "SAVEDATA00.blocks"));
    CHECK(!std::filesystem::exists(f.player.Saves("PPSA01001") / "_sd_backup" / "SAVEDATA00"));
    CHECK(std::filesystem::exists(f.sd / "SAVEDATA01"));
    CHECK_EQ(launcher::ListSaveSlots(f.player, "PPSA01001").size(), std::size_t{2});
    CHECK_THROWS(launcher::DeleteSaveSlot(f.player, "PPSA01001", *Find(slots, "SAVEDATA00"), control));

    // The backup made first holds it, the game's own backup too.
    launcher::RestoreSaves(f.player, "PPSA01001", kept, control);
    CHECK_EQ(ReadText(f.sd / "SAVEDATA00" / "sdimg_SAVEDATA00"), std::string("chapter four"));
    CHECK_EQ(ReadText(f.player.Saves("PPSA01001") / "_sd_backup" / "SAVEDATA00" / "save" / "sdimg_SAVEDATA00"), std::string("chapter three"));
    const auto back = launcher::ListSaveSlots(f.player, "PPSA01001");
    CHECK_EQ(back[0].title, std::string("Autosave"));

    // A memory save.
    const auto memory = *Find(launcher::ListSaveSlots(f.player, "PPSA01001"), "u1/slot0");
    launcher::DeleteSaveSlot(f.player, "PPSA01001", memory, control);
    CHECK(!std::filesystem::exists(f.player.Saves("PPSA01001") / "_sd_mem" / "u1" / "slot0.bin"));

    // Names that would leave the saves folder are refused.
    launcher::SaveSlot outside;
    outside.name = "..";
    CHECK_THROWS(launcher::DeleteSaveSlot(f.player, "PPSA01001", outside, control));
    outside.kind = launcher::SaveSlot::Kind::Memory;
    outside.name = "u1/../../x";
    CHECK_THROWS(launcher::DeleteSaveSlot(f.player, "PPSA01001", outside, control));
}

TEST(ASaveIsCopiedToAnotherProfile) {
    SavesFixture f;
    launcher::JobControl control;
    const auto slots = launcher::ListSaveSlots(f.player, "PPSA01001");
    const auto& autosave = *Find(slots, "SAVEDATA00");
    CHECK(!launcher::CopySaveSlot(f.player, "PPSA01001", autosave, "Guest", control).has_value());  // nothing replaced
    const auto guestSd = f.guest.Saves("PPSA01001") / "_sd";
    CHECK_EQ(ReadText(guestSd / "SAVEDATA00" / "sdimg_SAVEDATA00"), std::string("chapter four"));
    const auto copied = launcher::ListSaveSlots(f.guest, "PPSA01001");
    CHECK_EQ(copied.size(), std::size_t{1});
    CHECK_EQ(copied[0].subTitle, std::string("Chapter 4: The Shallows"));
    CHECK(copied[0].gameBackup);
    CHECK(!std::filesystem::exists(f.guest.Saves("PPSA01001").parent_path() / "PPSA01001.restoring"));

    // Again, over the guest's own: theirs goes into their backups first, and a file
    // the copy doesn't have doesn't stay behind.
    WriteText(guestSd / "SAVEDATA00" / "sdimg_SAVEDATA00", "guest's game");
    WriteText(guestSd / "SAVEDATA00" / "extra", "guest only");
    const auto kept = launcher::CopySaveSlot(f.player, "PPSA01001", autosave, "Guest", control);
    CHECK(kept.has_value());
    CHECK(kept->parent_path() == launcher::SaveBackupFolder(f.guest, "PPSA01001"));
    CHECK_EQ(ReadText(guestSd / "SAVEDATA00" / "sdimg_SAVEDATA00"), std::string("chapter four"));
    CHECK(!std::filesystem::exists(guestSd / "SAVEDATA00" / "extra"));
    // The player's own save is as it was.
    CHECK_EQ(ReadText(f.sd / "SAVEDATA00" / "sdimg_SAVEDATA00"), std::string("chapter four"));

    CHECK_THROWS(launcher::CopySaveSlot(f.player, "PPSA01001", autosave, "Player", control));
    CHECK_THROWS(launcher::CopySaveSlot(f.player, "PPSA01001", autosave, "Nobody", control));
}

// Windows neither deletes a read-only file nor dates it the usual way.
TEST(AReadOnlySaveIsCopiedAndReplaced) {
    SavesFixture f;
    launcher::JobControl control;
    const auto lock = [](const std::filesystem::path& file) {
        std::filesystem::permissions(file, std::filesystem::perms::owner_write | std::filesystem::perms::group_write | std::filesystem::perms::others_write, std::filesystem::perm_options::remove);
    };
    const auto original = f.sd / "SAVEDATA00" / "sdimg_SAVEDATA00";
    const auto time = std::filesystem::last_write_time(original) - std::chrono::hours(48);
    std::filesystem::last_write_time(original, time);
    lock(original);
    const auto slots = launcher::ListSaveSlots(f.player, "PPSA01001");
    const auto& autosave = *Find(slots, "SAVEDATA00");
    CHECK(!launcher::CopySaveSlot(f.player, "PPSA01001", autosave, "Guest", control).has_value());
    const auto copy = f.guest.Saves("PPSA01001") / "_sd" / "SAVEDATA00" / "sdimg_SAVEDATA00";
    CHECK_EQ(ReadText(copy), std::string("chapter four"));
    CHECK(std::filesystem::last_write_time(copy) == time);
    // Again, over the read-only copy, and past one an earlier try left behind.
    const auto left = f.guest.Saves("PPSA01001").parent_path() / "PPSA01001.restoring" / "_sd" / "SAVEDATA00" / "sdimg_SAVEDATA00";
    WriteText(left, "left behind");
    lock(left);
    CHECK(launcher::CopySaveSlot(f.player, "PPSA01001", autosave, "Guest", control).has_value());
    CHECK_EQ(ReadText(copy), std::string("chapter four"));
    CHECK(!std::filesystem::exists(f.guest.Saves("PPSA01001").parent_path() / "PPSA01001.restoring"));
    // A backup is restored over it.
    const auto backup = launcher::BackUpSaves(f.player, "PPSA01001", control);
    CHECK(launcher::RestoreSaves(f.player, "PPSA01001", backup, control).has_value());
    CHECK_EQ(ReadText(original), std::string("chapter four"));
}

// A game can cut a title in the middle of a character.
TEST(ASaveWithABrokenTitleIsExported) {
    SavesFixture f;
    launcher::JobControl control;
    WriteParam(f.sd / "SAVEDATA00.param", "Autosave \xE3\x82", "", "", 1900000000);
    const auto slots = launcher::ListSaveSlots(f.player, "PPSA01001");
    const auto zip = f.temp.Path() / "Autosave.zip";
    launcher::ExportSaveSlot(f.player, "PPSA01001", *Find(slots, "SAVEDATA00"), zip, control);
    CHECK(launcher::ReadExportedSave(zip).title.starts_with("Autosave "));
}

TEST(ASaveIsExportedAndImported) {
    SavesFixture f;
    launcher::JobControl control;
    const auto slots = launcher::ListSaveSlots(f.player, "PPSA01001");
    const auto zip = f.temp.Path() / "out" / "Autosave.zip";
    std::filesystem::create_directories(zip.parent_path());
    launcher::ExportSaveSlot(f.player, "PPSA01001", *Find(slots, "SAVEDATA00"), zip, control);
    CHECK(std::filesystem::is_regular_file(zip));
    CHECK(!std::filesystem::exists(zip.parent_path() / "Autosave.zip.info"));
    const auto read = launcher::ReadExportedSave(zip);
    CHECK_EQ(read.serial, std::string("PPSA01001"));
    CHECK_EQ(read.name, std::string("SAVEDATA00"));
    CHECK_EQ(read.title, std::string("Autosave"));
    CHECK(read.kind == launcher::SaveSlot::Kind::Folder);

    // Into a profile that doesn't have it.
    CHECK(!launcher::ImportSaveSlot(f.guest, "PPSA01001", zip, control).has_value());
    CHECK_EQ(ReadText(f.guest.Saves("PPSA01001") / "_sd" / "SAVEDATA00.param").size(), std::size_t{1328});
    CHECK_EQ(ReadText(f.guest.Saves("PPSA01001") / "_sd_backup" / "SAVEDATA00" / "save" / "sdimg_SAVEDATA00"), std::string("chapter three"));

    // Over the same save, changed since: the current one is backed up first.
    WriteText(f.sd / "SAVEDATA00" / "sdimg_SAVEDATA00", "chapter five");
    const auto kept = launcher::ImportSaveSlot(f.player, "PPSA01001", zip, control);
    CHECK(kept.has_value());
    CHECK_EQ(ReadText(f.sd / "SAVEDATA00" / "sdimg_SAVEDATA00"), std::string("chapter four"));
    CHECK_EQ(ReadText(f.sd / "SAVEDATA01" / "sdimg_SAVEDATA01"), std::string("chapter three"));  // others untouched

    // Another game's save, a zip of something else, a zip naming files outside the save.
    CHECK_THROWS(launcher::ImportSaveSlot(f.player, "PPSA09999", zip, control));
    const auto backup = launcher::BackUpSaves(f.player, "PPSA01001", control);
    CHECK_THROWS(launcher::ReadExportedSave(backup));
    const auto bad = f.temp.Path() / "out" / "bad.zip";
    {
        launcher::ZipWriter writer(bad);
        const std::string info = R"({"version":1,"titleId":"PPSA01001","kind":"folder","name":"SAVEDATA00"})";
        writer.AddBytes(launcher::SaveExportInfo, {reinterpret_cast<const std::uint8_t*>(info.data()), info.size()});
        writer.AddBytes("_sd/SAVEDATA01/sdimg_SAVEDATA01", fixture::Bytes("not this one"));
        writer.Finish();
    }
    CHECK_THROWS(launcher::ImportSaveSlot(f.player, "PPSA01001", bad, control));
    CHECK_EQ(ReadText(f.sd / "SAVEDATA01" / "sdimg_SAVEDATA01"), std::string("chapter three"));

    // A memory save goes the same way.
    const auto memoryZip = f.temp.Path() / "out" / "memory.zip";
    launcher::ExportSaveSlot(f.player, "PPSA01001", *Find(slots, "u1/slot0"), memoryZip, control);
    CHECK(launcher::ReadExportedSave(memoryZip).kind == launcher::SaveSlot::Kind::Memory);
    launcher::ImportSaveSlot(f.guest, "PPSA01001", memoryZip, control);
    CHECK_EQ(ReadText(f.guest.Saves("PPSA01001") / "_sd_mem" / "u1" / "slot0.bin"), std::string("settings"));
}
