#include "app/Fonts.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#include "core/Utf8.hpp"

namespace app {

using namespace launcher;

ImFont* PlatformFont = nullptr;

void LoadPlatformFont(ImGuiIO& io) {
    const char* base = SDL_GetBasePath();
    if (base == nullptr) return;
    const auto folder = FromUtf8(base) / "fonts";
    std::error_code error;
    if (!std::filesystem::is_directory(folder, error)) return;
    std::vector<std::filesystem::path> found;
    for (const auto& item : std::filesystem::directory_iterator(folder, error)) {
        auto name = ToUtf8(item.path().filename());
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name.find("phatboy") == std::string::npos) continue;
        if (!name.ends_with(".otf") && !name.ends_with(".ttf")) continue;
        found.push_back(item.path());
    }
    if (found.empty()) return;
    // The plain weight: a name that says "regular", else the shortest name.
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        auto rank = [](const std::filesystem::path& path) {
            auto name = ToUtf8(path.filename());
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const bool styled = name.find("italic") != std::string::npos || name.find("oblique") != std::string::npos;
            return std::pair{(name.find("regular") != std::string::npos ? 0 : 1) + (styled ? 2 : 0), name.size()};
        };
        return rank(a) < rank(b);
    });
    ImFontConfig config;
    PlatformFont = io.Fonts->AddFontFromFileTTF(ToUtf8(found.front()).c_str(), 17.0f, &config);
}

#ifndef _WIN32
// The desktop's sans-serif font, as fontconfig picks it; empty without fontconfig.
static std::string FontconfigSans() {
    FILE* pipe = popen("fc-match -f '%{file}' 'sans-serif:lang=el' 2>/dev/null", "r");
    if (pipe == nullptr) return {};
    std::string path;
    char buffer[512];
    while (const auto read = std::fread(buffer, 1, sizeof(buffer), pipe)) path.append(buffer, read);
    pclose(pipe);
    const auto extension = path.size() > 4 ? path.substr(path.size() - 4) : std::string();
    if (extension != ".ttf" && extension != ".otf" && extension != ".ttc" && extension != ".TTF") return {};
    return path;
}
#endif

ImFont* MonoFont = nullptr;

void LoadMonoFont(ImGuiIO& io) { MonoFont = AddMonoFont(io); }

ImFont* AddMonoFont(ImGuiIO& io) {
    std::vector<std::string> candidates;
#ifdef _WIN32
    std::string fonts = "C:\\Windows\\Fonts\\";
    if (const char* windows = SDL_getenv("WINDIR")) fonts = std::string(windows) + "\\Fonts\\";
    for (const char* name : {"CascadiaMono.ttf", "consola.ttf", "cour.ttf"}) candidates.push_back(fonts + name);
#else
    if (FILE* pipe = popen("fc-match -f '%{file}' 'monospace' 2>/dev/null", "r")) {
        std::string path;
        char buffer[512];
        while (const auto read = std::fread(buffer, 1, sizeof(buffer), pipe)) path.append(buffer, read);
        pclose(pipe);
        if (path.ends_with(".ttf") || path.ends_with(".otf")) candidates.push_back(path);
    }
    for (const char* path : {"/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf", "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
                             "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf"}) {
        candidates.push_back(path);
    }
#endif
    for (const auto& path : candidates) {
        if (!std::filesystem::is_regular_file(FromUtf8(path))) continue;
        ImFontConfig config;
        if (auto* font = io.Fonts->AddFontFromFileTTF(path.c_str(), 15.0f, &config)) return font;
    }
    return nullptr;
}

void LoadFonts(ImGuiIO& io) {
    // The first font found is the main one; the others fill in the scripts it lacks.
    std::vector<std::string> candidates;
#ifdef _WIN32
    std::string fonts = "C:\\Windows\\Fonts\\";
    if (const char* windows = SDL_getenv("WINDIR")) fonts = std::string(windows) + "\\Fonts\\";
    for (const char* name : {"segoeui.ttf", "YuGothM.ttc", "msyh.ttc", "malgun.ttf", "seguisym.ttf"}) candidates.push_back(fonts + name);
#else
    // Where Debian and Ubuntu, Fedora and Arch keep DejaVu and Noto, after fontconfig's choice.
    bool haveMain = false;
    if (auto sans = FontconfigSans(); !sans.empty()) {
        candidates.push_back(std::move(sans));
        haveMain = true;
    }
    for (const char* path : {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                             "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/google-noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf"}) {
        if (!haveMain && std::filesystem::is_regular_file(path)) {
            candidates.push_back(path);
            haveMain = true;
        }
    }
    for (const char* path : {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"}) {
        if (std::filesystem::is_regular_file(path)) {
            candidates.push_back(path);
            break;
        }
    }
#endif
    bool loaded = false;
    for (const auto& path : candidates) {
        if (!std::filesystem::is_regular_file(FromUtf8(path))) continue;
        ImFontConfig config;
        config.MergeMode = loaded;
        if (io.Fonts->AddFontFromFileTTF(path.c_str(), 17.0f, &config) != nullptr) loaded = true;
    }
    if (!loaded) io.Fonts->AddFontDefault();
}

}  // namespace app
