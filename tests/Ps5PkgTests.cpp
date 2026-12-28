#include <iterator>
#include <map>
#include <string>

#include "Fixtures.hpp"
#include "Framework.hpp"
#include "Ps5PkgFixture.hpp"

#include "core/Archive.hpp"
#include "core/Dlc.hpp"
#include "core/PkgInstall.hpp"
#include "core/Ps5Pkg.hpp"
#include "core/Scanner.hpp"

namespace {

std::map<std::string, fixture::Buffer> FilesOf(launcher::Ps5Package& package) {
    std::map<std::string, fixture::Buffer> files;
    for (const auto& [name, bytes] : package.Metadata()) files["sce_sys/" + name] = bytes;
    for (const auto& file : package.Files()) {
        fixture::Buffer bytes(file.size);
        package.Read(file, 0, bytes.data(), bytes.size());
        files[file.path] = std::move(bytes);
    }
    return files;
}

// Every file below folder with its bytes.
std::map<std::string, fixture::Buffer> FilesIn(const std::filesystem::path& folder) {
    std::map<std::string, fixture::Buffer> files;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(folder)) {
        if (!entry.is_regular_file()) continue;
        std::ifstream file(entry.path(), std::ios::binary);
        files[entry.path().lexically_relative(folder).generic_string()] = {std::istreambuf_iterator<char>(file), {}};
    }
    return files;
}

// The package built from spec, opened down to its file list.
void OpenAll(const std::filesystem::path& folder, const fixture::Ps5Spec& spec) {
    fixture::WriteBytes(folder / "bad.pkg", fixture::BuildPs5Package(spec).bytes);
    launcher::Ps5Package package(folder / "bad.pkg");
    package.Files();
}

}

TEST(APs5PackageGivesItsFiles) {
    fixture::TempDir temp;
    for (const int shape : {0, 1, 2, 3, 4, 5, 8, 9, 100, 103}) {
        fixture::Ps5Spec spec;
        spec.alignedTable = shape % 2 == 0;
        spec.compressed = shape % 4 < 2;
        spec.longZeros = shape / 4 % 25;
        spec.encrypted = shape >= 100;
        if (spec.encrypted) spec.seed = "0123456789ABCDEF";
        const auto built = fixture::BuildPs5Package(spec);
        fixture::WriteBytes(temp.Path() / "game.pkg", built.bytes);
        launcher::Ps5Package package(temp.Path() / "game.pkg");
        CHECK(!package.Retail());
        CHECK_EQ(package.ContentId(), std::string("EP9000-PPSA99902_00-TESTGAME00000001"));
        CHECK(FilesOf(package) == built.files);
        for (const auto& file : package.Files()) {
            if (file.path != "assets/data.bin") continue;
            fixture::Buffer part(0x20);  // across two blocks
            package.Read(file, 0xF0, part.data(), part.size());
            const auto& whole = built.files.at(file.path);
            CHECK(part == fixture::Buffer(whole.begin() + 0xF0, whole.begin() + 0x110));
            CHECK_THROWS(package.Read(file, 0x2F0, part.data(), part.size()));
        }
    }
}

TEST(ASealedOrUnsafePs5PackageIsRefused) {
    fixture::TempDir temp;
    fixture::Ps5Spec retail;
    retail.retail = 0x80;
    fixture::WriteBytes(temp.Path() / "retail.pkg", fixture::BuildPs5Package(retail).bytes);
    CHECK(launcher::Ps5Package(temp.Path() / "retail.pkg").Retail());
    fixture::Ps5Spec encrypted;
    encrypted.seed = "SOMETHING-ELSE!!";
    CHECK_THROWS(OpenAll(temp.Path(), encrypted));  // not with the zero passcode's key
    encrypted.encrypted = true;
    OpenAll(temp.Path(), encrypted);
    // Sector numbers that wrap around: the inodes' block gets the highest one.
    auto wrapping = fixture::BuildPs5Package(encrypted).bytes;
    fixture::Put(wrapping, 0x68, ~std::uint64_t{0} - 1, 8);
    fixture::WriteBytes(temp.Path() / "wrapping.pkg", wrapping);
    launcher::Ps5Package wrapped(temp.Path() / "wrapping.pkg");
    CHECK_THROWS(wrapped.Files());
    for (const char* name : {"..", "a\\b", "x:y", "a/b"}) {
        fixture::Ps5Spec unsafe;
        unsafe.moduleName = name;
        CHECK_THROWS(OpenAll(temp.Path(), unsafe));
    }
    fixture::Ps5Spec entry;
    entry.extraEntry = "../evil.bin";
    CHECK_THROWS(OpenAll(temp.Path(), entry));
    fixture::Ps5Spec large;
    large.repeatedEntries = 40;  // of 8 MiB each, all the same bytes of the file
    CHECK_THROWS(OpenAll(temp.Path(), large));
}

TEST(APs5PackageInstallsAsAFolderOrAZar) {
    fixture::TempDir temp;
    const auto built = fixture::BuildPs5Package();
    const auto package = temp.Path() / "game.pkg";
    fixture::WriteBytes(package, built.bytes);
    const auto info = launcher::InspectPackage(package);
    CHECK_EQ(info.problem, std::string());
    CHECK(info.platform == launcher::PackagePlatform::Ps5);
    CHECK(info.fake);
    CHECK(!info.IsDlc());
    CHECK_EQ(info.titleId, std::string("PPSA99902"));
    CHECK_EQ(info.title, std::string("Test Game five"));
    CHECK_EQ(info.version, std::string("01.002.000"));
    CHECK_EQ(info.contentId, std::string("EP9000-PPSA99902_00-TESTGAME00000001"));
    CHECK(info.icon == built.files.at("sce_sys/icon0.png"));
    CHECK_EQ(info.fileCount, std::uint64_t{built.files.size()});
    std::uint64_t size = 0;
    for (const auto& [path, bytes] : built.files) size += bytes.size();
    CHECK_EQ(info.installSize, size);

    const auto games = temp.Path() / "games";
    launcher::JobControl control;
    launcher::InstallPackage(package, games / "PPSA99902" / "app0", false, control);
    CHECK(FilesIn(games / "PPSA99902" / "app0") == built.files);
    CHECK_EQ(control.Done(), size);
    const auto found = launcher::Scan({.roots = {games}});
    CHECK_EQ(found.games.size(), std::size_t{1});
    CHECK(found.games.front().app0Parent == games / "PPSA99902");

    launcher::JobControl zar, unpack;
    launcher::InstallPackage(package, temp.Path() / "game.zar", true, zar);
    launcher::ExtractZarToFolder(temp.Path() / "game.zar", "", temp.Path() / "unpacked", unpack);
    CHECK(FilesIn(temp.Path() / "unpacked") == built.files);
}

// With a param.json in the metadata and in the game image, the one that is installed counts.
TEST(APs5PackagesOwnParamJsonIsTheOneShown) {
    fixture::TempDir temp;
    fixture::Ps5Spec spec;
    spec.imageParam = R"({"titleId":"PPSA99903","contentVersion":"02.000.000","applicationCategoryType":0})";
    const auto built = fixture::BuildPs5Package(spec);
    fixture::WriteBytes(temp.Path() / "game.pkg", built.bytes);
    const auto info = launcher::InspectPackage(temp.Path() / "game.pkg");
    CHECK_EQ(info.problem, std::string());
    CHECK_EQ(info.titleId, std::string("PPSA99903"));
    launcher::JobControl control;
    launcher::InstallPackage(temp.Path() / "game.pkg", temp.Path() / "out", false, control);
    CHECK(FilesIn(temp.Path() / "out") == built.files);
    // One whose game image can't be opened still says which game it is.
    spec.seed = "SOMETHING-ELSE!!";
    fixture::WriteBytes(temp.Path() / "sealed.pkg", fixture::BuildPs5Package(spec).bytes);
    const auto closed = launcher::InspectPackage(temp.Path() / "sealed.pkg");
    CHECK(!closed.problem.empty());
    CHECK_EQ(closed.titleId, std::string("PPSA99902"));
}

// An add-on's param.json has no applicationCategoryType.
TEST(APs5AddOnIsInstalledBesideItsGame) {
    fixture::TempDir temp;
    const auto package = temp.Path() / "dlc.pkg";
    const auto games = temp.Path() / "games", home = games / "PPSA99902";
    launcher::JobControl game;
    fixture::WriteBytes(package, fixture::BuildPs5Package().bytes);
    launcher::InstallPackage(package, home / "app0", false, game);
    fixture::Ps5Spec nameless;
    nameless.param = R"({"titleId":"PPSA99902"})";
    fixture::WriteBytes(package, fixture::BuildPs5Package(nameless).bytes);
    CHECK_EQ(launcher::InspectPackage(package).title, std::string());
    // With files of its own, and without any (no game image, or an empty one): it only unlocks something then.
    for (const int kind : {0, 1, 2}) {
        const bool files = kind == 0;
        fixture::Ps5Spec spec;
        spec.param = R"({"titleId":"PPSA99902","contentVersion":"01.000.000","localizedParameters":{"defaultLanguage":"en-US","en-US":{"titleName":"More Levels"}}})";
        spec.programName = "levels.bin";
        spec.image = kind != 1;
        spec.emptyImage = spec.encrypted = kind == 2;
        if (spec.encrypted) spec.seed = "0123456789ABCDEF";
        const auto built = fixture::BuildPs5Package(spec);
        fixture::WriteBytes(package, built.bytes);
        const auto info = launcher::InspectPackage(package);
        CHECK_EQ(info.problem, std::string());
        CHECK(info.IsDlc());
        CHECK_EQ(info.titleId, std::string("PPSA99902"));
        CHECK_EQ(info.fileCount, std::uint64_t{built.files.size()});
        launcher::JobControl control;
        const auto dlc = launcher::InstallDlc(package, home, control);
        CHECK_EQ(dlc.label, std::string("TESTGAME00000001"));
        CHECK_EQ(dlc.title, std::string("More Levels"));
        CHECK_EQ(dlc.version, std::string("01.000.000"));
        CHECK(FilesIn(home / dlc.folder) == built.files);
        const auto list = launcher::ListDlc(home);
        CHECK_EQ(list.size(), std::size_t{1});  // each replaces the one before
        CHECK_EQ(list.front().hasFiles, files);
        // Its param.json doesn't make it a game of its own.
        const auto found = launcher::Scan({.roots = {games}});
        CHECK_EQ(found.games.size(), std::size_t{1});
        CHECK_EQ(found.games.front().dlc, 1);
        CHECK(found.games.front().location == home / "app0");
    }
}

TEST(APs5PackageThatIsNoWholeGameIsRefused) {
    fixture::TempDir temp;
    const auto package = temp.Path() / "game.pkg";
    const auto refused = [&](const fixture::Ps5Spec& spec) {
        fixture::WriteBytes(package, fixture::BuildPs5Package(spec).bytes);
        const auto info = launcher::InspectPackage(package);
        CHECK(info.platform == launcher::PackagePlatform::Ps5);
        CHECK(!info.problem.empty());
        return info;
    };
    fixture::Ps5Spec retail;
    retail.retail = 0x80;
    CHECK(!refused(retail).fake);
    launcher::JobControl control;
    CHECK_THROWS(launcher::InstallPackage(package, temp.Path() / "out", false, control));
    CHECK(!std::filesystem::exists(temp.Path() / "out"));
    fixture::Ps5Spec empty;
    empty.image = false;
    CHECK(!refused(empty).IsDlc());
    empty.image = empty.emptyImage = true;
    CHECK(!refused(empty).IsDlc());
    fixture::Ps5Spec other;
    other.programName = "other.bin";
    CHECK(!refused(other).IsDlc());
}

// Damage anywhere is an error, never a crash or a read out of bounds.
TEST(ADamagedPs5PackageNeverCrashes) {
    fixture::TempDir temp;
    const auto good = fixture::BuildPs5Package().bytes;
    fixture::Ps5Spec sealedSpec;
    sealedSpec.encrypted = true;
    sealedSpec.seed = "0123456789ABCDEF";
    const auto sealed = fixture::BuildPs5Package(sealedSpec).bytes;
    std::uint32_t random = 12345;
    const auto next = [&](std::size_t limit) {
        random = random * 1664525u + 1013904223u;
        return static_cast<std::size_t>(random >> 8) % limit;
    };
    // Where the structures are: the header, the outer PFS's first blocks, the image's end, the metadata.
    for (int round = 0; round < 300; ++round) {
        auto bytes = round % 4 == 0 ? sealed : good;
        for (int edits = 0; edits < 4; ++edits) {
            const std::size_t places[] = {next(0x100), 0x10000 + next(0x400), 0x20000 + next(0x900), 0x30000 + next(0x100), bytes.size() - 1 - next(0x800), next(bytes.size())};
            bytes[places[next(6)]] = static_cast<std::uint8_t>(next(256));
        }
        if (next(5) == 0) bytes.resize(next(bytes.size()));
        fixture::WriteBytes(temp.Path() / "damaged.pkg", bytes);
        try {
            launcher::Ps5Package package(temp.Path() / "damaged.pkg");
            if (!package.Retail()) FilesOf(package);
        } catch (const std::exception&) {
        }
    }
}
