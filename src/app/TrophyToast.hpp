#pragma once

#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include "app/Ui.hpp"
#include "core/Settings.hpp"
#include "core/TrophyChime.hpp"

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
    bool sample = false;  // Settings' own card: the next sample takes its place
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

    // area: the game's window, or empty for the primary display. settings: trophySound,
    // trophyPosition, trophyAnimation and trophyStyle.
    void Push(ToastItem item, std::optional<SDL_Rect> area, const Settings& settings) {
        if (item.sample) {
            if (!queue_.empty() && queue_.front().sample) shownAt_ = 0;
            std::erase_if(queue_, [](const ToastItem& queued) { return queued.sample; });
        }
        queue_.push_back(std::move(item));
        area_ = area;
        sound_ = settings.trophySound;
        position_ = settings.trophyPosition;
        animation_ = settings.trophyAnimation;
        style_ = settings.trophyStyle;
        if (queue_.size() == 1) shownAt_ = 0;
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
        if (shownAt_ == 0) {
            // Its sound starts with the card, also when it waited for the one before it.
            if (sound_) Chime(queue_.front().grade);
            shownAt_ = SDL_GetTicks();
            icons_->Clear();
        }
        const Uint64 now = SDL_GetTicks();
        const float elapsed = static_cast<float>(now - shownAt_) / 1000.0f;
        if (elapsed > Duration) {
            queue_.pop_front();
            shownAt_ = 0;
            return;
        }
        // Coming in, staying, going: slid in from the nearest edge, faded, or just shown.
        // The medal has its own way in.
        const float in = style_ == "medal" ? 1.0f : std::clamp(elapsed / Slide, 0.0f, 1.0f);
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
        // Glint and Medal draw around the card too: a larger see-through window, up to the
        // edge of the area on the card's side of it, in which the card itself slides.
        SDL_Rect room{};  // left, top, right and bottom of the card
        if (transparent_ && style_ != "classic") {
            const auto reach = [&](float wanted, int free) { return std::clamp(static_cast<int>(wanted * scale_), 0, std::max(0, free)); };
            const int besides = left || right ? area.w - width - margin : (area.w - width) / 2;
            room.x = left ? margin : reach(140.0f, besides);
            room.w = right ? margin : reach(140.0f, besides);
            room.y = bottom ? reach(100.0f, area.h - height - margin) : margin;
            room.h = bottom ? margin : reach(100.0f, area.h - height - margin);
        } else {
            y += bottom ? away : -away;
        }
        SDL_SetWindowSize(window_, width + room.x + room.w, height + room.y + room.h);
        SDL_SetWindowPosition(window_, x - room.x, y - room.y);
        if (!visible_) {
            SDL_ShowWindow(window_);
            visible_ = true;
        }
        const bool inside = transparent_ && style_ != "classic";
        const ImVec2 card(static_cast<float>(room.x), static_cast<float>(room.y + (inside ? (bottom ? away : -away) : 0)));
        Draw(queue_.front(), card, elapsed, animation_ == "fade" ? shown : 1.0f);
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
        void* handle = SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
        if (!transparent_) win::RoundWindowCorners(handle);
        win::LetMouseThrough(handle);
#else
        // A shape that is see-through everywhere: the mouse goes to what is behind the window.
        // SDL's renderer would cut the picture to that shape too, so it is taken back from
        // the window's properties once the system has it.
        if (transparent_) {
            if (auto* shape = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_ARGB8888)) {
                SDL_ClearSurface(shape, 0.0f, 0.0f, 0.0f, 0.0f);
                SDL_SetWindowShape(window_, shape);
                SDL_ClearProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_SHAPE_POINTER);
                SDL_DestroySurface(shape);
            }
        }
#endif
        icons_ = std::make_unique<IconCache>(renderer_);
        MakeGlow();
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
        if (glow_ != nullptr) SDL_DestroyTexture(glow_);
        glow_ = nullptr;
        if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
        if (window_ != nullptr) SDL_DestroyWindow(window_);
        renderer_ = nullptr;
        window_ = nullptr;
        visible_ = false;
        if (audio_ != nullptr) SDL_DestroyAudioStream(audio_);
        audio_ = nullptr;
    }

    // A grade's colours: the light, the metal itself and its shade.
    struct Metal {
        ImVec4 light;
        ImVec4 body;
        ImVec4 shade;
    };

    static Metal MetalOf(TrophyGrade grade) {
        const auto rgb = [](int r, int g, int b) { return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, 1.0f); };
        switch (grade) {
        case TrophyGrade::Platinum: return {rgb(238, 249, 255), rgb(143, 186, 238), rgb(66, 92, 164)};
        case TrophyGrade::Gold: return {rgb(255, 240, 176), rgb(232, 178, 63), rgb(140, 88, 14)};
        case TrophyGrade::Silver: return {rgb(255, 255, 255), rgb(180, 189, 202), rgb(92, 101, 116)};
        case TrophyGrade::Bronze: break;
        }
        return {rgb(255, 210, 166), rgb(201, 127, 74), rgb(110, 58, 26)};
    }

    static int Rank(TrophyGrade grade) {
        return grade == TrophyGrade::Platinum ? 3 : grade == TrophyGrade::Gold ? 2 : grade == TrophyGrade::Silver ? 1 : 0;
    }

    static ImU32 Tint(const ImVec4& color, float alpha) { return ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, std::clamp(alpha, 0.0f, 1.0f))); }
    static float EaseOut(float part) { return 1.0f - std::pow(1.0f - std::clamp(part, 0.0f, 1.0f), 3.0f); }

    // The same numbers for the same card every frame, so its sparks fly on instead of jumping.
    struct Dice {
        std::uint32_t state;
        float Next() {
            state = state * 1664525u + 1013904223u;
            return static_cast<float>(state >> 8) / 16777216.0f;
        }
    };

    void MakeGlow() {
        constexpr int Size = 64;
        auto* surface = SDL_CreateSurface(Size, Size, SDL_PIXELFORMAT_RGBA32);
        if (surface == nullptr) return;
        for (int y = 0; y < Size; ++y) {
            for (int x = 0; x < Size; ++x) {
                const float dx = (static_cast<float>(x) + 0.5f) / (Size / 2) - 1.0f;
                const float dy = (static_cast<float>(y) + 0.5f) / (Size / 2) - 1.0f;
                const float inside = std::clamp(1.0f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
                SDL_WriteSurfacePixelFloat(surface, x, y, 1.0f, 1.0f, 1.0f, inside * inside);
            }
        }
        glow_ = SDL_CreateTextureFromSurface(renderer_, surface);
        SDL_DestroySurface(surface);
        if (glow_ != nullptr) SDL_SetTextureBlendMode(glow_, SDL_BLENDMODE_BLEND);
    }

    static ImTextureID Id(SDL_Texture* texture) { return static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)); }

    void Glow(ImDrawList* draw, ImVec2 center, float radius, const ImVec4& color, float alpha) const {
        if (glow_ == nullptr || alpha < 0.01f) return;
        draw->AddImage(Id(glow_), ImVec2(center.x - radius, center.y - radius), ImVec2(center.x + radius, center.y + radius), ImVec2(0, 0), ImVec2(1, 1), Tint(color, alpha));
    }

    // The card's rectangle. Upright strips of it, cut to the round corners, for light on its face.
    struct Face {
        ImVec2 at;
        ImVec2 end;
        float rounding;

        float Inset(float x) const {
            const float into = std::max(at.x + rounding - x, x - (end.x - rounding));
            return into <= 0.0f ? 0.0f : rounding - std::sqrt(std::max(0.0f, rounding * rounding - into * into));
        }

        template <typename Strip>
        void Strips(float from, float to, float step, Strip&& strip) const {
            from = std::max(from, at.x + 1.0f);
            to = std::min(to, end.x - 1.0f);
            for (float x = from; x < to; x += step) {
                const float next = std::min(to, x + step);
                const float inset = std::max(Inset(x), Inset(next)) + 1.0f;
                strip(ImVec2(x, at.y + inset), ImVec2(next, end.y - inset));
            }
        }
    };

    // A glow on the card's face only.
    void GlowOn(ImDrawList* draw, const Face& face, ImVec2 center, float radius, const ImVec4& color, float alpha) const {
        if (glow_ == nullptr || alpha < 0.01f) return;
        const ImVec2 origin(center.x - radius, center.y - radius);
        face.Strips(origin.x, center.x + radius, 2.0f * scale_, [&](ImVec2 from, ImVec2 to) {
            draw->AddImage(Id(glow_), from, to, ImVec2((from.x - origin.x) / (2 * radius), (from.y - origin.y) / (2 * radius)),
                           ImVec2((to.x - origin.x) / (2 * radius), (to.y - origin.y) / (2 * radius)), Tint(color, alpha));
        });
    }

    // A slanted band of light on the card's face, brightest at x halfway down.
    void Gleam(ImDrawList* draw, const Face& face, float x, float width, const ImVec4& color, float alpha) const {
        const float slant = 0.35f;
        const float middle = (face.at.y + face.end.y) * 0.5f;
        const float lean = (face.end.y - face.at.y) * 0.5f * slant;
        face.Strips(x - width - lean, x + width + lean, 4.0f * scale_, [&](ImVec2 from, ImVec2 to) {
            const auto light = [&](float px, float py) { return Tint(color, alpha * std::max(0.0f, 1.0f - std::abs(px - x + (py - middle) * slant) / width)); };
            draw->AddRectFilledMultiColor(from, to, light(from.x, from.y), light(to.x, from.y), light(to.x, to.y), light(from.x, to.y));
        });
    }

    static void Star(ImDrawList* draw, ImVec2 at, float size, ImU32 color) {
        if (size < 0.3f) return;
        const float waist = size * 0.2f;
        draw->AddQuadFilled(ImVec2(at.x, at.y - size), ImVec2(at.x + waist, at.y), ImVec2(at.x, at.y + size), ImVec2(at.x - waist, at.y), color);
        draw->AddQuadFilled(ImVec2(at.x - size, at.y), ImVec2(at.x, at.y - waist), ImVec2(at.x + size, at.y), ImVec2(at.x, at.y + waist), color);
    }

    // Part of the card's edge, from one share of the way round it to another (0 is its top left).
    static void EdgePart(ImDrawList* draw, const Face& face, float from, float to, ImU32 color, float thickness) {
        draw->PathRect(ImVec2(face.at.x + 0.5f, face.at.y + 0.5f), ImVec2(face.end.x - 0.5f, face.end.y - 0.5f), face.rounding);
        std::vector<ImVec2> points(draw->_Path.begin(), draw->_Path.end());
        draw->PathClear();
        if (points.empty() || to <= from) return;
        points.push_back(points.front());
        const auto length = [](ImVec2 a, ImVec2 b) { return std::hypot(b.x - a.x, b.y - a.y); };
        float around = 0.0f;
        for (std::size_t i = 1; i < points.size(); ++i) around += length(points[i - 1], points[i]);
        from *= around;
        to *= around;
        float walked = 0.0f;
        // Twice round, for a part that goes over the start.
        for (std::size_t lap = 0; lap < 2; ++lap) {
            for (std::size_t i = 1; i < points.size(); ++i) {
                const ImVec2 a = points[i - 1];
                const ImVec2 b = points[i];
                const float step = length(a, b);
                if (step <= 0.0f) continue;
                const auto along = [&](float distance) { return ImVec2(a.x + (b.x - a.x) * (distance - walked) / step, a.y + (b.y - a.y) * (distance - walked) / step); };
                if (walked + step > from && walked < to) {
                    if (draw->_Path.empty()) draw->PathLineTo(along(std::max(from, walked)));
                    draw->PathLineTo(along(std::min(to, walked + step)));
                }
                walked += step;
            }
        }
        draw->PathStroke(color, 0, thickness);
    }

    // The card: dark, a shade lighter at the top, with a fine light edge.
    void DrawCard(ImDrawList* draw, const Face& face) const {
        const ImVec2 at = face.at;
        const ImVec2 end = face.end;
        const float rounding = face.rounding;
        draw->AddRectFilled(at, end, IM_COL32(30, 32, 38, 250), rounding);
        draw->AddRectFilledMultiColor(ImVec2(at.x + rounding * 0.5f, at.y + 1.0f), ImVec2(end.x - rounding * 0.5f, at.y + (end.y - at.y) * 0.5f),
                                      IM_COL32(255, 255, 255, 14), IM_COL32(255, 255, 255, 14), IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0));
        draw->AddRect(ImVec2(at.x + 0.5f, at.y + 0.5f), ImVec2(end.x - 0.5f, end.y - 0.5f), IM_COL32(255, 255, 255, 34), rounding, 0, 1.0f * scale_);
    }

    // The trophy's picture (or its grade's cup).
    void DrawPicture(ImDrawList* draw, const ToastItem& item, ImVec2 at, float size) {
        const ImVec2 end(at.x + size, at.y + size);
        if (auto* texture = icons_->Get(std::filesystem::path("toast"), item.icon)) {
            draw->AddImageRounded(Id(texture), at, end, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 9.0f * scale_);
        } else {
            draw->AddRectFilled(at, end, IM_COL32(48, 52, 62, 255), 9.0f * scale_);
            DrawTrophyCup(draw, ImVec2(at.x + size * 0.2f, at.y + size * 0.2f), item.grade, size * 0.6f);
        }
    }

    // Its grade's cup and name, then what it was for. card: the whole card's place.
    void DrawTexts(ImDrawList* draw, const ToastItem& item, ImVec2 card, float cupSize = 1.0f) const {
        const float pad = 12.0f * scale_;
        const float textX = card.x + CardHeight * scale_;
        const float textWidth = card.x + CardWidth * scale_ - pad * 1.5f - textX;
        const float titleSize = ImGui::GetStyle().FontSizeBase * 1.2f;
        const float lineGap = 3.0f * scale_;
        const float textHeight = titleSize * scale_ + lineGap + ImGui::GetFontSize();
        const float top = card.y + (CardHeight * scale_ - textHeight) * 0.5f;
        const float cup = ImGui::GetFontSize();
        const float drawn = cup * cupSize;
        DrawTrophyCup(draw, ImVec2(textX + (cup - drawn) * 0.5f, top + (titleSize * scale_ - drawn) * 0.5f), item.grade, drawn);
        ImGui::SetCursorScreenPos(ImVec2(textX + cup + 6.0f * scale_, top));
        ImGui::PushFont(nullptr, titleSize);
        ImGui::TextUnformatted(Elide(item.name.empty() ? std::string(T("A trophy")) : item.name, textWidth - cup - 6.0f * scale_).c_str());
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(textX, top + titleSize * scale_ + lineGap));
        ImGui::TextColored(ImVec4(0.66f, 0.68f, 0.74f, 1.0f), "%s", Elide(item.detail.empty() ? item.game : item.detail, textWidth).c_str());
    }

    void DrawClassic(ImDrawList* draw, const ToastItem& item, const Face& face) {
        const float pad = 12.0f * scale_;
        DrawCard(draw, face);
        DrawPicture(draw, item, ImVec2(face.at.x + pad, face.at.y + pad), face.end.y - face.at.y - pad * 2);
        DrawTexts(draw, item, face.at);
    }

    // The card's edge lights up in the trophy's colour, a gleam crosses it and the cup jumps.
    void DrawGlint(ImDrawList* draw, const ToastItem& item, const Face& face, float elapsed) {
        const auto metal = MetalOf(item.grade);
        const int rank = Rank(item.grade);
        const float s = scale_;
        const float t = elapsed - 0.3f;  // since the light comes on
        const float pad = 12.0f * s;
        const ImVec2 picture(face.at.x + CardHeight * s * 0.5f, face.at.y + CardHeight * s * 0.5f);
        if (t > 0.0f) {
            Glow(draw, picture, (70.0f + 14.0f * static_cast<float>(rank)) * s, metal.body,
                 (0.35f + 0.12f * static_cast<float>(rank)) * std::exp(-t * 2.0f) + (rank == 3 ? 0.2f + 0.08f * std::sin(t * 4.0f) : 0.0f));
        }
        DrawCard(draw, face);
        if (t > 0.0f) GlowOn(draw, face, picture, 150.0f * s, metal.body, 0.34f * EaseOut(t * 3.0f));
        DrawPicture(draw, item, ImVec2(face.at.x + pad, face.at.y + pad), CardHeight * s - pad * 2);
        DrawTexts(draw, item, face.at, t > 0.0f ? 1.0f + 0.75f * std::exp(-t * 5.5f) * std::sin(t * 15.0f) : 1.0f);
        if (t <= 0.0f) return;
        for (int i = 0; i < (rank >= 2 ? 2 : 1); ++i) {
            const float part = (t - static_cast<float>(i) * 0.38f) / 0.75f;
            if (part <= 0.0f || part >= 1.0f) continue;
            const float across = EaseOut(part) * 0.6f + part * 0.4f;
            Gleam(draw, face, face.at.x + (-60.0f + (CardWidth + 120.0f) * across) * s, (46.0f + 8.0f * static_cast<float>(rank)) * s, metal.light, 0.34f + 0.07f * static_cast<float>(rank));
        }
        // The light runs round the edge once; platinum's goes on for as long as the card shows.
        const float around = EaseOut(t / 0.8f);
        const float spark = 0.065f;
        EdgePart(draw, face, 0.0f, around, Tint(metal.body, 0.9f), 1.8f * s);
        if (rank == 3) {
            const float at = std::fmod(t * 0.45f, 1.0f);
            EdgePart(draw, face, at, at + spark, Tint(metal.light, 1.0f), 2.6f * s);
        } else if (around < 1.0f) {
            EdgePart(draw, face, std::max(0.0f, around - spark), around, Tint(metal.light, 1.0f - around), 2.6f * s);
        }
        Dice dice{static_cast<std::uint32_t>(rank)};
        for (int i = 0; i < (rank == 3 ? 14 : rank == 2 ? 6 : 0); ++i) {
            const float start = 0.15f + dice.Next() * 1.5f;
            const float x = face.at.x + dice.Next() * CardWidth * s;
            const float y = (dice.Next() < 0.5f ? face.at.y - 3.0f * s : face.end.y + 3.0f * s) + (dice.Next() - 0.5f) * 8.0f * s;
            const float size = (5.0f + dice.Next() * 5.0f) * s;
            const float part = (t - start) / 0.6f;
            if (part > 0.0f && part < 1.0f) Star(draw, ImVec2(x, y), size * std::sin(part * 3.1415927f), Tint(metal.light, 1.0f));
        }
    }

    // The medal itself, turned by angle: its picture on the front, a cup until it shows.
    void DrawMedal(ImDrawList* draw, const ToastItem& item, ImVec2 center, float radius, float angle, bool showPicture, float shine) {
        const auto metal = MetalOf(item.grade);
        const float facing = std::cos(angle);
        const float narrow = std::max(0.07f, std::abs(facing));
        const auto dark = [&](float share) { return Tint(ImVec4(metal.shade.x * share, metal.shade.y * share, metal.shade.z * share, 1.0f), 1.0f); };
        // Its thickness, seen as it turns.
        draw->AddEllipseFilled(ImVec2(center.x + radius * 0.13f * std::sin(angle), center.y), ImVec2(radius * narrow, radius), dark(0.6f), 0.0f, 48);
        const int first = draw->VtxBuffer.Size;
        // The rim: light at its top left, dark at its bottom right.
        draw->AddCircleFilled(center, radius, IM_COL32_WHITE, 48);
        for (int i = first; i < draw->VtxBuffer.Size; ++i) {
            auto& vertex = draw->VtxBuffer[i];
            const float part = std::clamp(0.5f + ((vertex.pos.x - center.x) * 0.66f + (vertex.pos.y - center.y) * 0.75f) / (radius * 2.0f), 0.0f, 1.0f);
            const auto blend = [&](const ImVec4& a, const ImVec4& b, float share) { return ImVec4(a.x + (b.x - a.x) * share, a.y + (b.y - a.y) * share, a.z + (b.z - a.z) * share, 1.0f); };
            const ImVec4 color = part < 0.5f ? blend(metal.light, metal.body, part * 2.0f) : blend(metal.body, metal.shade, part * 2.0f - 1.0f);
            vertex.col = Tint(color, static_cast<float>((vertex.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f);
        }
        auto* texture = facing > 0.0f && showPicture ? icons_->Get(std::filesystem::path("toast"), item.icon) : nullptr;
        if (texture != nullptr) {
            const float picture = radius * 0.84f;
            draw->AddImageRounded(Id(texture), ImVec2(center.x - picture, center.y - picture), ImVec2(center.x + picture, center.y + picture), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, picture);
            draw->AddCircle(center, picture, dark(0.8f), 48, radius * 0.04f);
        } else {
            draw->AddCircle(center, radius * 0.84f, Tint(metal.shade, 0.8f), 48, radius * 0.05f);
            const float cup = radius * 1.16f;
            DrawTrophyCup(draw, ImVec2(center.x - cup * 0.48f, center.y - cup * 0.48f), dark(0.8f), cup);
            DrawTrophyCup(draw, ImVec2(center.x - cup * 0.52f, center.y - cup * 0.52f), Tint(metal.light, 1.0f), cup);
        }
        if (shine > 0.0f && shine < 1.0f) {
            const Face disc{ImVec2(center.x - radius, center.y - radius), ImVec2(center.x + radius, center.y + radius), radius};
            Gleam(draw, disc, center.x + (shine * 2.0f - 1.0f) * radius * 2.0f, radius * 0.7f, ImVec4(1, 1, 1, 1), 0.7f);
        }
        // Drawn facing us, then narrowed as far as it is turned.
        for (int i = first; i < draw->VtxBuffer.Size; ++i) draw->VtxBuffer[i].pos.x = center.x + (draw->VtxBuffer[i].pos.x - center.x) * narrow;
    }

    // A spinning medal drops in, lands with a ring and sparks, and the card rolls out from it.
    void DrawMedalCard(ImDrawList* draw, const ToastItem& item, const Face& face, float elapsed) {
        const auto metal = MetalOf(item.grade);
        const int rank = Rank(item.grade);
        const float s = scale_;
        const float t = elapsed - MedalLands;
        const bool room = transparent_;  // a window with nothing around the card: it is there from the start
        const bool bottom = position_.rfind("bottom", 0) == 0;
        const ImVec2 rest(face.at.x + (CardHeight * 0.5f + 1.0f) * s, face.at.y + CardHeight * 0.5f * s);
        ImVec2 center = rest;
        if (room && t < 0.0f) {
            const float fall = elapsed / MedalLands;
            center.y += (bottom ? 170.0f : -170.0f) * (1.0f - fall * fall) * s;
        } else if (room && t < 0.24f) {
            const float bounce = rank == 3 ? 9.0f : rank == 2 ? 13.0f : rank == 1 ? 6.0f : 3.0f;
            center.y += (bottom ? 1.0f : -1.0f) * bounce * std::sin(t / 0.24f * 3.1415927f) * s;
        }
        const float open = room ? EaseOut((t - 0.06f) / 0.42f) : 1.0f;
        if (t > 0.0f && room) {
            Glow(draw, rest, (60.0f + 18.0f * static_cast<float>(rank)) * s, metal.body,
                 (0.5f + 0.13f * static_cast<float>(rank)) * std::exp(-t * 2.2f) + (rank == 3 ? 0.22f + 0.07f * std::sin(t * 4.0f) : 0.0f));
        }
        if (open > 0.0f) {
            Face part = face;
            part.end.x = face.at.x + (CardHeight + (CardWidth - CardHeight) * open) * s;
            DrawCard(draw, part);
            GlowOn(draw, part, rest, 130.0f * s, metal.body, 0.3f * open);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::clamp((open - 0.45f) * 2.4f, 0.01f, 1.0f));
            ImGui::PushClipRect(part.at, part.end, true);
            const int first = draw->VtxBuffer.Size;
            DrawTexts(draw, item, face.at);
            // The cup is drawn in its own colours, which the style's alpha doesn't reach.
            const auto alpha = static_cast<ImU32>(ImGui::GetStyle().Alpha * 255.0f);
            for (int i = first; i < draw->VtxBuffer.Size; ++i) {
                auto& color = draw->VtxBuffer[i].col;
                const ImU32 own = (color >> IM_COL32_A_SHIFT) & 0xFF;
                color = (color & ~IM_COL32_A_MASK) | (std::min(own, alpha) << IM_COL32_A_SHIFT);
            }
            ImGui::PopClipRect();
            ImGui::PopStyleVar();
        }
        if (t > 0.0f && room) {
            for (int i = 0; i < (rank == 3 ? 2 : 1); ++i) {
                const float part = (t - static_cast<float>(i) * 0.22f) / 0.55f;
                if (part <= 0.0f || part >= 1.0f) continue;
                draw->AddCircle(rest, (30.0f + (34.0f + 10.0f * static_cast<float>(rank)) * EaseOut(part)) * s, Tint(metal.light, (1.0f - part) * 0.85f), 64, (3.0f * (1.0f - part) + 0.5f) * s);
            }
        }
        // One turn for bronze up to four for platinum, slowing down until it faces us.
        const float turning = EaseOut(elapsed / (MedalLands + 0.34f));
        const float angle = (1.0f - turning) * static_cast<float>(rank + 1) * 6.2831853f;
        const float size = 30.0f * (rank == 3 ? 1.75f : 1.15f);
        const float settled = room ? EaseOut((t - 0.02f) / 0.4f) : 1.0f;
        DrawMedal(draw, item, center, (size + (29.0f - size) * settled) * s, angle, t > 0.1f, (elapsed - 1.05f) / 0.55f);
        if (t <= 0.0f || !room) return;
        Dice dice{static_cast<std::uint32_t>(rank + 20)};
        static constexpr int sparks[] = {0, 5, 14, 26};
        for (int i = 0; i < sparks[rank]; ++i) {
            const float way = dice.Next() * 6.2831853f;
            const float speed = 50.0f + dice.Next() * (40.0f + 14.0f * static_cast<float>(rank));
            const float start = dice.Next() * 0.12f;
            const float spark = 2.0f + dice.Next() * 3.5f;
            const float part = (t - start) / (0.45f + dice.Next() * 0.5f);
            if (part <= 0.0f || part >= 1.0f) continue;
            const float out = 26.0f + speed * EaseOut(part);
            const ImVec2 at(rest.x + std::cos(way) * out * s, rest.y + (std::sin(way) * (26.0f + speed * EaseOut(part) * 0.62f) + 40.0f * part * part) * s);
            Star(draw, at, spark * (1.6f - part) * s, Tint(i % 3 != 0 ? metal.light : metal.body, 1.0f - part * part));
        }
        if (rank != 3) return;
        for (int i = 0; i < 12; ++i) {
            const float start = 0.4f + dice.Next() * 2.2f;
            const float x = face.at.x + dice.Next() * CardWidth * s;
            const float y = dice.Next() < 0.5f ? face.at.y - 2.0f * s : face.end.y + 2.0f * s;
            const float twinkle = (4.0f + dice.Next() * 5.0f) * s;
            const float part = (t - start) / 0.7f;
            if (part > 0.0f && part < 1.0f) Star(draw, ImVec2(x, y), twinkle * std::sin(part * 3.1415927f), Tint(metal.light, 1.0f));
        }
    }

    // card: the card's place in the window. opacity: 0 to 1, for fading in and out.
    void Draw(const ToastItem& item, ImVec2 card, float elapsed, float opacity) {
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
        const ImVec2 at(viewport->Pos.x + card.x, viewport->Pos.y + card.y);
        const Face face{at, ImVec2(at.x + CardWidth * scale_, at.y + CardHeight * scale_), transparent_ ? CardRounding * scale_ : 0.0f};
        if (style_ == "glint") DrawGlint(draw, item, face, elapsed);
        else if (style_ == "medal") DrawMedalCard(draw, item, face, elapsed);
        else DrawClassic(draw, item, face);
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

    void Chime(TrophyGrade grade) {
        if (audio_ == nullptr) {
            if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) return;
            const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, TrophyChimeRate};
            audio_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
            if (audio_ == nullptr) return;
            SDL_ResumeAudioStreamDevice(audio_);
        }
        const auto samples = TrophyChime(style_, grade);
        SDL_ClearAudioStream(audio_);  // what is left of the card before it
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
    std::string position_ = "top-right";
    std::string animation_ = "slide";
    std::string style_ = "classic";
    bool sound_ = true;
    SDL_Texture* glow_ = nullptr;  // a soft white spot, tinted for every glow
    SDL_Texture* canvas_ = nullptr;  // the card, drawn once, while it fades
    int canvasWide_ = 0;
    int canvasTall_ = 0;
};

}  // namespace app
