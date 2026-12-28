#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Archive.hpp"
#include "core/FileOps.hpp"
#include "core/Inflate.hpp"
#include "core/PkgCrypto.hpp"
#include "core/PkgInstall.hpp"
#include "core/Scanner.hpp"

namespace {

std::vector<std::uint8_t> Hex(std::string_view text) {
    std::vector<std::uint8_t> bytes;
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) bytes.push_back(static_cast<std::uint8_t>(std::stoi(std::string(text.substr(i, 2)), nullptr, 16)));
    return bytes;
}

std::string HexOf(std::span<const std::uint8_t> bytes) {
    std::string text;
    for (const auto byte : bytes) {
        char pair[3];
        std::snprintf(pair, sizeof(pair), "%02x", byte);
        text += pair;
    }
    return text;
}

std::vector<std::uint8_t> ReadAll(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

std::filesystem::path Fixture(const char* name) { return std::filesystem::path(LAUNCHER_SOURCE_DIR) / "tests" / "data" / name; }

// The files the test packages hold (made by a generator outside the project), by SHA-256.
const std::map<std::string, std::string> CommonFiles = {
    {"sce_module/libc.prx", "a15eb3ea406077d5c6d738bc05862fad466d765d0d021b132e13e5334b82e5a3"},
    {"data/big.bin", "7d069c21d151a80d37bf0d9f98ad6504ba32c615609fb5cc48e9540ed50fc7f5"},
    {"data/empty.txt", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
    {"sce_sys/about/right.sprx", "27042f4e6eca7d0b2a7ee4026df2ecfa51d3339e6d122aa099118ecd8563bad9"},
    {"sce_sys/icon0.png", "5559690110359df7c325e9f353fce91030c3ea2aa4c3d70abd26c9b36eb8f06d"},
    {"sce_sys/npbind.dat", "79fae1b1eec2c811447a30d37d4549725661c9fe2bc973580b3d1f49c426f8f6"},
};

std::map<std::string, std::string> Expected(const char* eboot, const char* sfo) {
    auto files = CommonFiles;
    files["eboot.bin"] = eboot;
    files["sce_sys/param.sfo"] = sfo;
    return files;
}

std::map<std::string, std::string> HashesIn(const std::filesystem::path& root) {
    std::map<std::string, std::string> found;
    for (const auto& item : std::filesystem::recursive_directory_iterator(root)) {
        if (!item.is_regular_file()) continue;
        const auto bytes = ReadAll(item.path());
        found[item.path().lexically_relative(root).generic_string()] = HexOf(launcher::Sha256(bytes));
    }
    return found;
}

}

TEST(Sha256AndHmacMatchTheStandardVectors) {
    const std::string abc = "abc";
    CHECK_EQ(HexOf(launcher::Sha256(std::span(reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size()))),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    // RFC 4231, test case 2.
    const std::string key = "Jefe", data = "what do ya want for nothing?";
    CHECK_EQ(HexOf(launcher::HmacSha256(std::span(reinterpret_cast<const std::uint8_t*>(key.data()), key.size()),
                                        std::span(reinterpret_cast<const std::uint8_t*>(data.data()), data.size()))),
             std::string("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
}

TEST(Sha3MatchesTheStandardVectors) {
    const auto hashOf = [](const std::string& text) { return HexOf(launcher::Sha3_256(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()))); };
    CHECK_EQ(hashOf(""), std::string("a7ffc6f8bf1ed76651c14756a061d662f580ff4de43b49fa82d80a4b80f8434a"));
    CHECK_EQ(hashOf("abc"), std::string("3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532"));
    // A block less a byte, a whole block, and more than one.
    CHECK_EQ(hashOf(std::string(135, 'a')), std::string("8094bb53c44cfb1e67b7c30447f9a1c33696d2463ecc1d9c92538913392843c9"));
    CHECK_EQ(hashOf(std::string(136, 'a')), std::string("3fc5559f14db8e453a0a3091edbd2bc25e11528d81c66fa570a4efdcc2695ee1"));
    CHECK_EQ(hashOf(std::string(300, 'a')), std::string("8a5720b2ca0cae7b89ad399c5daab22c29f5c72bcf30ab81e807d9bda95b4580"));
}

TEST(Sha256InPiecesMatchesTheStandardVectors) {
    const auto hashOf = [](std::span<const std::uint8_t> data, std::size_t piece) {
        launcher::Sha256Stream stream;
        for (std::size_t at = 0; at < data.size(); at += piece) stream.Update(data.subspan(at, std::min(piece, data.size() - at)));
        return HexOf(stream.Finish());
    };
    CHECK_EQ(hashOf({}, 1), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    // FIPS 180-2: a million "a", in pieces of every awkward size.
    const std::vector<std::uint8_t> million(1000000, 'a');
    for (const std::size_t piece : {std::size_t{1}, std::size_t{55}, std::size_t{64}, std::size_t{65}, std::size_t{4093}, million.size()}) {
        CHECK_EQ(hashOf(million, piece), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    }
    // 448 bits: the padding needs a block of its own.
    const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ(hashOf(std::span(reinterpret_cast<const std::uint8_t*>(two.data()), two.size()), 7),
             std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

TEST(XtsDecryptsTheIeeeVector) {
    // IEEE 1619, vector 1: both keys zero, sector 0.
    auto sector = Hex("917cf69ebd68b2ec9b9fe9a3eadda692cd43d2f59598ed858c02c2652fbf922e");
    const std::array<std::uint8_t, 16> zero{};
    const launcher::XtsDecryptor xts(zero, zero);
    xts.DecryptSector(sector, 0);
    CHECK_EQ(HexOf(sector), std::string(64, '0'));
}

TEST(InflateDecodesRawDeflate) {
    const auto compressed = Hex("cb48cdc9c957c84027751402dc829d1501");
    std::vector<std::uint8_t> out(64);
    const auto size = launcher::InflateRaw(compressed, out);
    CHECK_EQ(std::string(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(size)), std::string("hello hello hello hello, PFSC!"));
    std::vector<std::uint8_t> small(8);
    CHECK_THROWS(launcher::InflateRaw(compressed, small));  // more than the room it has
    const auto damaged = Hex("ff48cdc9c957c840");
    CHECK_THROWS(launcher::InflateRaw(damaged, out));
}

TEST(FakePs4PackagesAreRecognised) {
    // One made with the zero passcode, one sealed with the fake keys (and the newer PFS keys).
    const auto passcode = launcher::InspectPackage(Fixture("fake-ps4-passcode.pkg"));
    CHECK(passcode.platform == launcher::PackagePlatform::Ps4);
    CHECK(passcode.fake);
    CHECK_EQ(passcode.problem, std::string());
    CHECK_EQ(passcode.titleId, std::string("CUSA99901"));
    CHECK_EQ(passcode.title, std::string("Test Game zero"));
    CHECK_EQ(passcode.version, std::string("01.05"));
    CHECK_EQ(passcode.category, std::string("gd"));
    CHECK_EQ(passcode.fileCount, std::uint64_t{8});
    CHECK(!passcode.icon.empty());
    const auto keys = launcher::InspectPackage(Fixture("fake-ps4-keys.pkg"));
    CHECK(keys.fake);
    CHECK_EQ(keys.problem, std::string());
    CHECK_EQ(keys.titleId, std::string("CUSA99902"));
}

TEST(FakePs4PackagesInstallAsAFolderOrAZar) {
    fixture::TempDir temp;
    const auto expected = Expected("077824ed1bf12264d07b29f1ec3c6ffaf0972e6eca4a6e3ae314839f24eb85f2", "e62db2d68c5d33ef709b5ea5625879f406dd0ebf2eed6211e9cc1eb1875aad49");
    launcher::JobControl control;
    launcher::InstallPackage(Fixture("fake-ps4-passcode.pkg"), temp.Path() / "CUSA99901", false, control);
    CHECK(HashesIn(temp.Path() / "CUSA99901") == expected);
    CHECK_EQ(control.Done(), control.Total());

    launcher::JobControl zarControl;
    launcher::InstallPackage(Fixture("fake-ps4-passcode.pkg"), temp.Path() / "CUSA99901.zar", true, zarControl);
    launcher::JobControl unpack;
    launcher::ExtractZarToFolder(temp.Path() / "CUSA99901.zar", "", temp.Path() / "unpacked", unpack);
    CHECK(HashesIn(temp.Path() / "unpacked") == expected);
    CHECK(!std::filesystem::exists(temp.Path() / "CUSA99901.zar.partial"));

    launcher::JobControl sealed;
    launcher::InstallPackage(Fixture("fake-ps4-keys.pkg"), temp.Path() / "CUSA99902", false, sealed);
    CHECK(HashesIn(temp.Path() / "CUSA99902") ==
          Expected("dd92a5ffdf1b640328eb5227475ce40c4406c6e4a2c76c983d1530818c74c5af", "f9a81c67686d95397eb6df9e85d153b056e29f36e1203a7abd953fc8d89ca7e0"));

    // <serial>\app0 and <serial>\app0.zar: the folder is made, and both are games the scan finds
    // already in AnyPS5's layout.
    fixture::TempDir library;
    launcher::JobControl inFolder;
    launcher::InstallPackage(Fixture("fake-ps4-keys.pkg"), library.Path() / "CUSA99902" / "app0", false, inFolder);
    launcher::JobControl inZar;
    launcher::InstallPackage(Fixture("fake-ps4-passcode.pkg"), library.Path() / "CUSA99901" / "app0.zar", true, inZar);
    const auto result = launcher::Scan({.roots = {library.Path()}});
    CHECK_EQ(result.games.size(), std::size_t{2});
    for (const auto& game : result.games) CHECK(game.app0Parent == library.Path() / game.metadata.titleId);
}

TEST(AnExistingTargetOrACancelLeavesNothingBehind) {
    fixture::TempDir temp;
    std::filesystem::create_directories(temp.Path() / "taken");
    launcher::JobControl control;
    CHECK_THROWS(launcher::InstallPackage(Fixture("fake-ps4-passcode.pkg"), temp.Path() / "taken", false, control));
    CHECK(std::filesystem::is_empty(temp.Path() / "taken"));

    for (const bool zar : {false, true}) {
        launcher::JobControl cancelled;
        cancelled.Cancel();
        const auto target = temp.Path() / (zar ? "game.zar" : "game");
        CHECK_THROWS(launcher::InstallPackage(Fixture("fake-ps4-passcode.pkg"), target, zar, cancelled));
        CHECK(!std::filesystem::exists(target));
        CHECK(!std::filesystem::exists(temp.Path() / "game.zar.partial"));
        // A <serial> folder made for the install goes too.
        launcher::JobControl again;
        again.Cancel();
        CHECK_THROWS(launcher::InstallPackage(Fixture("fake-ps4-passcode.pkg"), temp.Path() / "CUSA99901" / (zar ? "app0.zar" : "app0"), zar, again));
        CHECK(!std::filesystem::exists(temp.Path() / "CUSA99901"));
        // One that was there already (empty) stays.
        std::filesystem::create_directory(temp.Path() / "CUSA99903");
        launcher::JobControl kept;
        kept.Cancel();
        CHECK_THROWS(launcher::InstallPackage(Fixture("fake-ps4-passcode.pkg"), temp.Path() / "CUSA99903" / (zar ? "app0.zar" : "app0"), zar, kept));
        CHECK(std::filesystem::is_directory(temp.Path() / "CUSA99903"));
        CHECK(std::filesystem::is_empty(temp.Path() / "CUSA99903"));
        launcher::JobControl into;
        launcher::InstallPackage(Fixture("fake-ps4-passcode.pkg"), temp.Path() / "CUSA99903" / (zar ? "app0.zar" : "app0"), zar, into);
        CHECK(std::filesystem::exists(temp.Path() / "CUSA99903" / (zar ? "app0.zar" : "app0")));
        launcher::RemoveTree(temp.Path() / "CUSA99903");
    }
}

TEST(RetailAndUnknownPackagesAreRefused) {
    fixture::TempDir temp;
    // A retail package: its key digests and sealed keys don't open with the fake keys.
    auto bytes = ReadAll(Fixture("fake-ps4-keys.pkg"));
    // Scramble its sealed key 3, as a retail package's would be to these keys.
    const auto keysOffset = [&] {
        const std::uint32_t table = (bytes[0x18] << 24) | (bytes[0x19] << 16) | (bytes[0x1a] << 8) | bytes[0x1b];
        const std::uint32_t at = table + 16;  // the first entry is the keys; its data offset
        return (bytes[at] << 24) | (bytes[at + 1] << 16) | (bytes[at + 2] << 8) | bytes[at + 3];
    }();
    for (std::size_t i = 0; i < 256; ++i) bytes[static_cast<std::size_t>(keysOffset) + 256 + 3 * 256 + i] ^= 0x5a;
    {
        std::ofstream(temp.Path() / "retail.pkg", std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    const auto retail = launcher::InspectPackage(temp.Path() / "retail.pkg");
    CHECK(retail.platform == launcher::PackagePlatform::Ps4);
    CHECK(!retail.fake);
    CHECK(retail.problem.find("retail") != std::string::npos);
    CHECK_EQ(retail.titleId, std::string("CUSA99902"));  // its metadata still reads
    launcher::JobControl control;
    CHECK_THROWS(launcher::InstallPackage(temp.Path() / "retail.pkg", temp.Path() / "out", false, control));

    std::ofstream(temp.Path() / "other.pkg", std::ios::binary) << "not a package at all";
    CHECK(launcher::InspectPackage(temp.Path() / "other.pkg").platform == launcher::PackagePlatform::Unknown);
}
