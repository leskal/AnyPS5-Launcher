#include "app/Platform.hpp"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

#include <stb_image.h>

#include "core/I18n.hpp"
#include "core/Utf8.hpp"

#include "LauncherIcon.inc"

#ifdef _WIN32
#include "core/WinShim.hpp"
#endif

namespace app {

using namespace launcher;

bool PathExists(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::exists(std::filesystem::symlink_status(path, error));
}

std::string FileName(const std::filesystem::path& path) {
    return ToUtf8(path.filename());
}

void OpenFolder(const std::filesystem::path& folder) {
    std::error_code error;
    std::filesystem::create_directories(folder, error);
#ifdef _WIN32
    win::OpenFolder(folder.c_str());
#else
    SDL_OpenURL(("file://" + ToUtf8(std::filesystem::absolute(folder))).c_str());
#endif
}

// Opens a file with its program (a log in the text editor, a picture in the viewer).
void OpenPath(const std::filesystem::path& file) {
#ifdef _WIN32
    win::OpenFolder(file.c_str());
#else
    SDL_OpenURL(("file://" + ToUtf8(std::filesystem::absolute(file))).c_str());
#endif
}

// Deletes a file or folder: to the Recycle Bin on Windows, for good elsewhere.
void MoveToBin(const std::filesystem::path& path) {
#ifdef _WIN32
    if (const auto code = win::RecycleItem(path.c_str()); code != 0) throw std::runtime_error(T("couldn't move ") + ToUtf8(path) + T(" to the Recycle Bin (error ") + std::to_string(code) + ")");
#else
    std::filesystem::remove_all(path);
#endif
}

std::string SystemDescription() {
#ifdef _WIN32
    wchar_t version[256];
    win::WindowsVersion(version, 256);
    return ToUtf8(std::filesystem::path(version));
#else
    return SDL_GetPlatform();
#endif
}

// The launcher's icon on a window: the taskbar and title bar show it (the Windows exe
// carries it as well, for Explorer).
void SetLauncherIcon(SDL_Window* window) {
    int width = 0;
    int height = 0;
    int channels = 0;
    auto* pixels = stbi_load_from_memory(LauncherIconPng, static_cast<int>(sizeof(LauncherIconPng)), &width, &height, &channels, 4);
    if (pixels == nullptr) return;
    if (SDL_Surface* surface = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_RGBA32, pixels, width * 4)) {
        SDL_SetWindowIcon(window, surface);
        SDL_DestroySurface(surface);
    }
    stbi_image_free(pixels);
}

#ifndef _WIN32
// Linux: a desktop entry for this user, so the launcher is in the applications menu and
// anyps5:// links open it. Rewritten only when the launcher has moved.
void RegisterLinuxDesktopEntry(const std::filesystem::path& exe) {
    const char* data = SDL_getenv("XDG_DATA_HOME");
    const char* home = SDL_getenv("HOME");
    if ((data == nullptr || *data == '\0') && home == nullptr) return;
    const auto share = data != nullptr && *data != '\0' ? std::filesystem::path(data) : std::filesystem::path(home) / ".local" / "share";
    const auto folder = share / "applications";
    // The icon the applications menu shows, from the one built in.
    {
        const auto icons = share / "icons" / "hicolor" / "256x256" / "apps";
        const auto icon = icons / "anyps5-launcher.png";
        const std::string png(reinterpret_cast<const char*>(LauncherIconPng), sizeof(LauncherIconPng));
        std::error_code error;
        std::string old;
        if (std::filesystem::is_regular_file(icon, error)) {
            std::ifstream stream(icon, std::ios::binary);
            old.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        }
        if (old != png) {
            std::filesystem::create_directories(icons, error);
            std::ofstream stream(icon, std::ios::binary | std::ios::trunc);
            stream << png;
        }
    }
    std::string quoted = "\"";
    for (const char c : ToUtf8(exe)) {
        if (c == '"' || c == '`' || c == '$' || c == '\\') quoted += '\\';
        quoted += c;
    }
    quoted += "\"";
    const std::string entry = "[Desktop Entry]\nType=Application\nName=AnyPS5 Launcher\nComment=Play PS5 and PS4 games converted with AnyPS5\nExec=" + quoted +
                              " %u\nIcon=anyps5-launcher\nTerminal=false\nCategories=Game;\nMimeType=x-scheme-handler/anyps5;\n";
    const auto file = folder / "anyps5-launcher.desktop";
    std::error_code error;
    if (std::filesystem::is_regular_file(file, error)) {
        std::ifstream stream(file, std::ios::binary);
        const std::string old((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        if (old == entry) return;
    }
    std::filesystem::create_directories(folder, error);
    {
        std::ofstream stream(file, std::ios::binary | std::ios::trunc);
        stream << entry;
        if (!stream) return;
    }
    // Best effort: without xdg-utils the links just don't open the launcher.
    [[maybe_unused]] const int code = std::system("xdg-mime default anyps5-launcher.desktop x-scheme-handler/anyps5 >/dev/null 2>&1");
}
#endif

std::span<const unsigned char> LauncherIcon() {
    return LauncherIconPng;
}

}  // namespace app
