#include "app/Shortcuts.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <system_error>

#include <SDL3/SDL.h>

#include "app/IconCache.hpp"
#include "app/Platform.hpp"
#include "core/FileOps.hpp"
#include "core/I18n.hpp"
#include "core/Metadata.hpp"
#include "core/Shortcut.hpp"
#include "core/Utf8.hpp"

#ifdef _WIN32
#include "core/WinShim.hpp"
#endif

namespace app {

using namespace launcher;

namespace {

// The picture scaled to a square PNG; empty when it can't be read.
std::vector<std::uint8_t> SquarePng(std::span<const std::uint8_t> png, int side) {
    std::vector<std::uint8_t> out;
    auto picture = DecodePicture(png.data(), png.size(), side);
    if (picture.rgba.empty()) return out;
    SDL_Surface* full = SDL_CreateSurfaceFrom(picture.width, picture.height, SDL_PIXELFORMAT_RGBA32, picture.rgba.data(), picture.width * 4);
    if (full == nullptr) return out;
    if (SDL_Surface* scaled = SDL_ScaleSurface(full, side, side, SDL_SCALEMODE_LINEAR)) {
        if (SDL_IOStream* stream = SDL_IOFromDynamicMem()) {
            if (SDL_SavePNG_IO(scaled, stream, false)) {
                const auto size = SDL_GetIOSize(stream);
                const auto* data = static_cast<const std::uint8_t*>(SDL_GetPointerProperty(SDL_GetIOProperties(stream), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr));
                if (data != nullptr && size > 0) out.assign(data, data + size);
            }
            SDL_CloseIO(stream);
        }
        SDL_DestroySurface(scaled);
    }
    SDL_DestroySurface(full);
    return out;
}

std::filesystem::path WriteIcon(const std::string& serial, std::span<const std::uint8_t> iconPng, const std::filesystem::path& folder) {
    if (SquarePng(iconPng, 16).empty()) iconPng = LauncherIcon();  // no icon in the dump, or not a PNG
    std::filesystem::create_directories(folder);
#ifdef _WIN32
    std::vector<IconImage> images;
    for (const int side : {256, 128, 64, 48, 32, 16}) {
        if (auto png = SquarePng(iconPng, side); !png.empty()) images.push_back({side, std::move(png)});
    }
    const auto file = folder / FromUtf8(serial + ".ico");
    WriteFileAtomically(file, IcoFile(images));
#else
    const auto png = SquarePng(iconPng, 256);
    const auto file = folder / FromUtf8(serial + ".png");
    WriteFileAtomically(file, std::string_view(reinterpret_cast<const char*>(png.data()), png.size()));
#endif
    return file;
}

std::filesystem::path PlaceFolder(ShortcutPlace place) {
#ifdef _WIN32
    wchar_t path[1024];
    if (const auto code = win::ShortcutFolder(place == ShortcutPlace::Menu, path, 1024); code != 0) {
        throw std::runtime_error(T("Windows didn't say where that folder is (error ") + std::to_string(code) + ")");
    }
    return path;
#else
    if (place == ShortcutPlace::Desktop) {
        const char* desktop = SDL_GetUserFolder(SDL_FOLDER_DESKTOP);
        if (desktop == nullptr) throw std::runtime_error(T("there is no desktop folder"));
        return FromUtf8(desktop);
    }
    const char* data = SDL_getenv("XDG_DATA_HOME");
    if (data != nullptr && *data != '\0') return std::filesystem::path(data) / "applications";
    const char* home = SDL_getenv("HOME");
    if (home == nullptr) throw std::runtime_error(T("there is no home folder"));
    return std::filesystem::path(home) / ".local" / "share" / "applications";
#endif
}

// True when a shortcut to something else has this path. One a launcher of the same file
// name made for this game is ours, also when the launcher has moved since.
bool TakenByAnother(const std::filesystem::path& shortcut, const std::filesystem::path& exe, const std::string& serial) {
    if (!PathExists(shortcut)) return false;
#ifdef _WIN32
    wchar_t program[1024], arguments[1024];
    if (win::ReadShortcut(shortcut.c_str(), program, arguments, 1024) != 0) return true;
    const auto name = [](const std::filesystem::path& path) { return ToUtf8(path.filename()); };
    return SDL_strcasecmp(name(program).c_str(), name(exe).c_str()) != 0 || ToUtf8(std::filesystem::path(arguments)) != "--play " + serial;
#else
    std::ifstream stream(shortcut, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    return !DesktopEntryStarts(text, ToUtf8(exe.filename()), serial);
#endif
}

}  // namespace

std::filesystem::path CreateGameShortcut(ShortcutPlace place, const std::string& serial, const std::string& name, const std::vector<std::uint8_t>& iconPng,
                                         const std::filesystem::path& iconFolder) {
    if (!IsTitleId(serial)) throw std::runtime_error(T("this game has no title ID"));
#ifdef _WIN32
    wchar_t exePath[1024];
    win::ExePath(exePath, 1024);
    if (exePath[0] == 0) throw std::runtime_error(T("the launcher's own path is too long"));
    const std::filesystem::path exe(exePath);
#else
    const auto exe = std::filesystem::read_symlink("/proc/self/exe");
#endif
    const auto folder = PlaceFolder(place);
    const auto icon = WriteIcon(serial, iconPng, std::filesystem::absolute(iconFolder));
    const auto fileName = ShortcutFileName(name, serial);
#ifdef _WIN32
    constexpr const char* extension = ".lnk";
#else
    constexpr const char* extension = ".desktop";
#endif
    auto target = folder / FromUtf8(fileName + extension);
    if (TakenByAnother(target, exe, serial)) {
        target = folder / FromUtf8(fileName + " (" + serial + ")" + extension);
        if (TakenByAnother(target, exe, serial)) throw std::runtime_error(ToUtf8(target) + T(" is already there and isn't this game's shortcut"));
    }
#ifdef _WIN32
    const auto code = win::WriteShortcut(target.c_str(), exe.c_str(), FromUtf8("--play " + serial).c_str(), exe.parent_path().c_str(), icon.c_str());
    if (code != 0) throw std::runtime_error(T("Windows couldn't write ") + ToUtf8(target) + T(" (error ") + std::to_string(code) + ")");
#else
    std::filesystem::create_directories(folder);
    WriteFileAtomically(target, GameDesktopEntry(name, exe, serial, icon));
    if (place == ShortcutPlace::Desktop) {
        // Desktops only start an entry that may be run.
        std::error_code ignored;
        std::filesystem::permissions(target, std::filesystem::perms::owner_exec, std::filesystem::perm_options::add, ignored);
    }
#endif
    return target;
}

}  // namespace app
