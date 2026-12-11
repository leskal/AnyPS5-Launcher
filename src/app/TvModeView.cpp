// TV mode: the launcher full screen and larger, for a controller from the couch. The Home row
// under a bar of tabs, the pad's buttons named along the bottom, a keyboard on screen for
// search. Trophies, Screenshots and Settings are the launcher's usual dialogs.

#include "app/LauncherApp.hpp"

#include <imgui_internal.h>

namespace app {

using namespace launcher;

namespace {

// TV mode lays the launcher out as if the screen were this many points tall: on a TV across
// the room, the usual sizes are too small to read.
constexpr float TvPoints = 720.0f;

// How the pad in hand names its buttons; Keyboard when no pad is plugged in.
enum class PadStyle { Keyboard, PlayStation, Xbox, Nintendo };

enum class PadButton { South, East, North, West, Shoulders };

PadStyle StyleOf(SDL_GamepadType type) {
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

std::string ClockText() {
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

// Drops the last character (a whole UTF-8 one).
void PopCharacter(std::string& text) {
    while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
    if (!text.empty()) text.pop_back();
}

// A button's mark, as the pad in hand prints it: the PlayStation shapes, letters on the
// others, a key's name on a keyboard. Returns how wide it is; with no draw list, only that.
float DrawPadButton(ImDrawList* draw, PadStyle style, PadButton button, ImVec2 at, float size, const char* keyName = nullptr) {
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
    if (button == PadButton::Shoulders) {
        const char* names[][2] = {{"", ""}, {"L1", "R1"}, {"LB", "RB"}, {"L", "R"}};
        const auto& pair = names[static_cast<int>(style)];
        const float left = chip(pair[0], at.x);
        return left + 4.0f * scale + chip(pair[1], at.x + left + 4.0f * scale);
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
        case PadButton::Shoulders: break;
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

}  // namespace

void LauncherApp::FocusLastItem() {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImGui::FocusWindow(window);
    ImGui::SetFocusID(ImGui::GetItemID(), window);
    ImGui::SetNavCursorVisibleAfterMove();
}

void LauncherApp::SetTvMode(bool on) {
    settings_.tvMode = on;
    draft_.tvMode = on;  // so an open Settings doesn't put it back on Save
    try {
        SaveSettings(settingsFile_, settings_);
    } catch (const std::exception&) {
    }
}

void LauncherApp::PrepareTvFrame() {
    // Back closes the dialog in front, unless something is being typed or dragged or a
    // menu is open over it: ImGui closes that menu with the same press.
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool menuOnTop = g.OpenPopupStack.Size > 0 &&
                           (g.OpenPopupStack.back().Window == nullptr || (g.OpenPopupStack.back().Window->Flags & ImGuiWindowFlags_Modal) == 0);
    BackAllowed() = g.ActiveId == 0 && g.NavLayer == ImGuiNavLayer_Main && !menuOnTop;

    if (settings_.tvMode != tvOn_) {
        tvOn_ = settings_.tvMode;
        SDL_SetWindowFullscreen(window_, tvOn_);
        focusTile_ = tvOn_;
        tvPendingTab_ = -1;
    }
    float zoom = 1.0f;
    if (tvOn_) {
        const float points = ImGui::GetIO().DisplaySize.y / baseScale_;
        // In steps of 5%: a window a pixel taller doesn't build every size again.
        zoom = std::round(std::clamp(points / TvPoints, 1.0f, 3.0f) * 20.0f) / 20.0f;
    }
    const float wanted = baseScale_ * zoom;
    if (std::abs(wanted - scale_) > 0.001f) {
        scale_ = wanted;
        ApplyCurrentTheme();
    }
}

int LauncherApp::TvTab() const {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.OpenPopupStack.Size == 0) return 0;
    // The dialogs are opened in the main window, so their ids are made there too.
    const ImGuiID first = g.OpenPopupStack[0].PopupId;
    if (first == ImGui::GetID("Trophies")) return 1;
    if (first == ImGui::GetID("Screenshots")) return 2;
    if (first == ImGui::GetID("Settings")) return 3;
    return 0;
}

void LauncherApp::OpenTvTab(int tab) {
    const auto* game = SelectedGame();
    if (tab == 1 && game != nullptr) OpenTrophies();
    if (tab == 2 && game != nullptr) OpenScreenshots(*game);
    if (tab == 3 && !session_ && !job_.Busy()) OpenSettings();
}

void LauncherApp::TvInput() {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const int depth = g.OpenPopupStack.Size;
    // The tab after the one just closed by L1 / R1. Still something open: it didn't close
    // (a picture is being looked at, say), so nothing more happens.
    if (tvPendingTab_ >= 0) {
        const int pending = std::exchange(tvPendingTab_, -1);
        if (depth == 0) {
            OpenTvTab(pending);
            return;
        }
    }
    if (depth == 0 && !ImGui::GetIO().WantTextInput) {
        // Nothing has the pad (a dialog that was open at the start has closed, Escape let go
        // of everything): it goes back to the selected game.
        if (g.NavWindow == nullptr || g.NavId == 0) focusTile_ = true;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false) || (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false))) openTvKeyboard_ = true;
        // Back on the Games tab clears the search.
        if (!search_.empty() && BackAllowed() && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
            search_.clear();
            focusTile_ = true;
        }
    }
    int step = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) step = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) step = -1;
    const int tab = TvTab();
    // Only from a tab itself, not with a menu or another dialog over it.
    if (step == 0 || depth != (tab == 0 ? 0 : 1)) return;
    if (tab == 3) {
        // Settings has pages of its own: L1 / R1 go through them.
        const int count = static_cast<int>(std::size(SettingsPages));
        int at = 0;
        for (int i = 0; i < count; ++i) {
            if (SettingsPages[i].page == settingsPage_) at = i;
        }
        settingsPage_ = SettingsPages[std::clamp(at + step, 0, count - 1)].page;
        return;
    }
    const int next = std::clamp(tab + step, 0, 3);
    if (next == tab) return;
    if (tab == 0) {
        OpenTvTab(next);
        return;
    }
    CloseFrontDialog() = true;  // the dialog closes as if back was pressed; the next tab opens after it
    if (next != 0) tvPendingTab_ = next;
}

void LauncherApp::DrawTvTopBar() {
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float height = ImGui::GetFrameHeight() * 1.5f;
    const float top = ImGui::GetCursorPosY();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float right = ImGui::GetContentRegionMax().x;
    auto* draw = ImGui::GetWindowDrawList();
    const int current = TvTab();
    const bool noGame = SelectedGame() == nullptr;

    // Left: the tabs, the one in front underlined.
    ImGui::PushFont(nullptr, style.FontSizeBase * 1.3f);
    const char* names[] = {T("Games"), T("Trophies"), T("Screenshots"), T("Settings")};
    float x = ImGui::GetCursorPosX() + 8.0f * s;
    for (int i = 0; i < 4; ++i) {
        const ImVec2 text = ImGui::CalcTextSize(names[i]);
        const bool off = (i == 1 || i == 2) ? noGame : i == 3 ? (session_ != nullptr || job_.Busy()) : false;
        ImGui::SetCursorPos(ImVec2(x - 8.0f * s, top));
        ImGui::PushID(i);
        ImGui::BeginDisabled(off);
        const bool pressed = ImGui::InvisibleButton("tab", ImVec2(text.x + 16.0f * s, height));
        ImGui::EndDisabled();
        const bool hovered = ImGui::IsItemHovered();
        const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
        ImGui::PopID();
        const ImVec2 at(origin.x + (x - ImGui::GetCursorStartPos().x), origin.y + (height - text.y) * 0.5f);
        if (focused) draw->AddRect(ImVec2(at.x - 8.0f * s, origin.y + 2.0f * s), ImVec2(at.x + text.x + 8.0f * s, origin.y + height - 2.0f * s), ImGui::GetColorU32(Accent), 10.0f * s, 0, 2.0f * s);
        const ImVec4 ink = off ? style.Colors[ImGuiCol_TextDisabled] : (i == current || hovered || focused) ? style.Colors[ImGuiCol_Text] : Dim;
        draw->AddText(at, ImGui::GetColorU32(ink), names[i]);
        if (i == current) draw->AddRectFilled(ImVec2(at.x, at.y + text.y + 4.0f * s), ImVec2(at.x + text.x, at.y + text.y + 7.0f * s), ImGui::GetColorU32(Accent), 2.0f * s);
        if (pressed && i != current && current == 0) OpenTvTab(i);
        x += text.x + 30.0f * s;
    }
    ImGui::PopFont();

    // What is searched for, with an x to clear it.
    if (!search_.empty()) {
        ImGui::SetCursorPos(ImVec2(x, top + (height - ImGui::GetTextLineHeight()) * 0.5f - 2.0f * s));
        const std::string label = T("Search: ") + search_ + "   x";
        Pill(label.c_str(), Accent);
        if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemClicked()) search_.clear();
    }

    // Right: leave TV mode, the profile, the time, the pad in hand.
    const float icon = ImGui::GetFrameHeight() * 1.2f;
    float edge = right - icon;
    ImGui::SetCursorPos(ImVec2(edge, top + (height - icon) * 0.5f));
    if (IconButton("leave-tv", TopIcon::Tv, T("Leave TV mode (F11)"), false)) SetTvMode(false);
    edge -= ProfileSelectorWidth() + 14.0f * s;
    ImGui::SetCursorPos(ImVec2(edge, top + (height - icon) * 0.5f));
    DrawProfileSelector();
    const std::string clock = ClockText();
    ImGui::PushFont(nullptr, style.FontSizeBase * 1.1f);
    const ImVec2 clockSize = ImGui::CalcTextSize(clock.c_str());
    edge -= clockSize.x + 22.0f * s;
    const float textY = origin.y + (height - clockSize.y) * 0.5f;
    const float startX = origin.x - ImGui::GetCursorStartPos().x;
    draw->AddText(ImVec2(startX + edge, textY), ImGui::GetColorU32(ImGuiCol_Text), clock.c_str());
    RefreshPads();
    if (!pads_.empty()) {
        SDL_Gamepad* pad = pads_.begin()->second;
        int percent = -1;
        SDL_GetGamepadPowerInfo(pad, &percent);
        std::string label = PadTypeName(SDL_GetGamepadType(pad));
        if (percent >= 0) label += "  \xC2\xB7  " + std::to_string(percent) + "%";
        const ImVec2 size = ImGui::CalcTextSize(label.c_str());
        edge -= size.x + 22.0f * s;
        draw->AddText(ImVec2(startX + edge, textY), ImGui::GetColorU32(Dim), label.c_str());
        const float u = ImGui::GetFontSize() * 0.55f;
        edge -= u * 2.0f + 8.0f * s;
        DrawDetailGlyph(draw, DetailGlyph::Pad, ImVec2(startX + edge + u, origin.y + height * 0.5f), u, ImGui::GetColorU32(Dim));
    }
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(ImGui::GetCursorStartPos().x, top + height + style.ItemSpacing.y));
    if (!settingsError_.empty()) ImGui::TextColored(Red, T("Settings: %s"), settingsError_.c_str());
    if (!profileError_.empty()) ImGui::TextColored(Red, T("Profile: %s"), profileError_.c_str());
    // Dialogs and the game menu fit between the tab bar and the hints.
    tvTop_ = origin.y + height + 8.0f * s;
    tvBottom_ = viewport->WorkPos.y + viewport->WorkSize.y - TvHintHeight();
}

float LauncherApp::TvHintHeight() const { return ImGui::GetFrameHeight() * 1.9f; }

void LauncherApp::DrawTvHints() {
    struct Hint {
        PadButton button;
        const char* label;
        const char* key = nullptr;  // the keyboard's key for it, when not the usual one
    };
    std::vector<Hint> hints;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const int depth = g.OpenPopupStack.Size;
    const ImGuiWindow* front = depth > 0 ? g.OpenPopupStack.back().Window : nullptr;
    const bool dialog = front != nullptr && (front->Flags & ImGuiWindowFlags_Modal) != 0;
    if (tvKeyboardOpen_) {
        hints = {{PadButton::South, T("Type")}, {PadButton::West, T("Delete"), "Backspace"}, {PadButton::North, T("Space"), "Space"}, {PadButton::East, T("Done")}};
    } else if (depth == 0) {
        if (const auto* game = SelectedGame(); game != nullptr && !IsRunning(*game)) {
            if (PlayBlocker(*game).empty()) hints.push_back({PadButton::South, T("Play")});
            else if (InstallFor(*game) == nullptr && NeedsSelfConversion(*game) && !job_.Busy()) hints.push_back({PadButton::South, T("Convert to ELF")});
            else if (InstallFor(*game) == nullptr && InstallBlocker(*game).empty()) hints.push_back({PadButton::South, T("Install")});
            hints.push_back({PadButton::North, T("Actions")});
        }
        hints.push_back({PadButton::West, T("Search")});
        if (!search_.empty()) hints.push_back({PadButton::East, T("Clear search")});
        hints.push_back({PadButton::Shoulders, T("Tabs")});
    } else if (!dialog) {
        hints = {{PadButton::South, T("Select")}, {PadButton::East, T("Close")}};
    } else {
        hints = {{PadButton::South, T("Select")}, {PadButton::East, T("Back")}};
        const int tab = TvTab();
        if (depth == 1 && tab == 3) hints.push_back({PadButton::Shoulders, T("Pages")});
        else if (depth == 1 && tab != 0) hints.push_back({PadButton::Shoulders, T("Tabs")});
    }
    PadStyle style = PadStyle::Keyboard;
    if (!pads_.empty()) style = StyleOf(SDL_GetGamepadType(pads_.begin()->second));
    // A keyboard has no keys for the tabs (click them instead), and types on the on-screen keyboard itself.
    if (style == PadStyle::Keyboard) {
        std::erase_if(hints, [&](const Hint& hint) { return hint.button == PadButton::Shoulders || (tvKeyboardOpen_ && hint.button == PadButton::South); });
    }

    // Over everything, dialogs included, along the bottom; laid out from the right.
    const float s = scale_;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    auto* draw = ImGui::GetForegroundDrawList();
    const float height = TvHintHeight();
    const ImVec2 end(viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y);
    const ImVec2 start(viewport->WorkPos.x, end.y - height);
    const ImU32 clear = ImGui::GetColorU32(Fade(WindowColor, 0.0f));
    const ImU32 solid = ImGui::GetColorU32(Fade(WindowColor, 0.9f));
    draw->AddRectFilledMultiColor(start, end, clear, clear, solid, solid);
    const float glyph = ImGui::GetFontSize() * 1.4f;
    const float y = end.y - (height + glyph) * 0.5f;
    // Measure first: the row ends at the right margin.
    float width = 0.0f;
    std::vector<float> glyphWidths;
    for (const auto& hint : hints) {
        const float w = DrawPadButton(nullptr, style, hint.button, ImVec2(0, 0), glyph, hint.key);
        glyphWidths.push_back(w);
        width += w + 8.0f * s + ImGui::CalcTextSize(hint.label).x + 26.0f * s;
    }
    float x = end.x - 28.0f * s - width + 26.0f * s;
    for (std::size_t i = 0; i < hints.size(); ++i) {
        DrawPadButton(draw, style, hints[i].button, ImVec2(x, y), glyph, hints[i].key);
        x += glyphWidths[i] + 8.0f * s;
        draw->AddText(ImVec2(x, y + (glyph - ImGui::GetFontSize()) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), hints[i].label);
        x += ImGui::CalcTextSize(hints[i].label).x + 26.0f * s;
    }
}

void LauncherApp::DrawTvKeyboard() {
    if (openTvKeyboard_) {
        ImGui::OpenPopup("##tv-keyboard");
        openTvKeyboard_ = false;
    }
    tvKeyboardOpen_ = false;
    const float s = scale_;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float width = std::min(viewport->WorkSize.x * 0.72f, 900.0f * s);
    ImGui::SetNextWindowPos(ImVec2(viewport->GetCenter().x, tvBottom_ - 12.0f * s), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f * s, 18.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f * s);
    const bool open = ImGui::BeginPopupModal("##tv-keyboard", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    if (!open) return;
    tvKeyboardOpen_ = true;
    // Ask the system for typed text, as a text field does (SDL sends none otherwise).
    ImGuiContext& g = *ImGui::GetCurrentContext();
    g.PlatformImeData.WantTextInput = true;
    g.PlatformImeData.ViewportId = ImGui::GetMainViewport()->ID;
    const auto& style = ImGui::GetStyle();
    auto* draw = ImGui::GetWindowDrawList();
    const std::string before = search_;
    bool done = false;

    // The field: what is typed so far, and a caret.
    {
        const float h = ImGui::GetFrameHeight() * 1.4f;
        const float w = ImGui::GetContentRegionAvail().x;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(w, h));
        draw->AddRectFilled(at, ImVec2(at.x + w, at.y + h), ImGui::GetColorU32(ImGuiCol_FrameBg), h * 0.5f);
        draw->AddRect(at, ImVec2(at.x + w, at.y + h), ImGui::GetColorU32(Accent), h * 0.5f, 0, 2.0f * s);
        ImGui::PushFont(nullptr, style.FontSizeBase * 1.15f);
        const float textX = at.x + h * 0.45f;
        const float textY = at.y + (h - ImGui::GetFontSize()) * 0.5f;
        if (search_.empty()) {
            draw->AddText(ImVec2(textX, textY), ImGui::GetColorU32(Dim), T("Search games"));
        } else {
            const std::string shown = Elide(search_, w - h);
            draw->AddText(ImVec2(textX, textY), ImGui::GetColorU32(ImGuiCol_Text), shown.c_str());
            const float caret = textX + ImGui::CalcTextSize(shown.c_str()).x + 2.0f * s;
            draw->AddLine(ImVec2(caret, textY), ImVec2(caret, textY + ImGui::GetFontSize()), ImGui::GetColorU32(ImGuiCol_Text), 1.5f * s);
        }
        ImGui::PopFont();
    }
    {
        std::size_t matches = 0;
        for (const auto& game : result_.games) {
            if (ContainsFolded(game.metadata.name, search_) || ContainsFolded(game.metadata.titleId, search_)) ++matches;
        }
        const std::string line = search_.empty()   ? std::string(T("Type with the pad, or the keyboard."))
                                 : matches == 0   ? std::string(T("No game matches"))
                                 : matches == 1   ? std::string(T("1 game matches"))
                                                  : Fmt(T("{0} games match"), {std::to_string(matches)});
        ImGui::TextColored(Dim, "%s", line.c_str());
    }
    ImGui::Dummy(ImVec2(0, 4.0f * s));

    // The keys: ten to a row.
    const float gap = 6.0f * s;
    const float keyWidth = (ImGui::GetContentRegionAvail().x - gap * 9.0f) / 10.0f;
    const float keyHeight = ImGui::GetFrameHeight() * 1.25f;
    const auto key = [&](const char* id, const char* label, int span) {
        const float w = keyWidth * static_cast<float>(span) + gap * static_cast<float>(span - 1);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, keyHeight));
        const bool lit = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
        draw->AddRectFilled(at, ImVec2(at.x + w, at.y + keyHeight), ImGui::GetColorU32(lit ? Accent : Fade(style.Colors[ImGuiCol_Text], 0.08f)), 8.0f * s);
        const ImVec2 t = ImGui::CalcTextSize(label);
        draw->AddText(ImVec2(at.x + (w - t.x) * 0.5f, at.y + (keyHeight - t.y) * 0.5f), lit ? IM_COL32_WHITE : ImGui::GetColorU32(ImGuiCol_Text), label);
        return pressed;
    };
    const char* rows[] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
    for (int row = 0; row < 4; ++row) {
        const std::string letters = rows[row];
        for (std::size_t i = 0; i < letters.size(); ++i) {
            if (i > 0) ImGui::SameLine();
            const char label[2] = {letters[i], 0};
            if (key(label, label, 1)) search_ += letters[i];
            if (row == 1 && i == 0 && ImGui::IsWindowAppearing()) FocusLastItem();  // the pad starts on q
        }
        if (row == 2) {
            ImGui::SameLine();
            if (key("##delete", "<-", 1)) PopCharacter(search_);
        }
        if (row == 3) {
            ImGui::SameLine();
            if (key("##space", T("space"), 2)) search_ += ' ';
            ImGui::SameLine();
            if (key("##done", T("Done"), 1)) done = true;
        }
    }
    ImGui::PopStyleVar();

    // The pad's other buttons, and a real keyboard (it types; it doesn't move between keys).
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) PopCharacter(search_);
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp)) search_ += ' ';
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) || BackPressed()) done = true;
    auto& io = ImGui::GetIO();
    for (const ImWchar c : io.InputQueueCharacters) {
        if (c < 0x20 || c == 0x7F) continue;
        char text[5] = {};
        ImTextCharToUtf8(text, c);
        search_ += text;
    }
    io.InputQueueCharacters.resize(0);

    // The row keeps a game that matches selected.
    if (search_ != before) {
        const auto* selected = SelectedGame();
        if (selected == nullptr || (!ContainsFolded(selected->metadata.name, search_) && !ContainsFolded(selected->metadata.titleId, search_))) {
            for (const auto& game : result_.games) {
                if (ContainsFolded(game.metadata.name, search_) || ContainsFolded(game.metadata.titleId, search_)) {
                    selected_ = ToUtf8(game.location);
                    break;
                }
            }
        }
    }
    if (done) {
        focusTile_ = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace app
