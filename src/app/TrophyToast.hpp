#pragma once

#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include "app/Ui.hpp"

#ifdef _WIN32
#include "core/WinShim.hpp"
#endif

namespace app {

using namespace launcher;

// One "trophy earned" card.
struct ToastItem {
    TrophyGrade grade = TrophyGrade::Bronze;
    std::string name;
    std::string detail;
    std::string game;
    std::vector<std::uint8_t> icon;
};

// A small always-on-top window that shows earned trophies over the game, one at a
// time, without taking the keyboard or the mouse from it. It has its own ImGui
// context and renderer; Frame() switches to them and back.
class TrophyToast {
public:
    explicit TrophyToast(float scale) : scale_(scale) {}

    ~TrophyToast() { Close(); }

    TrophyToast(const TrophyToast&) = delete;
    TrophyToast& operator=(const TrophyToast&) = delete;

    // area: the game's window, or empty for the primary display. position and animation
    // as in the settings (trophyPosition, trophyAnimation).
    void Push(ToastItem item, std::optional<SDL_Rect> area, bool sound, const std::string& position, const std::string& animation) {
        queue_.push_back(std::move(item));
        area_ = area;
        position_ = position;
        animation_ = animation;
        if (queue_.size() == 1) shownAt_ = 0;
        if (sound) Chime();
    }

    // A card is showing or waiting to: it slides and fades, so it wants every frame.
    bool Busy() const { return !queue_.empty() || visible_; }

    void Frame() {
        if (queue_.empty()) {
            if (window_ != nullptr && visible_) {
                SDL_HideWindow(window_);
                visible_ = false;
            }
            return;
        }
        if (!Open()) {
            queue_.clear();
            return;
        }
        const Uint64 now = SDL_GetTicks();
        if (shownAt_ == 0) {
            shownAt_ = now;
            icons_->Clear();
        }
        const float elapsed = static_cast<float>(now - shownAt_) / 1000.0f;
        if (elapsed > Duration) {
            queue_.pop_front();
            shownAt_ = 0;
            return;
        }
        // Coming in, staying, going: slid in from the nearest edge, faded, or just shown.
        const float in = std::clamp(elapsed / Slide, 0.0f, 1.0f);
        const float out = std::clamp((Duration - elapsed) / Slide, 0.0f, 1.0f);
        const float shown = animation_ == "none" ? 1.0f : 1.0f - std::pow(1.0f - std::min(in, out), 3.0f);
        const bool slide = animation_ == "slide";
        const bool bottom = position_.rfind("bottom", 0) == 0;

        SDL_Rect area{};
        if (area_) {
            area = *area_;
        } else if (!SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &area)) {
            area = SDL_Rect{0, 0, 1280, 720};
        }
        const int width = static_cast<int>(CardWidth * scale_);
        const int height = static_cast<int>(CardHeight * scale_);
        const int margin = static_cast<int>(28 * scale_);
        const bool left = position_.ends_with("left");
        const bool right = position_.ends_with("right");
        const int x = left ? area.x + margin : right ? area.x + area.w - width - margin : area.x + (area.w - width) / 2;
        int y = bottom ? area.y + area.h - height - margin : area.y + margin;
        const int away = slide ? static_cast<int>((1.0f - shown) * static_cast<float>(height + margin)) : 0;
        y += bottom ? away : -away;
        SDL_SetWindowSize(window_, width, height);
        SDL_SetWindowPosition(window_, x, y);
        if (!visible_) {
            SDL_ShowWindow(window_);
            visible_ = true;
        }
        Draw(queue_.front(), elapsed, animation_ == "fade" ? shown : 1.0f);
    }

private:
    static constexpr float Duration = 6.0f;
    static constexpr float Slide = 0.35f;
    static constexpr float CardWidth = 420.0f;
    static constexpr float CardHeight = 74.0f;
    static constexpr float CardRounding = 16.0f;

    bool Open() {
        if (window_ != nullptr) return true;
        if (failed_) return false;
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
        // A see-through window, so the card's round corners show the game behind them;
        // where the system can't, a plain one (with Windows' own round corners).
        const auto flags = SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP | SDL_WINDOW_UTILITY | SDL_WINDOW_NOT_FOCUSABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
        const int width = static_cast<int>(CardWidth * scale_);
        const int height = static_cast<int>(CardHeight * scale_);
        window_ = SDL_CreateWindow("Trophy", width, height, flags | SDL_WINDOW_TRANSPARENT);
        transparent_ = window_ != nullptr;
        if (window_ == nullptr) window_ = SDL_CreateWindow("Trophy", width, height, flags);
        if (window_ != nullptr) renderer_ = SDL_CreateRenderer(window_, nullptr);
        if (renderer_ != nullptr) SDL_SetRenderTextureAddressMode(renderer_, SDL_TEXTURE_ADDRESS_CLAMP, SDL_TEXTURE_ADDRESS_CLAMP);
        if (window_ == nullptr || renderer_ == nullptr) {
            failed_ = true;
            Close();
            return false;
        }
#ifdef _WIN32
        if (!transparent_) win::RoundWindowCorners(SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
#endif
        icons_ = std::make_unique<IconCache>(renderer_);
        auto* previous = ImGui::GetCurrentContext();
        context_ = ImGui::CreateContext();
        ImGui::SetCurrentContext(context_);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
        auto& style = ImGui::GetStyle();
        style.WindowPadding = ImVec2(0, 0);
        style.WindowBorderSize = 0;
        style.WindowRounding = 0;
        style.FontScaleDpi = scale_;
        style.Colors[ImGuiCol_Text] = ImVec4(0.95f, 0.96f, 0.98f, 1.0f);
        LoadFonts(io);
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
        if (canvas_ != nullptr) SDL_DestroyTexture(canvas_);
        canvas_ = nullptr;
        if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
        if (window_ != nullptr) SDL_DestroyWindow(window_);
        renderer_ = nullptr;
        window_ = nullptr;
        visible_ = false;
        if (audio_ != nullptr) SDL_DestroyAudioStream(audio_);
        audio_ = nullptr;
    }

    // opacity: 0 to 1, for fading in and out.
    void Draw(const ToastItem& item, float elapsed, float opacity) {
        auto* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context_);
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->Pos);
        ImGui::SetNextWindowSize(viewport->Size);
        ImGui::Begin("toast", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings);
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = viewport->Pos;
        const ImVec2 size = viewport->Size;
        const float pad = 12.0f * scale_;
        // The card: dark, a shade lighter at the top, with a fine light edge.
        const float rounding = transparent_ ? CardRounding * scale_ : 0.0f;
        const ImVec2 end(at.x + size.x, at.y + size.y);
        draw->AddRectFilled(at, end, IM_COL32(30, 32, 38, 250), rounding);
        draw->AddRectFilledMultiColor(ImVec2(at.x + rounding * 0.5f, at.y + 1.0f), ImVec2(end.x - rounding * 0.5f, at.y + size.y * 0.5f),
                                      IM_COL32(255, 255, 255, 14), IM_COL32(255, 255, 255, 14), IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0));
        draw->AddRect(ImVec2(at.x + 0.5f, at.y + 0.5f), ImVec2(end.x - 0.5f, end.y - 0.5f), IM_COL32(255, 255, 255, 34), rounding, 0, 1.0f * scale_);
        (void)elapsed;

        // The trophy's picture (or its grade's cup).
        const float icon = size.y - pad * 2;
        const ImVec2 iconAt(at.x + pad, at.y + pad);
        if (auto* texture = icons_->Get(std::filesystem::path("toast"), item.icon)) {
            draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), iconAt, ImVec2(iconAt.x + icon, iconAt.y + icon), ImVec2(0, 0),
                                  ImVec2(1, 1), IM_COL32_WHITE, 9.0f * scale_);
        } else {
            draw->AddRectFilled(iconAt, ImVec2(iconAt.x + icon, iconAt.y + icon), IM_COL32(48, 52, 62, 255), 9.0f * scale_);
            ImGui::SetCursorScreenPos(ImVec2(iconAt.x + icon * 0.2f, iconAt.y + icon * 0.2f));
            TrophyIcon(item.grade, icon * 0.6f);
        }

        // Its grade's cup and name, then what it was for.
        const float textX = iconAt.x + icon + pad;
        const float textWidth = end.x - pad * 1.5f - textX;
        const float titleSize = ImGui::GetStyle().FontSizeBase * 1.2f;
        const float lineGap = 3.0f * scale_;
        const float textHeight = titleSize * scale_ + lineGap + ImGui::GetFontSize();
        const float top = at.y + (size.y - textHeight) * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(textX, top + (titleSize * scale_ - ImGui::GetFontSize()) * 0.5f));
        const float cup = ImGui::GetFontSize();
        TrophyIcon(item.grade, cup);
        ImGui::SetCursorScreenPos(ImVec2(textX + cup + 6.0f * scale_, top));
        ImGui::PushFont(nullptr, titleSize);
        ImGui::TextUnformatted(Elide(item.name.empty() ? std::string(T("A trophy")) : item.name, textWidth - cup - 6.0f * scale_).c_str());
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(textX, top + titleSize * scale_ + lineGap));
        ImGui::TextColored(ImVec4(0.66f, 0.68f, 0.74f, 1.0f), "%s", Elide(item.detail.empty() ? item.game : item.detail, textWidth).c_str());
        ImGui::End();
        ImGui::Render();
        SDL_SetRenderScale(renderer_, ImGui::GetIO().DisplayFramebufferScale.x, ImGui::GetIO().DisplayFramebufferScale.y);
        // Outside the card, nothing: the game shows through the round corners. Fading: the
        // card is drawn once into a picture that is then put on the window see-through
        // (or, on a window that can't be see-through, the whole window is).
        int pixelsWide = 0;
        int pixelsTall = 0;
        SDL_GetWindowSizeInPixels(window_, &pixelsWide, &pixelsTall);
        const bool fading = opacity < 0.999f && transparent_;
        if (fading && (canvas_ == nullptr || canvasWide_ != pixelsWide || canvasTall_ != pixelsTall)) {
            if (canvas_ != nullptr) SDL_DestroyTexture(canvas_);
            canvas_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, pixelsWide, pixelsTall);
            canvasWide_ = pixelsWide;
            canvasTall_ = pixelsTall;
            if (canvas_ != nullptr) SDL_SetTextureBlendMode(canvas_, SDL_BLENDMODE_BLEND);
        }
        const bool throughCanvas = fading && canvas_ != nullptr;
        if (!transparent_) SDL_SetWindowOpacity(window_, opacity);
        if (throughCanvas) SDL_SetRenderTarget(renderer_, canvas_);
        if (transparent_) SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 0);
        else SDL_SetRenderDrawColor(renderer_, 30, 32, 38, 255);
        SDL_RenderClear(renderer_);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
        if (throughCanvas) {
            SDL_SetRenderTarget(renderer_, nullptr);
            SDL_SetRenderScale(renderer_, 1.0f, 1.0f);
            SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 0);
            SDL_RenderClear(renderer_);
            SDL_SetTextureAlphaModFloat(canvas_, opacity);
            SDL_RenderTexture(renderer_, canvas_, nullptr, nullptr);
        }
        SDL_RenderPresent(renderer_);
        ImGui::SetCurrentContext(previous);
    }

    // Two short bell-like notes.
    void Chime() {
        if (audio_ == nullptr) {
            if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) return;
            const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, 48000};
            audio_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
            if (audio_ == nullptr) return;
            SDL_ResumeAudioStreamDevice(audio_);
        }
        constexpr int Rate = 48000;
        std::vector<float> samples(static_cast<std::size_t>(Rate * 0.75));
        const auto note = [&](float start, float frequency, float level) {
            const auto first = static_cast<std::size_t>(start * Rate);
            for (std::size_t i = first; i < samples.size(); ++i) {
                const float t = static_cast<float>(i - first) / Rate;
                const float envelope = std::min(1.0f, t * 200.0f) * std::exp(-t * 6.0f);
                samples[i] += level * envelope * (std::sin(6.2831853f * frequency * t) + 0.3f * std::sin(6.2831853f * frequency * 2.0f * t));
            }
        };
        note(0.0f, 987.77f, 0.10f);   // B5
        note(0.12f, 1318.5f, 0.10f);  // E6
        SDL_PutAudioStreamData(audio_, samples.data(), static_cast<int>(samples.size() * sizeof(float)));
    }

    float scale_;
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    ImGuiContext* context_ = nullptr;
    std::unique_ptr<IconCache> icons_;
    SDL_AudioStream* audio_ = nullptr;
    std::deque<ToastItem> queue_;
    std::optional<SDL_Rect> area_;
    Uint64 shownAt_ = 0;
    bool visible_ = false;
    bool failed_ = false;
    bool transparent_ = false;  // the window shows what is behind it outside the card
    std::string position_ = "top-center";
    std::string animation_ = "slide";
    SDL_Texture* canvas_ = nullptr;  // the card, drawn once, while it fades
    int canvasWide_ = 0;
    int canvasTall_ = 0;
};

}  // namespace app
