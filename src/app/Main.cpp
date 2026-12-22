// Start-up and the main loop: one launcher per folder, the window and renderer, and
// LauncherApp's frames. The window's own code is in LauncherApp.hpp and the files it names.

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iterator>
#include <deque>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include "app/LauncherApp.hpp"

using namespace app;

namespace {

// The window draws only while something changes. A second after the last event it
// waits for the next one (input, or a background task finishing), waking this often
// anyway for what is checked on a clock: links handed over, trophies, the game's exit.
constexpr Uint64 BusyAfterInput = 1000;
constexpr Sint32 IdleWait = 250;

// A mouse button or a pad's button held, or a widget being dragged: ImGui repeats
// and scrolls on its own then, with no new events.
bool InputHeld() {
    const ImGuiIO& io = ImGui::GetIO();
    for (const bool down : io.MouseDown) {
        if (down) return true;
    }
    if (ImGui::IsAnyItemActive()) return true;
    for (int key = ImGuiKey_GamepadStart; key <= ImGuiKey_GamepadRStickDown; ++key) {
        if (ImGui::IsKeyDown(static_cast<ImGuiKey>(key))) return true;
    }
    return false;
}

}

int main(int argc, char** argv) {
    const std::vector<std::string> arguments(argv, argv + argc);
    const auto request = launcher::ParseArguments(arguments);
#ifdef _WIN32
    {
        // One launcher per folder: a second one (from a link) hands its request over and leaves.
        const char* base = SDL_GetBasePath();
        const std::string folder = base != nullptr ? base : "";
        const auto name = L"AnyPS5Launcher-" + std::to_wstring(std::hash<std::string>{}(folder));
        // Started by a self-update: the old launcher is still closing, so wait for it
        // rather than handing over to it and leaving with nothing running.
        const bool updated = std::find(arguments.begin(), arguments.end(), "--updated") != arguments.end();
        if (!launcher::win::FirstInstance(name.c_str(), updated ? 20000 : 0)) {
            if (request) {
                std::ofstream(launcher::FromUtf8(folder) / "anyps5-launcher.request", std::ios::binary | std::ios::trunc) << launcher::FormatRequest(*request);
            }
            launcher::win::ShowWindowTitled(L"AnyPS5 Launcher");
            return 0;
        }
    }
#else
    {
        // One launcher per folder: a lock on a file beside it, held while it runs. A second
        // one (from a link) hands its request over and leaves; after a self-update the new
        // one waits for the old one to close.
        const char* base = SDL_GetBasePath();
        const std::string folder = base != nullptr ? base : "";
        static int lock = -1;
        lock = open((folder + "anyps5-launcher.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (lock >= 0) {
            const bool updated = std::find(arguments.begin(), arguments.end(), "--updated") != arguments.end();
            bool first = flock(lock, LOCK_EX | LOCK_NB) == 0;
            for (int waited = 0; !first && updated && waited < 200; ++waited) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                first = flock(lock, LOCK_EX | LOCK_NB) == 0;
            }
            if (!first) {
                // A request, or a line the running launcher only takes as "come to the front".
                std::ofstream(launcher::FromUtf8(folder) / "anyps5-launcher.request", std::ios::binary | std::ios::trunc)
                    << (request ? launcher::FormatRequest(*request) : std::string("show"));
                return 0;
            }
        }
    }
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, T("SDL_Init failed: %s"), SDL_GetError());
        return 1;
    }
    const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    SDL_Window* window = SDL_CreateWindow("AnyPS5 Launcher", static_cast<int>(1280 * scale), static_cast<int>(800 * scale),
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (window == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, T("SDL_CreateWindow failed: %s"), SDL_GetError());
        return 1;
    }
    SetLauncherIcon(window);
    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    if (renderer == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, T("SDL_CreateRenderer failed: %s"), SDL_GetError());
        return 1;
    }
    SDL_SetRenderVSync(renderer, 1);
    // Rounded pictures are drawn with an anti-aliased edge whose texture coordinates go
    // a hair past 0..1; the default (wrap there) would paint the opposite edge as a thin line.
    SDL_SetRenderTextureAddressMode(renderer, SDL_TEXTURE_ADDRESS_CLAMP, SDL_TEXTURE_ADDRESS_CLAMP);
    // Where the window opens: after an update, where the old one was; else where it was
    // when it last closed; on the first start, a size that fits the screen.
    const auto settingsFile = launcher::FromUtf8([] {
        const char* base = SDL_GetBasePath();
        return std::string(base != nullptr ? base : "");
    }()) / launcher::SettingsFileName;
    {
        std::optional<launcher::SavedWindow> wanted = launcher::LoadSettings(settingsFile).settings.window;
        if (const auto placement = launcher::ParseWindowArgument(arguments)) {
            wanted = launcher::SavedWindow{placement->x, placement->y, placement->width, placement->height, placement->maximized};
        }
        std::vector<launcher::ScreenArea> screens;
        int count = 0;
        if (SDL_DisplayID* displays = SDL_GetDisplays(&count)) {
            // The main screen first: the first start opens there.
            const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
            for (int pass = 0; pass < 2; ++pass) {
                for (int i = 0; i < count; ++i) {
                    if ((displays[i] == primary) != (pass == 0)) continue;
                    SDL_Rect area{};
                    if (SDL_GetDisplayUsableBounds(displays[i], &area)) screens.push_back({area.x, area.y, area.w, area.h});
                }
            }
            SDL_free(displays);
        }
        const auto placed = launcher::PlaceWindow(wanted, screens, static_cast<int>(1280 * scale), static_cast<int>(800 * scale));
        SDL_SetWindowSize(window, placed.width, placed.height);
        SDL_SetWindowPosition(window, placed.x, placed.y);
        if (placed.maximized) SDL_MaximizeWindow(window);
    }
    SDL_ShowWindow(window);
    // The window's place and size while it is neither maximized nor minimized: what is
    // saved when it closes, so a maximized window comes back to its own size when restored.
    launcher::SavedWindow normal;
    const auto noteNormal = [&] {
        if (SDL_GetWindowFlags(window) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN)) return;
        SDL_GetWindowPosition(window, &normal.x, &normal.y);
        SDL_GetWindowSize(window, &normal.width, &normal.height);
    };
    noteNormal();
    if (normal.width == 0) {
        SDL_GetWindowPosition(window, &normal.x, &normal.y);
        SDL_GetWindowSize(window, &normal.width, &normal.height);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = nullptr;
    ImGuiStyle& style = ImGui::GetStyle();
    ApplyTheme(style, WantDark("system"));
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    LoadFonts(io);
    LoadPlatformFont(io);  // the main window's atlas only; the trophy card doesn't show it
    LoadMonoFont(io);      // the log viewer's
    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    {
        LauncherApp app(window, renderer, scale);
        app.SetStartRequest(request);
        if (std::find(arguments.begin(), arguments.end(), "--updated") != arguments.end()) app.SetJustUpdated();
        bool done = false;
        Uint64 busyUntil = 0;
        while (!done) {
            const bool minimized = (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) != 0;
            if (!app.Animating() && (minimized || SDL_GetTicks() >= busyUntil) && !InputHeld()) {
                SDL_WaitEventTimeout(nullptr, IdleWait);
            }
            SDL_Event event;
            bool quietOnly = false;  // only presses on a pad while the game is in front: nothing here to redraw
            bool polled = false;
            while (SDL_PollEvent(&event)) {
                const bool quiet = app.QuietEvent(event);
                quietOnly = quiet && (quietOnly || !polled);
                polled = true;
                if (!quiet) busyUntil = SDL_GetTicks() + BusyAfterInput;
                if (app.TakeEvent(event)) continue;  // a key for the controls window, or the in-game overlay's
                ImGui_ImplSDL3_ProcessEvent(&event);
                if (event.type == SDL_EVENT_QUIT && app.CloseRequested()) done = true;
                if (event.type == SDL_EVENT_SYSTEM_THEME_CHANGED) app.ThemeChanged();
                if ((event.type == SDL_EVENT_WINDOW_MOVED || event.type == SDL_EVENT_WINDOW_RESIZED) && event.window.windowID == SDL_GetWindowID(window)) noteNormal();
                if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == SDL_GetWindowID(window) && app.CloseRequested()) done = true;
            }
            app.Tick();
            app.Update();
            if (app.QuitRequested()) done = true;
            if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) {
                if (app.Animating()) SDL_Delay(10);  // a trophy card over the game; else the wait above
                continue;
            }
            if (quietOnly && !app.Animating() && SDL_GetTicks() >= busyUntil && !InputHeld()) continue;
            ImGui_ImplSDLRenderer3_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            app.BeforeFrame();
            ImGui::NewFrame();
            app.Frame();
            ImGui::Render();
            SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
            SDL_SetRenderDrawColorFloat(renderer, WindowColor.x, WindowColor.y, WindowColor.z, 1.0f);
            SDL_RenderClear(renderer);
            ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
            SDL_RenderPresent(renderer);
        }
    }

    // Where the window was, for the next start.
    try {
        auto loaded = launcher::LoadSettings(settingsFile);
        // Only into a settings file there is: a first start closed before setting up stays a first start.
        if (loaded.existed && loaded.error.empty() && normal.width > 0 && normal.height > 0) {
            normal.maximized = (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0;
            loaded.settings.window = normal;
            launcher::SaveSettings(settingsFile, loaded.settings);
        }
    } catch (const std::exception&) {
    }

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
