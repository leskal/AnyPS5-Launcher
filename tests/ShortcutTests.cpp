#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Shortcut.hpp"
#include "core/Utf8.hpp"

#ifdef _WIN32
#include "core/WinShim.hpp"
#endif

TEST(ShortcutNamesAreFileNames) {
    using launcher::ShortcutFileName;
    CHECK_EQ(ShortcutFileName("Astral Drift", "PPSA01001"), std::string("Astral Drift"));
    CHECK_EQ(ShortcutFileName("Drift: Part 2 / \"Gold\"?", "PPSA01001"), std::string("Drift Part 2 Gold"));
    CHECK_EQ(ShortcutFileName("  Etc...  ", "PPSA01001"), std::string("Etc"));
    CHECK_EQ(ShortcutFileName("???", "PPSA01001"), std::string("PPSA01001"));
    CHECK_EQ(ShortcutFileName("con", "PPSA01001"), std::string("PPSA01001"));
    CHECK_EQ(ShortcutFileName("Com1.x", "PPSA01001"), std::string("PPSA01001"));
    CHECK_EQ(ShortcutFileName("LPT\xC2\xB2", "PPSA01001"), std::string("PPSA01001"));  // LPT²
    CHECK_EQ(ShortcutFileName("Compass", "PPSA01001"), std::string("Compass"));
    CHECK_EQ(ShortcutFileName("Console", "PPSA01001"), std::string("Console"));
    CHECK_EQ(ShortcutFileName("\xCE\x91\xCE\xB2", "PPSA01001"), std::string("\xCE\x91\xCE\xB2"));
    // Cut between characters, not inside one.
    std::string greek;
    for (int i = 0; i < 100; ++i) greek += "\xCE\x91";
    CHECK_EQ(ShortcutFileName("a" + greek, "PPSA01001").size(), std::size_t(119));
}

TEST(IcoFileHoldsEachImage) {
    const std::vector<launcher::IconImage> images{{256, {1, 2, 3}}, {16, {4, 5}}};
    const auto file = launcher::IcoFile(images);
    CHECK_EQ(file.size(), std::size_t(6 + 32 + 5));
    const auto at = [&](std::size_t i) { return static_cast<int>(static_cast<unsigned char>(file[i])); };
    CHECK_EQ(at(2), 1);
    CHECK_EQ(at(4), 2);
    CHECK_EQ(at(6), 0);  // 256
    CHECK_EQ(at(22), 16);
    CHECK_EQ(at(14), 3);   // the first one's size
    CHECK_EQ(at(18), 38);  // and place
    CHECK_EQ(at(34), 41);
    CHECK_EQ(at(38), 1);
    CHECK_EQ(at(41), 4);
}

TEST(DesktopEntryStartsTheGame) {
    const auto entry = launcher::GameDesktopEntry("Astral\nDrift", "/opt/my $games/100%/launcher", "PPSA01001", "/tmp/i.png");
    CHECK(entry.find("\nName=Astral Drift\n") != std::string::npos);
    CHECK(entry.find("\nExec=\"/opt/my \\\\$games/100%%/launcher\" --play PPSA01001\n") != std::string::npos);
    CHECK(entry.find("\nIcon=/tmp/i.png\n") != std::string::npos);
    // A path keeps its control characters, escaped.
    CHECK(launcher::GameDesktopEntry("A", "/a\tb/launcher", "PPSA01001", "/c\nd.png").find("\nExec=\"/a\\tb/launcher\" --play PPSA01001\nIcon=/c\\nd.png\n") != std::string::npos);
    // Known again from another folder, but not as another game's or program's.
    CHECK(launcher::DesktopEntryStarts(entry, "launcher", "PPSA01001"));
    CHECK(!launcher::DesktopEntryStarts(entry, "launcher", "PPSA01002"));
    CHECK(!launcher::DesktopEntryStarts(entry, "other", "PPSA01001"));
    CHECK(!launcher::DesktopEntryStarts("Exec=\"/usr/bin/echo\" \"/opt/launcher\" --play PPSA01001\n", "launcher", "PPSA01001"));
    CHECK(!launcher::DesktopEntryStarts("Exec=gamemoderun \"/opt/launcher\" --play PPSA01001\n", "launcher", "PPSA01001"));
    CHECK(launcher::DesktopEntryStarts(launcher::GameDesktopEntry("A", "/my \"own\"/launcher", "PPSA01001", "/i.png"), "launcher", "PPSA01001"));
    CHECK(launcher::DesktopEntryStarts(launcher::GameDesktopEntry("A", "/opt/my%$launcher", "PPSA01001", "/i.png"), "my%$launcher", "PPSA01001"));
    CHECK(!launcher::DesktopEntryStarts("Comment=/launcher\" --play PPSA01001\nExec=x\n", "launcher", "PPSA01001"));
}

#ifdef _WIN32
TEST(WindowsShortcutKeepsItsArguments) {
    fixture::TempDir temp;
    const auto link = temp.Path() / launcher::FromUtf8("\xCE\x91 game.lnk");
    wchar_t exe[1024];
    launcher::win::ExePath(exe, 1024);
    CHECK_EQ(launcher::win::WriteShortcut(link.c_str(), exe, L"--play PPSA01001", temp.Path().c_str(), exe), 0ul);
    CHECK(std::filesystem::is_regular_file(link));
    wchar_t program[1024], arguments[1024];
    CHECK_EQ(launcher::win::ReadShortcut(link.c_str(), program, arguments, 1024), 0ul);
    CHECK(std::wstring(arguments) == L"--play PPSA01001");
    CHECK(std::filesystem::path(program).filename() == std::filesystem::path(exe).filename());
    CHECK_EQ(launcher::win::WriteShortcut(link.c_str(), exe, L"--play PPSA01002", temp.Path().c_str(), exe), 0ul);
    CHECK_EQ(launcher::win::ReadShortcut(link.c_str(), program, arguments, 1024), 0ul);
    CHECK(std::wstring(arguments) == L"--play PPSA01002");
}
#endif
