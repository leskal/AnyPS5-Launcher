#pragma once

// Shortcuts that start a game through the launcher.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace app {

enum class ShortcutPlace { Desktop, Menu };  // Menu: the Start menu, or Linux's applications menu

// Makes (or replaces) a shortcut to the game with its name and icon, which runs this
// launcher with "--play <serial>". The icon file is kept in iconFolder. A shortcut of the
// same name to something else is left alone: this one then gets the title ID in its name.
// Returns the shortcut's path; throws when it can't be made.
std::filesystem::path CreateGameShortcut(ShortcutPlace place, const std::string& serial, const std::string& name, const std::vector<std::uint8_t>& iconPng,
                                         const std::filesystem::path& iconFolder);

}  // namespace app
