#include <fstream>
#include <iterator>
#include <string>

#include "DlcFixture.hpp"
#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Dlc.hpp"
#include "core/FileOps.hpp"
#include "core/PkgInstall.hpp"

using launcher::InstalledDlc;

namespace {

std::string Lines(const std::string& text) {  // without the comment at its start
    std::string rest;
    for (std::size_t start = 0; start < text.size();) {
        const auto end = std::min(text.find('\n', start), text.size());
        if (text[start] != '#') rest += text.substr(start, end - start) + "\n";
        start = end + 1;
    }
    return rest;
}

}

TEST(TheDlcLabelIsTheLastPartOfTheContentId) {
    CHECK_EQ(launcher::DlcLabel("EP9000-CUSA99901_00-TESTGAME00000001"), std::string("TESTGAME00000001"));
    CHECK_EQ(launcher::DlcLabel("EP9000-CUSA99901_00-A-B_1"), std::string("A-B_1"));
    for (const char* bad : {"", "EP9000-CUSA99901", "EP9000-CUSA99901_00-", "EP9000-CUSA99901_00-TESTGAME000000012", "EP9000-CUSA99901_00-../UP", "EP9000-CUSA99901_00-A=/B"}) {
        CHECK_EQ(launcher::DlcLabel(bad), std::string());
    }
}

TEST(ADlcPackageIsInstalledBesideItsGame) {
    fixture::TempDir temp;
    const auto package = temp.Path() / "dlc.pkg";
    fixture::WriteDlcPackage(package);
    const auto info = launcher::InspectPackage(package);
    CHECK(info.IsDlc());
    CHECK_EQ(info.problem, std::string());
    CHECK_EQ(info.fileCount, std::uint64_t{8});

    // addcont0 is the player's own: it's left alone, and the next number is used.
    const auto home = temp.Path() / "game";
    fixture::WriteFolder(home, {{"addcont0/mine.txt", fixture::Bytes("mine")}});
    launcher::JobControl control;
    const auto dlc = launcher::InstallDlc(package, home, control);
    CHECK(dlc == (InstalledDlc{"addcont1", "TESTGAME00000001", "EP9000-CUSA99901_00-TESTGAME00000001", "Test Game zero", "01.05"}));
    CHECK(std::filesystem::is_regular_file(home / "addcont1" / "data" / "big.bin"));
    CHECK(std::filesystem::is_regular_file(home / "addcont1" / "sce_sys" / "param.sfo"));
    CHECK(launcher::ReadDlc(home) == std::vector<InstalledDlc>{dlc});

    // The same add-on again replaces it.
    launcher::JobControl second;
    auto replacement = launcher::InstallDlc(package, home, second);
    CHECK_EQ(replacement.folder, std::string("addcont2"));
    CHECK_EQ(launcher::ReadDlc(home).size(), std::size_t{1});
    CHECK(!std::filesystem::exists(home / "addcont1"));
    CHECK(std::filesystem::is_regular_file(home / "addcont0" / "mine.txt"));

    // What the DLC window shows.
    const auto list = launcher::ListDlc(home);
    CHECK_EQ(list.size(), std::size_t{1});
    CHECK(list.front().dlc == replacement);
    CHECK(list.front().hasFiles);
    CHECK_EQ(list.front().size, info.installSize);
    CHECK(list.front().icon == home / "addcont2" / "sce_sys" / "icon0.png");

    // A replaced one's folder that couldn't be deleted then is noted, and the next install or
    // removal deletes it. One that can't be read as an add-on's folder is left alone.
    const auto note = [&](const std::string& folder) {
        fixture::WriteFolder(home, {{"addcont7/old", fixture::Bytes("old")},
                                    {launcher::DlcListName, fixture::Bytes(R"({"dlc":[{"folder":")" + folder + R"(","label":"TESTGAME00000001"}],"leftovers":["addcont7","../game","mine",7]})")}});
    };
    note("addcont2");
    CHECK_EQ(launcher::ReadDlc(home).size(), std::size_t{1});
    CHECK_EQ(launcher::DlcCount(home), 1);
    CHECK(launcher::DlcNames(home) == (std::vector<std::string>{launcher::DlcListName, "addcont2", "addcont7"}));
    launcher::JobControl third;
    const auto again = launcher::InstallDlc(package, home, third);
    CHECK_EQ(again.folder, std::string("addcont1"));
    CHECK(!std::filesystem::exists(home / "addcont7"));
    CHECK(!std::filesystem::exists(home / "addcont2"));
    CHECK(launcher::DlcNames(home) == (std::vector<std::string>{launcher::DlcListName, "addcont1"}));
    note("addcont1");
    launcher::RemoveDlc(home, dlc.label);
    CHECK(!std::filesystem::exists(home / "addcont7"));
    CHECK(launcher::DlcNames(home) == std::vector<std::string>{launcher::DlcListName});
    CHECK(std::filesystem::is_regular_file(home / "addcont0" / "mine.txt"));
    launcher::JobControl fourth;
    replacement = launcher::InstallDlc(package, home, fourth);

    // A cancelled one leaves what was there.
    launcher::JobControl cancelled;
    cancelled.Cancel();
    CHECK_THROWS(launcher::InstallDlc(package, home, cancelled));
    CHECK(!std::filesystem::exists(home / "addcont2"));
    CHECK(launcher::ReadDlc(home) == std::vector<InstalledDlc>{replacement});

    // One whose folder the player deleted isn't installed any more.
    std::filesystem::remove_all(home / replacement.folder);
    CHECK(launcher::ReadDlc(home).empty());

    // A game isn't an add-on.
    launcher::JobControl game;
    CHECK_THROWS(launcher::InstallDlc(std::filesystem::path(LAUNCHER_SOURCE_DIR) / "tests" / "data" / "fake-ps4-passcode.pkg", home, game));
}

TEST(ADlcPackageWithoutFilesIsInstalledToo) {
    fixture::TempDir temp;
    const auto package = temp.Path() / "key.pkg";
    fixture::WriteDlcPackage(package, false);
    CHECK_EQ(launcher::InspectPackage(package).problem, std::string());
    std::filesystem::create_directory(temp.Path() / "game");
    launcher::JobControl control;
    const auto dlc = launcher::InstallDlc(package, temp.Path() / "game", control);
    CHECK(std::filesystem::is_regular_file(temp.Path() / "game" / dlc.folder / "sce_sys" / "param.sfo"));
    CHECK(!std::filesystem::exists(temp.Path() / "game" / dlc.folder / "data"));

    CHECK(!launcher::ListDlc(temp.Path() / "game").front().hasFiles);
    CHECK_THROWS(launcher::RemoveDlc(temp.Path() / "game", "OTHER"));
    launcher::RemoveDlc(temp.Path() / "game", dlc.label);
    CHECK(!std::filesystem::exists(temp.Path() / "game" / dlc.folder));
    CHECK(launcher::ReadDlc(temp.Path() / "game").empty());
    CHECK_THROWS(launcher::RemoveDlc(temp.Path() / "game", dlc.label));

    // A game without an image is refused, by the install itself too.
    const auto game = temp.Path() / "game.pkg";
    fixture::WriteDlcPackage(game, false, "gd");
    CHECK(!launcher::InspectPackage(game).problem.empty());
    launcher::JobControl refused;
    CHECK_THROWS(launcher::InstallPackage(game, temp.Path() / "out", false, refused));
    CHECK(!std::filesystem::exists(temp.Path() / "out"));
}

TEST(ADlcPackageIsKeptInUserdata) {
    fixture::TempDir temp;
    const auto package = temp.Path() / "dlc.pkg", userdata = temp.Path() / "userdata", folder = launcher::KeptDlcFolder(userdata, "CUSA99901");
    CHECK(launcher::ListKeptDlc(userdata, "CUSA99901").empty());
    fixture::WriteDlcPackage(package);
    launcher::JobControl control;
    const auto kept = launcher::KeepDlcPackage(package, userdata, control);
    CHECK(kept.parent_path() == folder);
    CHECK(launcher::HoldsCopyOf(kept, package));
    CHECK_EQ(control.Done(), control.Total());
    const auto list = launcher::ListKeptDlc(userdata, "CUSA99901");
    CHECK_EQ(list.size(), std::size_t{1});
    CHECK(list.front().package == kept);
    CHECK_EQ(list.front().dlc.label, std::string("TESTGAME00000001"));
    CHECK_EQ(list.front().size, std::uint64_t{std::filesystem::file_size(package)});
    CHECK(launcher::ListKeptDlc(userdata, "CUSA00001").empty());
    CHECK(launcher::ListKeptDlc(userdata, "..").empty());

    // It installs like the package it was made from, and isn't copied onto itself.
    std::filesystem::create_directory(temp.Path() / "game");
    CHECK_EQ(launcher::InstallDlc(kept, temp.Path() / "game", control).label, std::string("TESTGAME00000001"));
    CHECK(launcher::KeepDlcPackage(kept, userdata, control) == kept);
    CHECK(launcher::HoldsCopyOf(kept, package));

    // A newer package of the same add-on takes its place; a cancelled copy doesn't.
    const auto first = temp.Path() / "first.pkg";
    std::filesystem::copy_file(kept, first);
    fixture::WriteDlcPackage(package, false);
    launcher::JobControl cancelled;
    cancelled.Cancel();
    CHECK_THROWS(launcher::KeepDlcPackage(package, userdata, cancelled));
    CHECK(launcher::HoldsCopyOf(kept, first));
    launcher::KeepDlcPackage(package, userdata, control);
    CHECK(launcher::HoldsCopyOf(kept, package));
    CHECK_EQ(std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator()), std::ptrdiff_t{1});

    // A game's package isn't kept, and a damaged file isn't offered.
    fixture::WriteDlcPackage(package, true, "gd");
    CHECK_THROWS(launcher::KeepDlcPackage(package, userdata, control));
    std::ofstream(folder / "broken.pkg") << "not a package";
    CHECK_EQ(launcher::ListKeptDlc(userdata, "CUSA99901").size(), std::size_t{1});
}

TEST(AnUnsafeOrDamagedDlcListIsNotUsed) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path(), {{"addcont0/x", fixture::Bytes("x")}, {"other/x", fixture::Bytes("x")},
                                       {launcher::DlcListName, fixture::Bytes(R"({"dlc":[{"folder":"other","label":"A"},{"folder":"../addcont0","label":"B"},)"
                                                                              R"({"folder":"addcont0","label":"C=/D"},{"folder":"addcont0","label":"E"},7]})")}});
    const auto dlc = launcher::ReadDlc(temp.Path());
    CHECK_EQ(dlc.size(), std::size_t{1});
    CHECK_EQ(dlc.front().label, std::string("E"));
    fixture::WriteFolder(temp.Path(), {{launcher::DlcListName, fixture::Bytes("{")}});
    CHECK_THROWS(launcher::ReadDlc(temp.Path()));
    CHECK(launcher::DlcNames(temp.Path()) == std::vector<std::string>{launcher::DlcListName});
}

TEST(TheRunsEntitlementsKeepThePlayersOwn) {
    fixture::TempDir temp;
    const auto own = temp.Path() / "own.ini";
    const std::vector<InstalledDlc> installed{{"addcont1", "INSTALLED", "", "", ""}, {"addcont4", "PLACED", "", "", ""}};
    CHECK_EQ(Lines(launcher::EntitlementsFor(installed, temp.Path(), own)), std::string("INSTALLED=/addcont1\nPLACED=/addcont4\n"));
    // The place in the file gives a label its folder, comments and blank lines don't count.
    fixture::WriteFolder(temp.Path(), {{"mydlc/x", fixture::Bytes("x")}, {"own.ini", fixture::Bytes("\xEF\xBB\xBF# mine\r\nFIRST\r\n\r\nSECOND ; note\r\nPLACED = /mydlc\r\nINSTALLED")}});
    CHECK_EQ(Lines(launcher::EntitlementsFor(installed, temp.Path(), own)),
             std::string("FIRST=/addcont0\nSECOND=/nofiles1\nPLACED = /mydlc\nINSTALLED=/addcont1\n"));
    // A folder that is gone (a reinstall made a new one), or another add-on's by now, isn't used
    // for an installed add-on; a label the launcher knows nothing about keeps its line.
    fixture::WriteFolder(temp.Path(), {{"addcont1/x", fixture::Bytes("x")}, {"own.ini", fixture::Bytes("INSTALLED=/addcont0\nPLACED=/addcont1\nOTHER=/gone")}});
    CHECK_EQ(Lines(launcher::EntitlementsFor(installed, temp.Path(), own)), std::string("OTHER=/gone\nINSTALLED=/addcont1\nPLACED=/addcont4\n"));
    // Nor is one written another way, or a replaced add-on's that is still to be deleted.
    fixture::WriteFolder(temp.Path(), {{"addcont0/x", fixture::Bytes("x")},
                                       {launcher::DlcListName, fixture::Bytes(R"({"dlc":[],"leftovers":["addcont0"]})")},
                                       {"own.ini", fixture::Bytes("INSTALLED=/addcont0\nPLACED=/addcont1/")}});
    CHECK_EQ(Lines(launcher::EntitlementsFor(installed, temp.Path(), own)), std::string("INSTALLED=/addcont1\nPLACED=/addcont4\n"));
}
