#pragma once

// Files, folders and the desktop: what differs between Windows and Linux.

#include <filesystem>
#include <span>
#include <string>

#include <SDL3/SDL.h>

namespace app {

bool PathExists(const std::filesystem::path& path);

std::string FileName(const std::filesystem::path& path);

// Opens a folder in the file manager, making it first if needed.
void OpenFolder(const std::filesystem::path& folder);

// Opens a file with its program (a log in the text editor, a picture in the viewer).
void OpenPath(const std::filesystem::path& file);

// Deletes a file or folder: to the Recycle Bin on Windows, for good elsewhere.
void MoveToBin(const std::filesystem::path& path);

std::string SystemDescription();

// The launcher's icon, assets/icon.png, as built in.
std::span<const unsigned char> LauncherIcon();

// The launcher's icon on a window: the taskbar and title bar show it (the Windows exe
// carries it as well, for Explorer).
void SetLauncherIcon(SDL_Window* window);

#ifndef _WIN32
// Linux: a desktop entry for this user, so the launcher is in the applications menu and
// anyps5:// links open it. Rewritten only when the launcher has moved.
void RegisterLinuxDesktopEntry(const std::filesystem::path& exe);
#endif

}  // namespace app
