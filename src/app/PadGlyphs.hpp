#pragma once

// The pad's buttons as the pad in hand prints them, for TV mode's hints and the in-game
// overlay's, and the clock both show.

#include <algorithm>
#include <ctime>
#include <string>

#include <SDL3/SDL.h>
#include <imgui.h>

namespace app {

// How the pad in hand names its buttons; Keyboard when no pad is plugged in.
enum class PadStyle { Keyboard, PlayStation, Xbox, Nintendo };

enum class PadButton { South, East, North, West, Shoulders, Triggers, Options };

inline PadStyle StyleOf(SDL_GamepadType type) {
    switch (type) {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5: return PadStyle::PlayStation;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return PadStyle::Nintendo;
    default: return PadStyle::Xbox;
    }
}

inline std::string ClockText() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char text[16];
    std::strftime(text, sizeof(text), "%H:%M", &local);
    return text;
}

// A button's mark, as the pad in hand prints it: the PlayStation shapes, letters on the
// others, a key's name on a keyboard. Returns how wide it is; with no draw list, only that.
inline float DrawPadButton(ImDrawList* draw, PadStyle style, PadButton button, ImVec2 at, float size, const char* keyName = nullptr) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    const ImU32 disc = ImGui::GetColorU32(ImGuiCol_Text, 0.14f);
    const float r = size * 0.5f;
    const ImVec2 c(at.x + r, at.y + r);
    // A key cap or a shoulder button: its name on a rounded plate.
    const auto chip = [&](const char* text, float x) {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.8f);
        const ImVec2 t = ImGui::CalcTextSize(text);
        const float w = std::max(size, t.x + size * 0.6f);
        if (draw != nullptr) {
            draw->AddRectFilled(ImVec2(x, at.y), ImVec2(x + w, at.y + size), disc, size * 0.3f);
            draw->AddText(ImVec2(x + (w - t.x) * 0.5f, at.y + (size - t.y) * 0.5f), ink, text);
        }
        ImGui::PopFont();
        return w;
    };
    if (button == PadButton::Shoulders || button == PadButton::Triggers) {
        const char* shoulders[][2] = {{"", ""}, {"L1", "R1"}, {"LB", "RB"}, {"L", "R"}};
        const char* triggers[][2] = {{"", ""}, {"L2", "R2"}, {"LT", "RT"}, {"ZL", "ZR"}};
        const auto& pair = (button == PadButton::Shoulders ? shoulders : triggers)[static_cast<int>(style)];
        const float left = chip(pair[0], at.x);
        return left + 4.0f * scale + chip(pair[1], at.x + left + 4.0f * scale);
    }
    if (button == PadButton::Options) {
        // Three lines on a small plate, as on the button; a plus on Nintendo's.
        if (style == PadStyle::Nintendo) return chip("+", at.x);
        if (draw != nullptr) {
            draw->AddRectFilled(at, ImVec2(at.x + size, at.y + size), disc, size * 0.3f);
            for (int i = -1; i <= 1; ++i) {
                const float y = c.y + static_cast<float>(i) * r * 0.36f;
                draw->AddLine(ImVec2(c.x - r * 0.42f, y), ImVec2(c.x + r * 0.42f, y), ink, std::max(1.5f, 1.5f * scale));
            }
        }
        return size;
    }
    if (style == PadStyle::Keyboard) {
        const char* keys[] = {"Enter", "Esc", "Menu", "Ctrl+F"};
        return chip(keyName != nullptr ? keyName : keys[static_cast<int>(button)], at.x);
    }
    if (draw == nullptr) return size;
    draw->AddCircleFilled(c, r, disc);
    if (style == PadStyle::PlayStation) {
        const float u = r * 0.42f;
        const float line = std::max(1.5f, 1.6f * scale);
        switch (button) {
        case PadButton::South:
            draw->AddLine(ImVec2(c.x - u * 0.8f, c.y - u * 0.8f), ImVec2(c.x + u * 0.8f, c.y + u * 0.8f), ink, line);
            draw->AddLine(ImVec2(c.x + u * 0.8f, c.y - u * 0.8f), ImVec2(c.x - u * 0.8f, c.y + u * 0.8f), ink, line);
            break;
        case PadButton::East: draw->AddCircle(c, u * 0.95f, ink, 0, line); break;
        case PadButton::North:
            draw->AddTriangle(ImVec2(c.x, c.y - u * 1.15f), ImVec2(c.x + u * 1.2f, c.y + u * 0.85f), ImVec2(c.x - u * 1.2f, c.y + u * 0.85f), ink, line);
            break;
        case PadButton::West: draw->AddRect(ImVec2(c.x - u * 0.95f, c.y - u * 0.95f), ImVec2(c.x + u * 0.95f, c.y + u * 0.95f), ink, 1.0f * scale, 0, line); break;
        case PadButton::Shoulders:
        case PadButton::Triggers:
        case PadButton::Options: break;
        }
        return size;
    }
    // The letter in the button's place: Xbox A B Y X, Nintendo B A X Y (south, east, north, west).
    const char* letters[] = {"A", "B", "Y", "X"};
    const char* nintendo[] = {"B", "A", "X", "Y"};
    const char* letter = (style == PadStyle::Nintendo ? nintendo : letters)[static_cast<int>(button)];
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
    const ImVec2 t = ImGui::CalcTextSize(letter);
    draw->AddText(ImVec2(c.x - t.x * 0.5f, c.y - t.y * 0.5f), ink, letter);
    ImGui::PopFont();
    return size;
}

}  // namespace app
