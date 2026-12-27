#pragma once

// The launcher's look: the palette and theme, and the small widgets and drawings the
// views share.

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
#include <utility>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_stdlib.h>

#include "app/FolderPicker.hpp"
#include "app/PadBody.hpp"
#include "core/FileOps.hpp"
#include "core/I18n.hpp"
#include "core/Profiles.hpp"
#include "core/Trophies.hpp"
#include "core/Utf8.hpp"

namespace app {

using namespace launcher;

// The palette in use; ApplyTheme sets it for dark or light.
inline ImVec4 Green, Amber, Red, Dim, Accent, AccentHover, AccentActive, Card, CardHover, Placeholder, WindowColor;

inline ImVec4 Fade(ImVec4 color, float alpha) {
    color.w = alpha;
    return color;
}

inline ImVec4 Rgb(int value, float alpha = 1.0f) {
    return ImVec4(static_cast<float>((value >> 16) & 0xFF) / 255.0f, static_cast<float>((value >> 8) & 0xFF) / 255.0f, static_cast<float>(value & 0xFF) / 255.0f, alpha);
}

struct Palette {
    int text, textDisabled, background, popup, border, frame, frameHover, frameActive, title, scroll, scrollHover, scrollActive, button, buttonHover, buttonActive,
        headerHover, card, cardHover, placeholder;
    int green, amber, red, dim, accent, accentHover, accentActive;
    float dimModal, rowAlt;
};

constexpr Palette DarkPalette{0xE6E8EB, 0x7C828C, 0x0F1115, 0x181B21, 0x262A31, 0x1E2228, 0x262B33, 0x2C323B, 0x14171C, 0x2A2F37, 0x353B45, 0x404754, 0x23272F,
                              0x2C323C, 0x343B47, 0x2B3240, 0x181B21, 0x1F232A, 0x1E2638, 0x34D399, 0xFBBF24, 0xF87171, 0x8B929C, 0x3B82F6, 0x5B9BFF, 0x2F6FD6, 0.6f,
                              0.02f};
constexpr Palette LightPalette{0x1F2329, 0x9AA1AB, 0xF3F4F6, 0xFFFFFF, 0xDDE1E6, 0xE6E9EE, 0xDCE0E6, 0xD2D7DF, 0xE9ECF0, 0xC9CED6, 0xB5BCC6, 0xA1A9B5, 0xE6E9EE,
                               0xDCE0E6, 0xD0D5DD, 0xDCE4F2, 0xFFFFFF, 0xF7F9FC, 0xDDE4F0, 0x059669, 0xB45309, 0xDC2626, 0x6B7280, 0x2563EB, 0x3B82F6, 0x1D4ED8, 0.35f,
                               0.03f};

// "system" follows Windows' light or dark setting; "dark" and "light" force one.
inline bool WantDark(const std::string& theme) {
    if (theme == "dark") return true;
    if (theme == "light") return false;
    return SDL_GetSystemTheme() != SDL_SYSTEM_THEME_LIGHT;
}

inline void ApplyTheme(ImGuiStyle& style, bool dark) {
    const auto& p = dark ? DarkPalette : LightPalette;
    Green = Rgb(p.green);
    Amber = Rgb(p.amber);
    Red = Rgb(p.red);
    Dim = Rgb(p.dim);
    Accent = Rgb(p.accent);
    AccentHover = Rgb(p.accentHover);
    AccentActive = Rgb(p.accentActive);
    Card = Rgb(p.card);
    CardHover = Rgb(p.cardHover);
    Placeholder = Rgb(p.placeholder);
    WindowColor = Rgb(p.background);

    // From ImGui's own sizes each time, but for the font's: every use scales all sizes afterwards, and
    // the ones not set below (a window's smallest size, the focus ring's thickness) would grow with each.
    const ImGuiStyle before = style;
    style = ImGuiStyle();
    style.FontSizeBase = before.FontSizeBase;
    style.FontScaleMain = before.FontScaleMain;
    style.FontScaleDpi = before.FontScaleDpi;
    style._NextFrameFontSizeBase = before._NextFrameFontSizeBase;
    if (dark) ImGui::StyleColorsDark(&style);
    else ImGui::StyleColorsLight(&style);
    auto* c = style.Colors;
    c[ImGuiCol_Text] = Rgb(p.text);
    c[ImGuiCol_TextDisabled] = Rgb(p.textDisabled);
    c[ImGuiCol_WindowBg] = Rgb(p.background);
    c[ImGuiCol_ChildBg] = Rgb(p.background, 0.0f);
    c[ImGuiCol_PopupBg] = Rgb(p.popup, 0.98f);
    c[ImGuiCol_Border] = Rgb(p.border);
    c[ImGuiCol_BorderShadow] = Rgb(0, 0.0f);
    c[ImGuiCol_FrameBg] = Rgb(p.frame);
    c[ImGuiCol_FrameBgHovered] = Rgb(p.frameHover);
    c[ImGuiCol_FrameBgActive] = Rgb(p.frameActive);
    c[ImGuiCol_TitleBg] = Rgb(p.title);
    c[ImGuiCol_TitleBgActive] = Rgb(p.popup);
    c[ImGuiCol_TitleBgCollapsed] = Rgb(p.title);
    c[ImGuiCol_MenuBarBg] = Rgb(p.title);
    c[ImGuiCol_ScrollbarBg] = Rgb(0, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = Rgb(p.scroll);
    c[ImGuiCol_ScrollbarGrabHovered] = Rgb(p.scrollHover);
    c[ImGuiCol_ScrollbarGrabActive] = Rgb(p.scrollActive);
    c[ImGuiCol_CheckMark] = Accent;
    c[ImGuiCol_SliderGrab] = Accent;
    c[ImGuiCol_SliderGrabActive] = AccentHover;
    c[ImGuiCol_Button] = Rgb(p.button);
    c[ImGuiCol_ButtonHovered] = Rgb(p.buttonHover);
    c[ImGuiCol_ButtonActive] = Rgb(p.buttonActive);
    c[ImGuiCol_Header] = Rgb(p.button);
    c[ImGuiCol_HeaderHovered] = Rgb(p.headerHover);
    c[ImGuiCol_HeaderActive] = Fade(Accent, 0.35f);
    c[ImGuiCol_Separator] = Rgb(p.border);
    c[ImGuiCol_SeparatorHovered] = Accent;
    c[ImGuiCol_SeparatorActive] = AccentHover;
    c[ImGuiCol_ResizeGrip] = Rgb(0, 0.0f);
    c[ImGuiCol_ResizeGripHovered] = Fade(Accent, 0.6f);
    c[ImGuiCol_ResizeGripActive] = Accent;
    c[ImGuiCol_Tab] = Rgb(p.popup);
    c[ImGuiCol_TabHovered] = Rgb(p.headerHover);
    c[ImGuiCol_PlotHistogram] = Accent;
    c[ImGuiCol_PlotHistogramHovered] = AccentHover;
    c[ImGuiCol_TableHeaderBg] = Rgb(p.popup);
    c[ImGuiCol_TableBorderStrong] = Rgb(p.border);
    c[ImGuiCol_TableBorderLight] = Rgb(p.frame);
    c[ImGuiCol_TableRowBg] = Rgb(0, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = dark ? Rgb(0xFFFFFF, p.rowAlt) : Rgb(0x000000, p.rowAlt);
    c[ImGuiCol_TextSelectedBg] = Fade(Accent, 0.35f);
    c[ImGuiCol_NavCursor] = Accent;
    c[ImGuiCol_ModalWindowDimBg] = Rgb(0, p.dimModal);
    style.WindowRounding = 10.0f;
    style.ChildRounding = 10.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 8.0f;
    style.GrabRounding = 6.0f;
    style.ScrollbarRounding = 8.0f;
    style.TabRounding = 6.0f;
    style.WindowPadding = ImVec2(16.0f, 14.0f);
    style.FramePadding = ImVec2(10.0f, 6.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
    style.ScrollbarSize = 12.0f;
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 0.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
}

// A filled, rounded label such as "Installed" or "SELF".
inline void Pill(const char* text, ImVec4 color) {
    const ImVec2 padding(8.0f * ImGui::GetStyle().FontScaleDpi, 2.0f * ImGui::GetStyle().FontScaleDpi);
    const ImVec2 size = ImGui::CalcTextSize(text);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 end(at.x + size.x + padding.x * 2, at.y + size.y + padding.y * 2);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at, end, ImGui::GetColorU32(Fade(color, 0.16f)), (end.y - at.y) * 0.5f);
    draw->AddText(ImVec2(at.x + padding.x, at.y + padding.y), ImGui::GetColorU32(color), text);
    ImGui::Dummy(ImVec2(end.x - at.x, end.y - at.y));
}

// A fixed button width, made wider when the label doesn't fit (a translation can be
// longer than the English it was sized for).
inline ImVec2 FitLabel(const char* label, ImVec2 size) {
    if (size.x <= 0.0f) return size;
    const float needed = ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    return ImVec2(std::max(size.x, needed), size.y);
}

inline bool PrimaryButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, Accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, AccentHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, AccentActive);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    const bool pressed = ImGui::Button(label, FitLabel(label, size));
    ImGui::PopStyleColor(4);
    return pressed;
}

// A rounded, bordered group inside a dialog, with a title and an optional note.
template <typename Body>
void Section(const char* id, const char* title, const char* note, Body body) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    // A table of one cell, for its padding, the card drawn behind it. Not a child window: a pad
    // moving down a page doesn't find what is out of sight in another window.
    auto* draw = ImGui::GetWindowDrawList();
    ImDrawListSplitter layers;
    layers.Split(draw, 2);
    layers.SetCurrentChannel(draw, 1);
    const ImVec2 cell = ImGui::GetStyle().CellPadding;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(16.0f * scale, 14.0f * scale));
    const bool open = ImGui::BeginTable(id, 1, ImGuiTableFlags_PadOuterX | ImGuiTableFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    if (!open) {
        layers.Merge(draw);
        return;
    }
    ImGui::TableNextColumn();
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, cell);
    // Fields and buttons stand out from the card: the window's colour inside, a thin border around.
    ImGui::PushStyleColor(ImGuiCol_FrameBg, WindowColor);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.12f);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    if (note != nullptr && note[0] != 0) ImGui::TextColored(Dim, "%s", note);
    ImGui::Spacing();
    body();
    ImGui::PopTextWrapPos();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    ImGui::EndTable();
    const ImVec2 at = ImGui::GetItemRectMin();
    const ImVec2 end = ImGui::GetItemRectMax();
    layers.SetCurrentChannel(draw, 0);
    draw->AddRectFilled(at, end, ImGui::GetColorU32(CardHover), 10.0f * scale);
    draw->AddRect(at, end, ImGui::GetColorU32(ImGuiCol_Border), 10.0f * scale, 0, 1.0f);
    layers.Merge(draw);
    ImGui::Spacing();
}

// A row of buttons where one is chosen, like a segmented switch. Returns true when it changes.
inline bool Segmented(const char* id, const char* const* labels, int count, int& current) {
    ImGui::PushID(id);
    bool changed = false;
    float widest = ImGui::GetFontSize() * 9.0f;  // every part as wide as the longest label needs
    for (int index = 0; index < count; ++index) widest = std::max(widest, ImGui::CalcTextSize(labels[index], nullptr, true).x + ImGui::GetStyle().FramePadding.x * 4);
    const float width = std::min(ImGui::GetContentRegionAvail().x, widest * static_cast<float>(count));
    const float each = (width - ImGui::GetStyle().ItemSpacing.x * 0.25f * static_cast<float>(count - 1)) / static_cast<float>(count);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x * 0.25f, ImGui::GetStyle().ItemSpacing.y));
    for (int index = 0; index < count; ++index) {
        if (index > 0) ImGui::SameLine();
        const bool chosen = index == current;
        if (chosen) {
            ImGui::PushStyleColor(ImGuiCol_Button, Accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, AccentHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, AccentActive);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        }
        if (ImGui::Button(labels[index], ImVec2(each, ImGui::GetFrameHeight() * 1.15f)) && !chosen) {
            current = index;
            changed = true;
        }
        if (chosen) ImGui::PopStyleColor(4);
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return changed;
}

enum class ChipIcon { Report, Issue, Log, Plus, Folder, Settings, Console };

// A pill button with a small icon drawn in code before its label: for actions
// that sit in a row under some text, like the last run's Make a report.
inline bool ChipButton(const char* label, ChipIcon icon, ImVec4 tint) {
    const auto& style = ImGui::GetStyle();
    const float height = ImGui::GetFrameHeight();
    const float glyph = ImGui::GetFontSize() * 0.9f;
    const float padX = ImGui::GetFontSize() * 0.75f;
    const ImVec2 text = ImGui::CalcTextSize(label, nullptr, true);
    const float width = padX + glyph + ImGui::GetFontSize() * 0.45f + text.x + padX;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, ImVec2(width, height), ImGuiButtonFlags_EnableNav);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    auto* draw = ImGui::GetWindowDrawList();
    const float alpha = held ? 0.34f : hovered ? 0.24f : 0.12f;
    draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(ImVec4(tint.x, tint.y, tint.z, alpha)), height * 0.5f);
    draw->AddRect(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(ImVec4(tint.x, tint.y, tint.z, hovered ? 0.55f : 0.30f)), height * 0.5f, 0, 1.0f);
    if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
        draw->AddRect(ImVec2(at.x - 2, at.y - 2), ImVec2(at.x + width + 2, at.y + height + 2), ImGui::GetColorU32(ImGuiCol_NavCursor), height * 0.5f + 2, 0, 2.0f);
    }
    const ImU32 ink = ImGui::GetColorU32(tint);
    const float line = std::max(1.3f, glyph * 0.09f);
    const ImVec2 g(at.x + padX, at.y + (height - glyph) * 0.5f);  // the icon's top left
    const float u = glyph;
    switch (icon) {
    case ChipIcon::Report: {
        // A page with a folded corner and two lines of text.
        const ImVec2 pts[] = {{g.x + u * 0.15f, g.y}, {g.x + u * 0.62f, g.y}, {g.x + u * 0.85f, g.y + u * 0.23f}, {g.x + u * 0.85f, g.y + u}, {g.x + u * 0.15f, g.y + u}};
        draw->AddPolyline(pts, 5, ink, ImDrawFlags_Closed, line);
        draw->AddLine(ImVec2(g.x + u * 0.32f, g.y + u * 0.5f), ImVec2(g.x + u * 0.68f, g.y + u * 0.5f), ink, line);
        draw->AddLine(ImVec2(g.x + u * 0.32f, g.y + u * 0.72f), ImVec2(g.x + u * 0.68f, g.y + u * 0.72f), ink, line);
        break;
    }
    case ChipIcon::Issue: {
        // A ring with a dot in it, like GitHub's issue mark.
        const ImVec2 c(g.x + u * 0.5f, g.y + u * 0.5f);
        draw->AddCircle(c, u * 0.46f, ink, 0, line);
        draw->AddCircleFilled(c, u * 0.13f, ink);
        break;
    }
    case ChipIcon::Folder:
        // A folder: its tab on top, its body below.
        draw->AddRect(ImVec2(g.x + u * 0.04f, g.y + u * 0.3f), ImVec2(g.x + u * 0.96f, g.y + u * 0.9f), ink, 1.5f, 0, line);
        draw->AddLine(ImVec2(g.x + u * 0.04f, g.y + u * 0.3f), ImVec2(g.x + u * 0.12f, g.y + u * 0.12f), ink, line);
        draw->AddLine(ImVec2(g.x + u * 0.12f, g.y + u * 0.12f), ImVec2(g.x + u * 0.42f, g.y + u * 0.12f), ink, line);
        draw->AddLine(ImVec2(g.x + u * 0.42f, g.y + u * 0.12f), ImVec2(g.x + u * 0.5f, g.y + u * 0.3f), ink, line);
        break;
    case ChipIcon::Plus:
        draw->AddLine(ImVec2(g.x + u * 0.5f, g.y + u * 0.12f), ImVec2(g.x + u * 0.5f, g.y + u * 0.88f), ink, line);
        draw->AddLine(ImVec2(g.x + u * 0.12f, g.y + u * 0.5f), ImVec2(g.x + u * 0.88f, g.y + u * 0.5f), ink, line);
        break;
    case ChipIcon::Settings:
        // Three sliders, like Game settings.
        for (int i = 0; i < 3; ++i) {
            const float y = g.y + u * (0.2f + 0.3f * static_cast<float>(i));
            draw->AddLine(ImVec2(g.x + u * 0.04f, y), ImVec2(g.x + u * 0.96f, y), ink, line);
            const float knob = g.x + u * (i == 0 ? 0.7f : i == 1 ? 0.3f : 0.55f);
            draw->AddCircleFilled(ImVec2(knob, y), u * 0.12f, ink);
        }
        break;
    case ChipIcon::Console: {
        // A prompt: ">" and the line typed after it.
        const ImVec2 prompt[3] = {{g.x + u * 0.08f, g.y + u * 0.2f}, {g.x + u * 0.42f, g.y + u * 0.5f}, {g.x + u * 0.08f, g.y + u * 0.8f}};
        draw->AddPolyline(prompt, 3, ink, ImDrawFlags_None, line);
        draw->AddLine(ImVec2(g.x + u * 0.5f, g.y + u * 0.82f), ImVec2(g.x + u * 0.94f, g.y + u * 0.82f), ink, line);
        break;
    }
    case ChipIcon::Log:
        // Lines of text of different lengths.
        for (int i = 0; i < 4; ++i) {
            const float y = g.y + u * (0.14f + 0.24f * static_cast<float>(i));
            const float end = i % 2 == 0 ? 0.92f : 0.62f;
            draw->AddLine(ImVec2(g.x + u * 0.08f, y), ImVec2(g.x + u * end, y), ink, line);
        }
        break;
    }
    draw->AddText(ImVec2(g.x + glyph + ImGui::GetFontSize() * 0.45f, at.y + (height - text.y) * 0.5f), ImGui::GetColorU32(style.Colors[ImGuiCol_Text]), label);
    return pressed;
}

enum class TopIcon { Rescan, Settings, Grid, Home, Package, Tv };

// The small icons of the details panel and the home view's cards.
enum class DetailGlyph { Trophy, Picture, Pad, Sliders, Save, Dlc };

// The icons of the game menu's rows.
enum class MenuGlyph { More, Less, Play, Stop, Trophy, Pad, Sliders, Link, Shortcut, Picture, Save, Dlc, Log, Report, Clear, Install, Tray, Folder, Remove, Convert, Restore, Check, Search, Person, Tv, Power, None };

// A round icon button for the top bar, the icon drawn in code. Returns true when pressed.
// surface: the colour under the button when it sits in a group (no circle of its own until hovered).
inline bool IconButton(const char* id, TopIcon icon, const char* tooltip, bool disabled, bool spinning = false, const ImVec4* surface = nullptr) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float size = ImGui::GetFrameHeight() * 1.2f;
    ImGui::BeginDisabled(disabled);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    const bool held = ImGui::IsItemActive();
    ImGui::EndDisabled();
    if (hovered) ImGui::SetTooltip("%s", tooltip);
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 c(at.x + size * 0.5f, at.y + size * 0.5f);
    const ImVec4 base = surface != nullptr ? *surface : ImGui::GetStyle().Colors[ImGuiCol_Button];
    const ImVec4 back = held ? ImGui::GetStyle().Colors[ImGuiCol_ButtonActive] : hovered && !disabled ? ImGui::GetStyle().Colors[ImGuiCol_ButtonHovered] : base;
    draw->AddCircleFilled(c, size * 0.5f, ImGui::GetColorU32(back));
    const ImU32 ink = ImGui::GetColorU32(disabled ? ImGui::GetStyle().Colors[ImGuiCol_TextDisabled] : ImGui::GetStyle().Colors[ImGuiCol_Text]);
    const float r = size * 0.27f;
    const float line = std::max(1.5f, 1.7f * scale);
    switch (icon) {
    case TopIcon::Settings: {
        // A gear: eight teeth around a ring.
        constexpr int Teeth = 8;
        ImVec2 points[Teeth * 4];
        for (int i = 0; i < Teeth; ++i) {
            const float a = static_cast<float>(i) * 6.2831853f / Teeth;
            const float half = 6.2831853f / Teeth * 0.22f;
            const float outer = r * 1.18f;
            const float inner = r * 0.86f;
            const float spans[4] = {a - half * 1.6f, a - half, a + half, a + half * 1.6f};
            const float radii[4] = {inner, outer, outer, inner};
            for (int k = 0; k < 4; ++k) points[i * 4 + k] = ImVec2(c.x + std::cos(spans[k]) * radii[k], c.y + std::sin(spans[k]) * radii[k]);
        }
        draw->AddConcavePolyFilled(points, Teeth * 4, ink);
        draw->AddCircleFilled(c, r * 0.42f, ImGui::GetColorU32(back));
        break;
    }
    case TopIcon::Rescan: {
        // A circular arrow; it turns while a scan runs.
        const float turn = spinning ? static_cast<float>(ImGui::GetTime()) * 5.0f : 0.0f;
        const float start = -1.2f + turn;
        const float end = start + 4.9f;
        draw->PathArcTo(c, r, start, end, 24);
        draw->PathStroke(ink, 0, line);
        const ImVec2 tip(c.x + std::cos(end) * r, c.y + std::sin(end) * r);
        const ImVec2 along(-std::sin(end), std::cos(end));  // the arc's direction at its end
        const ImVec2 out(std::cos(end), std::sin(end));
        const float head = r * 0.55f;
        draw->AddTriangleFilled(ImVec2(tip.x + along.x * head * 0.8f, tip.y + along.y * head * 0.8f), ImVec2(tip.x + out.x * head * 0.6f, tip.y + out.y * head * 0.6f),
                                ImVec2(tip.x - out.x * head * 0.6f, tip.y - out.y * head * 0.6f), ink);
        break;
    }
    case TopIcon::Grid: {
        // Four squares.
        const float k = r * 0.9f;
        const float g = r * 0.22f;
        for (int i = 0; i < 4; ++i) {
            const float x = (i % 2 == 0) ? c.x - k : c.x + g;
            const float y = (i < 2) ? c.y - k : c.y + g;
            draw->AddRectFilled(ImVec2(x, y), ImVec2(x + k - g, y + k - g), ink, 2.0f * scale);
        }
        break;
    }
    case TopIcon::Home: {
        // One big tile with two small ones beside it.
        draw->AddRectFilled(ImVec2(c.x - r * 1.1f, c.y - r * 0.75f), ImVec2(c.x + r * 0.15f, c.y + r * 0.75f), ink, 2.5f * scale);
        draw->AddRectFilled(ImVec2(c.x + r * 0.4f, c.y - r * 0.1f), ImVec2(c.x + r * 0.8f, c.y + r * 0.3f), ink, 1.5f * scale);
        draw->AddRectFilled(ImVec2(c.x + r * 0.95f, c.y - r * 0.1f), ImVec2(c.x + r * 1.35f, c.y + r * 0.3f), ink, 1.5f * scale);
        break;
    }
    case TopIcon::Package: {
        // A parcel (a cube seen from above) with a plus: add a game from a package.
        const ImVec2 o(c.x - r * 0.15f, c.y - r * 0.05f);
        const float w = r * 0.95f;
        const float h = r * 0.52f;
        const ImVec2 top(o.x, o.y - h * 2.0f), left(o.x - w, o.y - h), right(o.x + w, o.y - h), middle(o.x, o.y);
        const ImVec2 lowLeft(o.x - w, o.y + h * 1.3f), lowRight(o.x + w, o.y + h * 1.3f), bottom(o.x, o.y + h * 2.3f);
        const ImVec2 outline[6] = {top, right, lowRight, bottom, lowLeft, left};
        draw->AddPolyline(outline, 6, ink, ImDrawFlags_Closed, line);
        draw->AddLine(left, middle, ink, line);
        draw->AddLine(right, middle, ink, line);
        draw->AddLine(middle, bottom, ink, line);
        // The plus, on a disc cut out of the parcel's corner.
        const ImVec2 badge(c.x + r * 0.78f, c.y + r * 0.72f);
        const float b = r * 0.55f;
        draw->AddCircleFilled(badge, b + line, ImGui::GetColorU32(back));
        draw->AddCircleFilled(badge, b, ink);
        draw->AddLine(ImVec2(badge.x - b * 0.55f, badge.y), ImVec2(badge.x + b * 0.55f, badge.y), ImGui::GetColorU32(back), line);
        draw->AddLine(ImVec2(badge.x, badge.y - b * 0.55f), ImVec2(badge.x, badge.y + b * 0.55f), ImGui::GetColorU32(back), line);
        break;
    }
    case TopIcon::Tv: {
        // A screen on a small stand: TV mode.
        draw->AddRect(ImVec2(c.x - r * 1.2f, c.y - r * 0.85f), ImVec2(c.x + r * 1.2f, c.y + r * 0.6f), ink, 2.5f * scale, 0, line);
        draw->AddLine(ImVec2(c.x, c.y + r * 0.6f), ImVec2(c.x, c.y + r * 1.0f), ink, line);
        draw->AddLine(ImVec2(c.x - r * 0.55f, c.y + r * 1.05f), ImVec2(c.x + r * 0.55f, c.y + r * 1.05f), ink, line);
        break;
    }
    }
    return pressed && !disabled;
}

// A round avatar with the profile's first letter, its colour picked from the name.
inline void DrawProfileAvatar(const std::string& name, ImVec2 at, float size) {
    static const ImU32 colors[] = {IM_COL32(59, 130, 246, 255), IM_COL32(16, 185, 129, 255), IM_COL32(245, 158, 11, 255), IM_COL32(239, 68, 68, 255),
                                   IM_COL32(139, 92, 246, 255), IM_COL32(236, 72, 153, 255), IM_COL32(20, 184, 166, 255), IM_COL32(234, 88, 12, 255)};
    std::uint32_t hash = 2166136261u;
    for (const unsigned char c : name) hash = (hash ^ c) * 16777619u;
    const ImVec2 c(at.x + size * 0.5f, at.y + size * 0.5f);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddCircleFilled(c, size * 0.5f, colors[hash % std::size(colors)]);
    std::string letter = name.empty() ? std::string("?") : name.substr(0, 1);
    if (!name.empty() && (static_cast<unsigned char>(name[0]) & 0x80)) {
        std::size_t length = 1;  // a whole UTF-8 character
        while (length < name.size() && (static_cast<unsigned char>(name[length]) & 0xC0) == 0x80) ++length;
        letter = name.substr(0, length);
    } else if (!letter.empty()) {
        letter[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(letter[0])));
    }
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.95f * size / ImGui::GetFrameHeight());
    const ImVec2 text = ImGui::CalcTextSize(letter.c_str());
    draw->AddText(ImVec2(c.x - text.x * 0.5f, c.y - text.y * 0.5f), IM_COL32_WHITE, letter.c_str());
    ImGui::PopFont();
}

// A small chevron pointing down.
inline void Chevron(ImVec2 c, float size, ImU32 color) {
    const ImVec2 points[3] = {ImVec2(c.x - size, c.y - size * 0.45f), ImVec2(c.x, c.y + size * 0.5f), ImVec2(c.x + size, c.y - size * 0.45f)};
    ImGui::GetWindowDrawList()->AddPolyline(points, 3, color, ImDrawFlags_None, std::max(1.5f, 1.6f * ImGui::GetStyle().FontScaleDpi));
}

// Whether Escape, or the pad's back button (circle on a PlayStation pad), may close the
// dialog in front this frame: nothing is being typed or dragged, and no menu or list
// is open over the dialog (that one closes first). Worked out before each frame.
inline bool& BackAllowed() {
    static bool allowed = false;
    return allowed;
}

// Set to close the dialog in front as if back was pressed (TV mode's L1 leaves
// Settings that way). The dialog that takes it clears it.
inline bool& CloseFrontDialog() {
    static bool close = false;
    return close;
}

// Back was pressed for the dialog being drawn: it is the one in front.
inline bool BackPressed() {
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) || !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) return false;
    if (std::exchange(CloseFrontDialog(), false)) return true;
    return BackAllowed() && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false));
}

// A dialog's header: big title, a note under it, and a close button at the right. Returns true when closed:
// by the button, or by back (Escape, or circle on a pad) unless back is false (the dialog goes back a step itself).
inline bool DialogHeader(const char* title, const char* note, bool back = true) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float close = ImGui::GetFrameHeight();
    const float top = ImGui::GetCursorPosY();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.45f);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    if (note != nullptr && note[0] != 0) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x - close - ImGui::GetStyle().ItemSpacing.x);
        ImGui::TextColored(Dim, "%s", note);
        ImGui::PopTextWrapPos();
    }
    const float bottom = ImGui::GetCursorPosY();
    ImGui::SetCursorPos(ImVec2(ImGui::GetContentRegionMax().x - close, top));
    const bool pressed = ImGui::InvisibleButton("##close", ImVec2(close, close));
    const ImVec2 at = ImGui::GetItemRectMin();
    const ImVec2 end = ImGui::GetItemRectMax();
    auto* draw = ImGui::GetWindowDrawList();
    if (ImGui::IsItemHovered()) draw->AddRectFilled(at, end, ImGui::GetColorU32(ImGuiCol_ButtonHovered), close * 0.5f);
    const float inset = close * 0.32f;
    const ImU32 color = ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_Text : ImGuiCol_TextDisabled);
    draw->AddLine(ImVec2(at.x + inset, at.y + inset), ImVec2(end.x - inset, end.y - inset), color, 1.6f * scale);
    draw->AddLine(ImVec2(end.x - inset, at.y + inset), ImVec2(at.x + inset, end.y - inset), color, 1.6f * scale);
    ImGui::SetCursorPosY(std::max(bottom, top + close));
    ImGui::Spacing();
    return pressed || (back && BackPressed());
}

// Begins a dialog that fills a share of the launcher's window and draws its own header.
inline bool BeginDialog(const char* name) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * scale, 20.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * scale);
    const bool open = ImGui::BeginPopupModal(name, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    return open;
}

// Text cut to a width with an ellipsis.
inline std::string Elide(const std::string& text, float width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
    std::string cut = text;
    while (!cut.empty() && ImGui::CalcTextSize((cut + "...").c_str()).x > width) {
        cut.pop_back();
        while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80) cut.pop_back();
        if (!cut.empty() && static_cast<unsigned char>(cut.back()) >= 0xC0) cut.pop_back();
    }
    return cut + "...";
}

inline bool ContainsFolded(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    const auto fold = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
    std::string a(haystack.size(), ' '), b(needle.size(), ' ');
    std::transform(haystack.begin(), haystack.end(), a.begin(), fold);
    std::transform(needle.begin(), needle.end(), b.begin(), fold);
    return a.find(b) != std::string::npos;
}

inline ImVec4 GradeColor(TrophyGrade grade) {
    switch (grade) {
    case TrophyGrade::Platinum: return ImVec4(0.55f, 0.68f, 0.90f, 1.0f);
    case TrophyGrade::Gold: return ImVec4(0.89f, 0.70f, 0.25f, 1.0f);
    case TrophyGrade::Silver: return ImVec4(0.66f, 0.70f, 0.75f, 1.0f);
    case TrophyGrade::Bronze: return ImVec4(0.78f, 0.50f, 0.29f, 1.0f);
    }
    return ImVec4(1, 1, 1, 1);
}

// A trophy cup in the grade's colour, size by size, at the cursor. Hovering it names the grade.
inline void DrawTrophyCup(ImDrawList* draw, ImVec2 at, ImU32 color, float size) {
    const auto point = [&](float x, float y) { return ImVec2(at.x + x * size, at.y + y * size); };
    // Handles, then the bowl over them, the stem and a two-step base.
    draw->AddCircle(point(0.25f, 0.27f), size * 0.13f, color, 0, size * 0.075f);
    draw->AddCircle(point(0.75f, 0.27f), size * 0.13f, color, 0, size * 0.075f);
    draw->AddRectFilled(point(0.24f, 0.06f), point(0.76f, 0.50f), color, size * 0.26f, ImDrawFlags_RoundCornersBottom);
    draw->AddRectFilled(point(0.45f, 0.48f), point(0.55f, 0.70f), color);
    draw->AddRectFilled(point(0.33f, 0.68f), point(0.67f, 0.78f), color, size * 0.03f);
    draw->AddRectFilled(point(0.24f, 0.80f), point(0.76f, 0.93f), color, size * 0.03f);
    // A soft shine on the bowl.
    draw->AddRectFilled(point(0.33f, 0.12f), point(0.40f, 0.36f), ImGui::GetColorU32(ImVec4(1, 1, 1, 0.35f)), size * 0.035f);
}

inline void DrawTrophyCup(ImDrawList* draw, ImVec2 at, TrophyGrade grade, float size) {
    DrawTrophyCup(draw, at, ImGui::GetColorU32(GradeColor(grade)), size);
}

inline void TrophyIcon(TrophyGrade grade, float size) {
    DrawTrophyCup(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), grade, size);
    ImGui::Dummy(ImVec2(size, size));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T(TrophyGradeName(grade)));
}

inline std::string LocalDate(std::int64_t seconds) {
    const std::time_t time = static_cast<std::time_t>(seconds);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &time);
#else
    localtime_r(&time, &local);
#endif
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local);
    return text;
}

inline FolderPicker& Picker() {
    static FolderPicker picker;
    return picker;
}

inline std::string LanguageLabel(const std::string& language) {
    if (language.empty()) return T("Not set (English, United States)");
    if (language == "auto" || language == "AUTO" || language == "Auto") return T("Same as Windows");
    if (language == "launcher") {
        std::string name = CurrentLanguage();
        if (name == "en") name = "English";
        for (const auto& item : AvailableLanguages()) {
            if (item.code == CurrentLanguage()) name = item.name;
        }
        return Fmt(T("Same as launcher ({0})"), {name});
    }
    for (const auto& item : ConsoleLanguages()) {
        if (std::to_string(item.number) == language) return std::to_string(item.number) + " " + item.name;
    }
    return language;
}

struct Message {
    Message(ImVec4 color, std::string title, std::string text) : color(color), title(ReadableText(std::move(title))), text(ReadableText(std::move(text))) {}

    ImVec4 color;
    std::string title;
    std::string text;
};

}  // namespace app
