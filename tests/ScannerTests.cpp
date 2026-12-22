#include <algorithm>
#include <chrono>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Scanner.hpp"

using launcher::ExecutableKind;
using launcher::PackageFormat;
using launcher::Scan;
using launcher::ScanOptions;
using launcher::ZarLayout;

namespace {

const launcher::GameEntry* Find(const launcher::ScanResult& result, const std::string& titleId) {
    const auto found = std::find_if(result.games.begin(), result.games.end(), [&](const auto& game) { return game.metadata.titleId == titleId; });
    return found == result.games.end() ? nullptr : &*found;
}

bool HasProblemFor(const launcher::ScanResult& result, const std::filesystem::path& path) {
    return std::any_of(result.problems.begin(), result.problems.end(), [&](const auto& problem) { return problem.location == path; });
}

}

TEST(FindsFolderGamesAtAnyDepth) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "PPSA00001", fixture::Game("PPSA00001", "First"));
    fixture::WriteFolder(temp.Path() / "nested" / "deeper" / "Second", fixture::Game("PPSA00002", "Second"));
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK_EQ(result.games.size(), std::size_t{2});
    CHECK(result.problems.empty());
    const auto* first = Find(result, "PPSA00001");
    CHECK(first != nullptr);
    CHECK(first->format == PackageFormat::Folder);
    CHECK(first->executable.kind == ExecutableKind::Elf);
    CHECK_EQ(first->metadata.name, std::string("First"));
    CHECK_EQ(std::string(first->icon.begin(), first->icon.end()), std::string("not really a png"));
}

TEST(RootFolderItselfCanBeAGame) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path(), fixture::Game("PPSA00001", "First"));
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK_EQ(result.games.size(), std::size_t{1});
}

TEST(FolderWithoutEbootIsNotAGame) {
    fixture::TempDir temp;
    auto tree = fixture::Game("PPSA00001", "First");
    tree.erase("eboot.bin");
    fixture::WriteFolder(temp.Path() / "Broken", tree);
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK(result.games.empty());
    CHECK(result.problems.empty());
}

TEST(DoesNotDescendIntoAGame) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "Outer", fixture::Game("PPSA00001", "Outer"));
    fixture::WriteFolder(temp.Path() / "Outer" / "Media" / "Inner", fixture::Game("PPSA00002", "Inner"));
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK_EQ(result.games.size(), std::size_t{1});
    CHECK(Find(result, "PPSA00001") != nullptr);
}

TEST(SkipsExcludedFolders) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "games" / "A", fixture::Game("PPSA00001", "A"));
    fixture::WriteFolder(temp.Path() / "library" / "PPSA00001" / "app0", fixture::Game("PPSA00001", "A"));
    const auto result = Scan({.roots = {temp.Path()}, .excluded = {temp.Path() / "library"}});
    CHECK_EQ(result.games.size(), std::size_t{1});
    CHECK(result.games.front().location == temp.Path() / "games" / "A");
}

TEST(ReportsBadMetadataAndKeepsScanning) {
    fixture::TempDir temp;
    auto broken = fixture::Game("PPSA00001", "A");
    broken["sce_sys/param.json"] = fixture::Bytes("{ not json");
    fixture::WriteFolder(temp.Path() / "Broken", broken);
    fixture::WriteFolder(temp.Path() / "Good", fixture::Game("PPSA00002", "B"));
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK_EQ(result.games.size(), std::size_t{1});
    CHECK(HasProblemFor(result, temp.Path() / "Broken"));
}

TEST(ReportsMissingRoot) {
    fixture::TempDir temp;
    const auto missing = temp.Path() / "nope";
    const auto result = Scan({.roots = {missing}});
    CHECK(result.games.empty());
    CHECK(HasProblemFor(result, missing));
}

TEST(ReadsZarWithAppZeroAtRoot) {
    fixture::TempDir temp;
    auto tree = fixture::Game("PPSA00003", "Packed");
    tree["eboot.bin"] = fixture::Self();
    fixture::WriteZar(temp.Path() / "Packed.zar", tree);
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK(result.problems.empty());
    const auto* game = Find(result, "PPSA00003");
    CHECK(game != nullptr);
    CHECK(game->format == PackageFormat::Zar);
    CHECK(game->layout == ZarLayout::Root);
    CHECK(game->executable.kind == ExecutableKind::Self);
    CHECK_EQ(game->metadata.name, std::string("Packed"));
    CHECK_EQ(game->icon.size(), std::size_t{16});
}

TEST(ReadsZarWithOneTopLevelFolder) {
    fixture::TempDir temp;
    fixture::WriteZar(temp.Path() / "Nested.ZAR", fixture::Prefixed(fixture::Game("PPSA00004", "Nested"), "Nested Game/"));
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK(result.problems.empty());
    const auto* game = Find(result, "PPSA00004");
    CHECK(game != nullptr);
    CHECK(game->layout == ZarLayout::Nested);
    CHECK_EQ(game->innerPrefix, std::string("Nested Game/"));
    CHECK(game->executable.kind == ExecutableKind::Elf);
}

TEST(ZarWithoutGameOrDamagedIsAProblem) {
    fixture::TempDir temp;
    fixture::WriteZar(temp.Path() / "Empty.zar", {{"readme.txt", fixture::Bytes("hello")}});
    fixture::WriteFolder(temp.Path(), {{"Garbage.zar", fixture::Bytes("this is not a zarchive")}});
    auto two = fixture::Prefixed(fixture::Game("PPSA00005", "A"), "A/");
    two.merge(fixture::Prefixed(fixture::Game("PPSA00006", "B"), "B/"));
    fixture::WriteZar(temp.Path() / "Two.zar", two);
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK(result.games.empty());
    CHECK(HasProblemFor(result, temp.Path() / "Empty.zar"));
    CHECK(HasProblemFor(result, temp.Path() / "Garbage.zar"));
    CHECK(HasProblemFor(result, temp.Path() / "Two.zar"));
}

TEST(ZarMissingEbootIsListedAsMissing) {
    fixture::TempDir temp;
    auto tree = fixture::Game("PPSA00007", "No Eboot");
    tree.erase("eboot.bin");
    fixture::WriteZar(temp.Path() / "NoEboot.zar", tree);
    const auto result = Scan({.roots = {temp.Path()}});
    const auto* game = Find(result, "PPSA00007");
    CHECK(game != nullptr);
    CHECK(game->executable.kind == ExecutableKind::Missing);
}

TEST(GroupsDuplicatesByTitleId) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "Folder", fixture::Game("PPSA00008", "Same"));
    fixture::WriteZar(temp.Path() / "Same.zar", fixture::Game("PPSA00008", "Same"));
    fixture::WriteFolder(temp.Path() / "Other", fixture::Game("PPSA00009", "Other"));
    const auto result = Scan({.roots = {temp.Path()}});
    const auto groups = launcher::GroupByTitleId(result.games);
    CHECK_EQ(groups.size(), std::size_t{2});
    CHECK_EQ(groups.at("PPSA00008").size(), std::size_t{2});
}

TEST(SkipsUnfinishedConversions) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "Game.partial", fixture::Game("PPSA00011", "Half Extracted"));
    fixture::WriteFolder(temp.Path(), {{"Other.zar.partial", fixture::Bytes("half packed")}});
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK(result.games.empty());
    CHECK(result.problems.empty());
}

TEST(NotesAnUnwrappedEboot) {
    fixture::TempDir temp;
    auto tree = fixture::Game("PPSA00012", "Unwrapped");
    tree["eboot.bin"] = fixture::Self();
    tree["eboot.elf"] = fixture::Elf64();
    fixture::WriteFolder(temp.Path() / "U", tree);
    const auto result = Scan({.roots = {temp.Path()}});
    CHECK_EQ(result.games.size(), std::size_t{1});
    CHECK(result.games.front().executable.kind == ExecutableKind::Self);
    CHECK(result.games.front().unwrapped.has_value());
    CHECK(result.games.front().unwrapped->kind == ExecutableKind::Elf);
}

TEST(IconLargerThanLimitIsSkipped) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "A", fixture::Game("PPSA00010", "A"));
    const auto result = Scan({.roots = {temp.Path()}, .maxIconSize = 4});
    CHECK_EQ(result.games.size(), std::size_t{1});
    CHECK(result.games.front().icon.empty());
}

namespace {

ScanOptions Cached(const fixture::TempDir& temp, const std::string& tag = "1.0") {
    return {.roots = {temp.Path() / "games"}, .cacheFolder = temp.Path() / "cache", .cacheTag = tag};
}

// Moves a file's time on, as a later write would, without waiting for the clock.
void Touch(const std::filesystem::path& file) {
    std::filesystem::last_write_time(file, std::filesystem::last_write_time(file) + std::chrono::seconds(5));
}

}

TEST(SecondScanTakesUnchangedGamesFromTheCache) {
    fixture::TempDir temp;
    auto tree = fixture::Game("PPSA00020", "Cached");
    tree["eboot.bin"] = fixture::Self();
    tree["sce_module/libone.prx"] = fixture::Elf64();
    tree["sce_sys/changeinfo/changeinfo.xml"] = fixture::Bytes(R"(<changeinfo><changes app_ver="01.00">First</changes></changeinfo>)");
    fixture::WriteFolder(temp.Path() / "games" / "Folder", tree);
    fixture::WriteZar(temp.Path() / "games" / "Packed.zar", fixture::Prefixed(fixture::Game("PPSA00021", "Packed"), "Inner/"));
    const auto first = Scan(Cached(temp));
    CHECK_EQ(first.games.size(), std::size_t{2});
    CHECK_EQ(first.fromCache, std::size_t{0});
    CHECK(std::filesystem::is_regular_file(temp.Path() / "cache" / launcher::ScanCacheIndex));
    const auto second = Scan(Cached(temp));
    CHECK_EQ(second.fromCache, std::size_t{2});
    CHECK(launcher::SameScan(first, second));
    const auto* packed = Find(second, "PPSA00021");
    CHECK(packed != nullptr);
    CHECK(packed->layout == ZarLayout::Nested);
    CHECK_EQ(packed->innerPrefix, std::string("Inner/"));
    CHECK_EQ(std::string(packed->icon.begin(), packed->icon.end()), std::string("not really a png"));
}

TEST(ChangedFilesAreReadAgain) {
    fixture::TempDir temp;
    const auto game = temp.Path() / "games" / "Folder";
    fixture::WriteFolder(game, fixture::Game("PPSA00022", "Before"));
    fixture::WriteZar(temp.Path() / "games" / "Packed.zar", fixture::Game("PPSA00023", "Packed"));
    Scan(Cached(temp));

    fixture::WriteFolder(game, {{"sce_sys/param.json", fixture::Bytes(fixture::ParamJson("PPSA00022", "After"))}});
    Touch(game / "sce_sys/param.json");
    auto result = Scan(Cached(temp));
    CHECK_EQ(result.fromCache, std::size_t{1});
    CHECK_EQ(Find(result, "PPSA00022")->metadata.name, std::string("After"));

    // A module converted in place: same name, new contents.
    fixture::WriteFolder(game, {{"sce_module/libtwo.prx", fixture::Self()}});
    result = Scan(Cached(temp));
    CHECK_EQ(Find(result, "PPSA00022")->modules.self, 1);
    fixture::WriteFolder(game, {{"sce_module/libtwo.prx", fixture::Elf64()}});
    Touch(game / "sce_module/libtwo.prx");
    result = Scan(Cached(temp));
    CHECK_EQ(Find(result, "PPSA00022")->modules.self, 0);
    CHECK_EQ(Find(result, "PPSA00022")->modules.elf, 1);

    fixture::WriteZar(temp.Path() / "games" / "Packed.zar", fixture::Game("PPSA00023", "Repacked"));
    Touch(temp.Path() / "games" / "Packed.zar");
    result = Scan(Cached(temp));
    CHECK_EQ(Find(result, "PPSA00023")->metadata.name, std::string("Repacked"));
}

TEST(CacheOfAnotherVersionIsNotUsed) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "games" / "Folder", fixture::Game("PPSA00024", "Game"));
    Scan(Cached(temp, "1.0"));
    CHECK_EQ(Scan(Cached(temp, "1.1")).fromCache, std::size_t{0});
    CHECK_EQ(Scan(Cached(temp, "1.1")).fromCache, std::size_t{1});
}

TEST(GamesThatAreGoneLeaveTheCache) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "games" / "Kept", fixture::Game("PPSA00025", "Kept"));
    fixture::WriteFolder(temp.Path() / "games" / "Gone", fixture::Game("PPSA00026", "Gone"));
    Scan(Cached(temp));
    const auto icons = [&] {
        std::size_t count = 0;
        for ([[maybe_unused]] const auto& item : std::filesystem::directory_iterator(temp.Path() / "cache" / "icons")) ++count;
        return count;
    };
    CHECK_EQ(icons(), std::size_t{2});
    std::filesystem::remove_all(temp.Path() / "games" / "Gone");
    const auto result = Scan(Cached(temp));
    CHECK_EQ(result.games.size(), std::size_t{1});
    CHECK_EQ(icons(), std::size_t{1});
}

TEST(ABrokenCacheIsIgnored) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "games" / "Folder", fixture::Game("PPSA00027", "Game"));
    std::filesystem::create_directories(temp.Path() / "cache");
    fixture::WriteFolder(temp.Path() / "cache", {{launcher::ScanCacheIndex, fixture::Bytes("{not json")}});
    auto result = Scan(Cached(temp));
    CHECK_EQ(result.games.size(), std::size_t{1});
    // A missing icon file is a miss too.
    for (const auto& item : std::filesystem::directory_iterator(temp.Path() / "cache" / "icons")) std::filesystem::remove(item.path());
    result = Scan(Cached(temp));
    CHECK_EQ(result.fromCache, std::size_t{0});
    CHECK_EQ(result.games.front().icon.size(), std::size_t{16});
    // Neither is a title ID that isn't one taken from it: folders are named after it.
    const auto index = temp.Path() / "cache" / launcher::ScanCacheIndex;
    std::ifstream in(index, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const auto at = text.find("\"titleId\":\"PPSA00027\"");
    CHECK(at != std::string::npos);
    text.replace(at, 21, "\"titleId\":\"../../evil\"");
    fixture::WriteFolder(temp.Path() / "cache", {{launcher::ScanCacheIndex, fixture::Bytes(text)}});
    result = Scan(Cached(temp));
    CHECK_EQ(result.fromCache, std::size_t{0});
    CHECK_EQ(result.games.front().metadata.titleId, std::string("PPSA00027"));
}

#ifndef _WIN32
// Only on Linux can a folder's name be something else than Unicode.
TEST(AGameTheCacheCannotHoldLeavesTheOthersCached) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path() / "games" / "Good", fixture::Game("PPSA00030", "Good"));
    fixture::WriteFolder(temp.Path() / "games" / "Caf\xE9", fixture::Game("PPSA00031", "Odd"));
    CHECK_EQ(Scan(Cached(temp)).games.size(), std::size_t{2});
    const auto second = Scan(Cached(temp));
    CHECK_EQ(second.games.size(), std::size_t{2});
    CHECK_EQ(second.fromCache, std::size_t{1});
}
#endif

TEST(ScanListsTheFoldersToWatch) {
    fixture::TempDir temp;
    const auto root = temp.Path() / "games";
    fixture::WriteFolder(root / "sub" / "Folder", fixture::Game("PPSA00028", "Game"));
    fixture::WriteZar(root / "Packed.zar", fixture::Game("PPSA00029", "Packed"));
    const auto result = Scan({.roots = {root}});
    const auto has = [&](const std::filesystem::path& path) { return std::find(result.folders.begin(), result.folders.end(), path) != result.folders.end(); };
    CHECK(has(root));
    CHECK(has(root / "sub"));
    CHECK(has(root / "sub" / "Folder"));
    CHECK(has(root / "sub" / "Folder" / "sce_sys"));
    CHECK(!has(root / "sub" / "Folder" / "Media"));  // the game's data
}

TEST(OnlyChangesTheScanReadsCallForAScan) {
    fixture::TempDir temp;
    const auto root = temp.Path() / "games";
    auto homeTree = fixture::Game("PPSA00030", "Home");
    fixture::WriteFolder(root / "Home" / "app0", homeTree);
    fixture::WriteFolder(root / "Home", {{launcher::GameHomeMarker, fixture::Bytes("{}")}});
    fixture::WriteFolder(root / "Plain", fixture::Game("PPSA00031", "Plain"));
    fixture::WriteZar(root / "Packed.zar", fixture::Game("PPSA00032", "Packed"));
    const auto library = temp.Path() / "library";
    const auto known = Scan({.roots = {root}});
    CHECK_EQ(known.games.size(), std::size_t{3});
    const auto affects = [&](const std::filesystem::path& path) { return launcher::AffectsScan(path, known, {library}); };
    // Not read by the scan: the game's data, the saves beside the exe, the launcher's own folders.
    CHECK(!affects(root / "Plain" / "Media" / "data.bin"));
    CHECK(!affects(root / "Home" / "app0" / "Media" / "level.pak"));
    CHECK(!affects(root / "Home" / "_sd" / "save.dat"));
    CHECK(!affects(root / "Home" / "PPSA00030.exe"));
    CHECK(!affects(library / "cache" / "scan" / "scan.json"));
    // Read by it.
    CHECK(affects(root / "Plain" / "eboot.bin"));
    CHECK(affects(root / "Plain" / "EBOOT.ELF"));
    CHECK(affects(root / "Plain" / "sce_sys" / "param.json"));
    CHECK(affects(root / "Plain" / "sce_module" / "libc.prx"));
    CHECK(affects(root / "Plain" / "Media"));  // on the way to Media/Modules
    CHECK(affects(root / "Plain" / "Media" / "Plugins" / "x.prx"));
    CHECK(affects(root / "Plain"));
    CHECK(affects(root / "Home" / "app0.zar"));
    CHECK(affects(root / "Home" / launcher::GameHomeMarker));
    CHECK(affects(root / "Packed.zar"));
    // Anything outside the games: a new game, maybe.
    CHECK(affects(root / "New Game"));
    CHECK(affects(root / "New.zar"));
}
