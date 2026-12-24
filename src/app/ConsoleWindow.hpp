#pragma once

#include <algorithm>
#include <optional>
#include <vector>

#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include "app/Fonts.hpp"
#include "app/Platform.hpp"
#include "app/Ui.hpp"
#include "core/Settings.hpp"

namespace app {

// The console's own window: an ordinary one, so it can sit beside the game or on another
// screen, and stays when the launcher is minimized. It has its own ImGui context and
// renderer: Begin() switches to them, End() back.
class ConsoleWindow {
public:
    ConsoleWindow() = default;
    ~ConsoleWindow() { Close(); }

    ConsoleWindow(const ConsoleWindow&) = delete;
    ConsoleWindow& operator=(const ConsoleWindow&) = delete;

    // saved: where it was last time. front: it takes the focus.
    bool Open(const char* title, const std::optional<SavedWindow>& saved, float scale, bool dark, bool front) {
        window_ = SDL_CreateWindow(title, 1, 1, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (window_ != nullptr) renderer_ = SDL_CreateRenderer(window_, nullptr);
        if (renderer_ == nullptr) {
            Close();
            return false;
        }
        SetLauncherIcon(window_);
        SDL_SetWindowMinimumSize(window_, static_cast<int>(480 * scale), static_cast<int>(260 * scale));
        std::vector<ScreenArea> screens;
        int count = 0;
        if (SDL_DisplayID* displays = SDL_GetDisplays(&count)) {
            for (int i = 0; i < count; ++i) {
                SDL_Rect area{};
                if (SDL_GetDisplayUsableBounds(displays[i], &area)) screens.push_back({area.x, area.y, area.w, area.h});
            }
            SDL_free(displays);
        }
        placement_ = PlaceWindow(saved, screens, static_cast<int>(960 * scale), static_cast<int>(560 * scale));
        SDL_SetWindowSize(window_, placement_.width, placement_.height);
        SDL_SetWindowPosition(window_, placement_.x, placement_.y);
        if (placement_.maximized) SDL_MaximizeWindow(window_);
        // The trophy card keeps windows from taking the focus when shown.
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, front ? "1" : "0");
        SDL_ShowWindow(window_);
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");

        auto* previous = ImGui::GetCurrentContext();
        context_ = ImGui::CreateContext();
        ImGui::SetCurrentContext(context_);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;  // the pads play the game
        scale_ = scale;
        Style(dark);
        LoadFonts(io);
        mono_ = AddMonoFont(io);
        ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
        ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);
        ImGui_ImplSDLRenderer3_Init(renderer_);
        ImGui::SetCurrentContext(previous);
        return true;
    }

    void SetTheme(bool dark) {
        auto* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context_);
        Style(dark);
        ImGui::SetCurrentContext(previous);
    }

    // An event for this window: given to its ImGui context; true when it was.
    bool Take(const SDL_Event& event) {
        if (SDL_GetWindowFromEvent(&event) != window_) return false;
        if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) closeAsked_ = true;
        if (event.type == SDL_EVENT_WINDOW_MOVED || event.type == SDL_EVENT_WINDOW_RESIZED) NotePlace();
        auto* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context_);
        ImGui_ImplSDL3_ProcessEvent(&event);
        ImGui::SetCurrentContext(previous);
        return true;
    }

    bool CloseAsked() const { return closeAsked_; }
    bool Minimized() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0; }
    ImFont* Mono() const { return mono_; }

    // A mouse button held in it: ImGui scrolls on its own then, with no new events.
    bool Held() const {
        auto* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context_);
        const bool held = ImGui::IsAnyMouseDown();
        ImGui::SetCurrentContext(previous);
        return held;
    }

    // Its place and size while neither maximized nor minimized, and whether it is maximized.
    SavedWindow Placement() const {
        auto placement = placement_;
        placement.maximized = (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) != 0;
        return placement;
    }

    void Begin() {
        previous_ = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context_);
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
    }

    void End() {
        ImGui::Render();
        SDL_SetRenderScale(renderer_, ImGui::GetIO().DisplayFramebufferScale.x, ImGui::GetIO().DisplayFramebufferScale.y);
        SDL_SetRenderDrawColorFloat(renderer_, WindowColor.x, WindowColor.y, WindowColor.z, 1.0f);
        SDL_RenderClear(renderer_);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
        SDL_RenderPresent(renderer_);
        ImGui::SetCurrentContext(previous_);
    }

private:
    void Style(bool dark) {
        auto& style = ImGui::GetStyle();
        style = ImGuiStyle();
        ApplyTheme(style, dark);
        style.ScaleAllSizes(scale_);
        style.FontScaleDpi = scale_;
        style.FontSizeBase = 17.0f;
        style.WindowRounding = 0.0f;
    }

    void NotePlace() {
        if (SDL_GetWindowFlags(window_) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN)) return;
        SDL_GetWindowPosition(window_, &placement_.x, &placement_.y);
        SDL_GetWindowSize(window_, &placement_.width, &placement_.height);
    }

    void Close() {
        if (context_ != nullptr) {
            auto* previous = ImGui::GetCurrentContext();
            ImGui::SetCurrentContext(context_);
            ImGui_ImplSDLRenderer3_Shutdown();
            ImGui_ImplSDL3_Shutdown();
            ImGui::DestroyContext(context_);
            ImGui::SetCurrentContext(previous);
            context_ = nullptr;
        }
        if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
        if (window_ != nullptr) SDL_DestroyWindow(window_);
        renderer_ = nullptr;
        window_ = nullptr;
    }

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    ImGuiContext* context_ = nullptr;
    ImGuiContext* previous_ = nullptr;
    ImFont* mono_ = nullptr;
    SavedWindow placement_;
    float scale_ = 1.0f;
    bool closeAsked_ = false;
};

}  // namespace app
