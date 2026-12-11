#pragma once

#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include "app/Fonts.hpp"
#include "app/IconCache.hpp"
#include "app/Ui.hpp"

#ifdef _WIN32
#include "core/WinShim.hpp"
#endif

namespace app {

// The in-game overlay's window: borderless, always on top, laid over the game's window,
// see-through where the system allows it. Unlike the trophy card it takes the keyboard
// and the pad while it is open, so the game doesn't act on the presses meant for it.
// It has its own ImGui context and renderer: Begin() switches to them, End() back.
class OverlayWindow {
public:
    OverlayWindow() = default;
    ~OverlayWindow() { Close(); }

    OverlayWindow(const OverlayWindow&) = delete;
    OverlayWindow& operator=(const OverlayWindow&) = delete;

    // area: the game's window, or empty for the primary display.
    bool Show(std::optional<SDL_Rect> area) {
        if (!Open()) return false;
        SDL_Rect place{};
        if (area) {
            place = *area;
        } else if (!SDL_GetDisplayBounds(SDL_GetPrimaryDisplay(), &place)) {
            place = SDL_Rect{0, 0, 1280, 720};
        }
        SDL_SetWindowSize(window_, place.w, place.h);
        SDL_SetWindowPosition(window_, place.x, place.y);
        // The trophy card keeps windows from taking the focus when shown; this one should.
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "1");
        SDL_ShowWindow(window_);
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
        // The game is in front: Windows lets another program come forward only this way.
        SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "1");
        SDL_RaiseWindow(window_);
        SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "0");
        auto* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context_);
        ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);  // every pad, as plugged in now
        ImGui::GetIO().ClearInputKeys();
        ImGui::SetCurrentContext(previous);
        visible_ = true;
        focused_ = false;
        lostFocus_ = false;
        frames_ = 0;
        return true;
    }

    void Hide() {
        if (window_ != nullptr && visible_) SDL_HideWindow(window_);
        visible_ = false;
    }

    bool Visible() const { return visible_; }
    bool Transparent() const { return transparent_; }
    IconCache& Icons() { return *icons_; }
    // Frames drawn since Show: the first few take no presses (the one that opened it may still be held).
    int Frames() const { return frames_; }

    // Once, when it had the focus and lost it (another window was clicked, Alt+Tab).
    bool LostFocus() {
        const bool lost = lostFocus_;
        lostFocus_ = false;
        return lost;
    }

    // Closing it with Alt+F4 or the like.
    bool CloseAsked() {
        const bool asked = closeAsked_;
        closeAsked_ = false;
        return asked;
    }

    // An event for this window: given to its ImGui context; true when it was.
    bool Take(const SDL_Event& event) {
        if (window_ == nullptr || SDL_GetWindowFromEvent(&event) != window_) return false;
        if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) focused_ = true;
        if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST && focused_ && visible_) lostFocus_ = true;
        if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) closeAsked_ = true;
        auto* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context_);
        ImGui_ImplSDL3_ProcessEvent(&event);
        ImGui::SetCurrentContext(previous);
        return true;
    }

    // Returns the scale: the window's height over 720 points, the height it is laid out for.
    float Begin() {
        int width = 0;
        int height = 0;
        SDL_GetWindowSize(window_, &width, &height);
        const float scale = std::max(0.6f, static_cast<float>(height) / 720.0f);
        previous_ = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context_);
        ImGui::GetStyle().FontScaleDpi = scale;
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        return scale;
    }

    void End() {
        ImGui::Render();
        SDL_SetRenderScale(renderer_, ImGui::GetIO().DisplayFramebufferScale.x, ImGui::GetIO().DisplayFramebufferScale.y);
        // See-through: only what was drawn covers the game. Otherwise the whole window is
        // dark and a little see-through as a whole.
        if (transparent_) SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 0);
        else SDL_SetRenderDrawColor(renderer_, 12, 13, 17, 255);
        SDL_RenderClear(renderer_);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
        SDL_RenderPresent(renderer_);
        ImGui::SetCurrentContext(previous_);
        ++frames_;
    }

private:
    bool Open() {
        if (window_ != nullptr) return true;
        if (failed_) return false;
        const auto flags = SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP | SDL_WINDOW_UTILITY | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
        window_ = SDL_CreateWindow("AnyPS5 overlay", 1280, 720, flags | SDL_WINDOW_TRANSPARENT);
        transparent_ = window_ != nullptr;
        if (window_ == nullptr) window_ = SDL_CreateWindow("AnyPS5 overlay", 1280, 720, flags);
        if (window_ != nullptr) renderer_ = SDL_CreateRenderer(window_, nullptr);
        if (renderer_ != nullptr) SDL_SetRenderTextureAddressMode(renderer_, SDL_TEXTURE_ADDRESS_CLAMP, SDL_TEXTURE_ADDRESS_CLAMP);
        if (window_ == nullptr || renderer_ == nullptr) {
            failed_ = true;
            Close();
            return false;
        }
        if (!transparent_) SDL_SetWindowOpacity(window_, 0.92f);
        icons_ = std::make_unique<IconCache>(renderer_);
        auto* previous = ImGui::GetCurrentContext();
        context_ = ImGui::CreateContext();
        ImGui::SetCurrentContext(context_);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        // Its own focus and keys: ImGui's navigation stays off.
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad);
        auto& style = ImGui::GetStyle();
        ApplyTheme(style, true);
        style.WindowPadding = ImVec2(0, 0);
        style.WindowBorderSize = 0;
        style.WindowRounding = 0;
        style.Colors[ImGuiCol_Text] = ImVec4(0.91f, 0.92f, 0.94f, 1.0f);
        LoadFonts(io);
        style.FontSizeBase = 17.0f;
        ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
        ImGui_ImplSDLRenderer3_Init(renderer_);
        ImGui::SetCurrentContext(previous);
        return true;
    }

    void Close() {
        if (context_ != nullptr) {
            auto* previous = ImGui::GetCurrentContext();
            ImGui::SetCurrentContext(context_);
            ImGui_ImplSDLRenderer3_Shutdown();
            ImGui_ImplSDL3_Shutdown();
            ImGui::DestroyContext(context_);
            ImGui::SetCurrentContext(previous == context_ ? nullptr : previous);
            context_ = nullptr;
        }
        icons_.reset();
        if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
        if (window_ != nullptr) SDL_DestroyWindow(window_);
        renderer_ = nullptr;
        window_ = nullptr;
        visible_ = false;
    }

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    ImGuiContext* context_ = nullptr;
    ImGuiContext* previous_ = nullptr;
    std::unique_ptr<IconCache> icons_;
    bool visible_ = false;
    bool failed_ = false;
    bool transparent_ = false;
    bool focused_ = false;
    bool lostFocus_ = false;
    bool closeAsked_ = false;
    int frames_ = 0;
};

}  // namespace app
