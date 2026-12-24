#pragma once

#include <imgui.h>

namespace app {

// The font of the PS5/PS4 badge on game tiles, when one is beside the launcher:
// fonts\<anything with "phatboy" in its name>.otf or .ttf (Phatboy Slim by
// TracerTong Fontworks, which is not part of the launcher). nullptr: the badge
// uses the launcher's own font.
extern ImFont* PlatformFont;

// Adds the PS5/PS4 badge font, when there is one, to the atlas.
void LoadPlatformFont(ImGuiIO& io);

// The system's UI font, with fonts for the scripts it lacks merged in.
void LoadFonts(ImGuiIO& io);

// A monospaced font for the log viewer and the console (Consolas on Windows, the desktop's monospace
// font elsewhere). nullptr: logs use the launcher's own font.
extern ImFont* MonoFont;

// Adds MonoFont to the atlas, when the system has one.
void LoadMonoFont(ImGuiIO& io);

// The same font for another window's atlas (each window has its own).
ImFont* AddMonoFont(ImGuiIO& io);

}  // namespace app
