#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace launcher {

// One size of an icon, as a square PNG.
struct IconImage {
    int side = 0;  // 1 to 256
    std::vector<std::uint8_t> png;
};

// A Windows .ico file holding the images.
std::string IcoFile(std::span<const IconImage> images);

// A game's name as a file name on Windows and Linux: characters neither takes are left
// out, so are dots and spaces at the end; fallback when nothing is left.
std::string ShortcutFileName(std::string_view gameName, std::string_view fallback);

// True when a desktop entry starts this game with a program of this file name, wherever
// that is: a launcher that was moved still knows its old shortcuts.
bool DesktopEntryStarts(std::string_view entry, std::string_view exeName, std::string_view serial);

// A Linux desktop entry that runs exe with "--play <serial>".
std::string GameDesktopEntry(std::string_view gameName, const std::filesystem::path& exe, std::string_view serial, const std::filesystem::path& icon);

}
