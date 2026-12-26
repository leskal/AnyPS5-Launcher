// TV mode: the launcher full screen and larger, for a controller from the couch. The Home row
// under a bar of tabs, the pad's buttons named along the bottom, a keyboard on screen for
// search. Trophies, Screenshots and Settings are the launcher's usual dialogs.

#include "app/LauncherApp.hpp"
#include "app/PadGlyphs.hpp"

#include <imgui_internal.h>

namespace app {

using namespace launcher;

namespace {

// TV mode lays the launcher out as if the screen were this many points tall: on a TV across
// the room, the usual sizes are too small to read.
constexpr float TvPoints = 720.0f;

// Drops the last character (a whole UTF-8 one).
void PopCharacter(std::string& text) {
    while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
    if (!text.empty()) text.pop_back();
}

}  // namespace

void LauncherApp::FocusLastItem() {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImGui::FocusWindow(window);
    ImGui::SetFocusID(ImGui::GetItemID(), window);
    // A dialog that just opened was about to put it on its first item.
    ImGuiContext& g = *ImGui::GetCurrentContext();
    g.NavInitRequest = false;
    g.NavInitResult.ID = 0;
    ImGui::SetNavCursorVisibleAfterMove();
}

void LauncherApp::HomeSpotHere(HomeRow row) {
    if ((ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0) return;
    const ImGuiID id = ImGui::GetItemID();
    if (homeTarget_ == id) {
        homeTarget_ = 0;
        FocusLastItem();
    }
    homeSpots_.push_back({row, id, (ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f});
}

void LauncherApp::MoveHomeFocus() {
    std::vector<HomeSpot> spots;
    std::swap(spots, homeSpots_);
    homeTarget_ = 0;  // it wasn't drawn: gone
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const auto here = std::find_if(spots.begin(), spots.end(), [&](const HomeSpot& spot) { return spot.id == g.NavId; });
    homeRow_ = here == spots.end() || !ImGui::GetIO().NavVisible ? HomeRow::None : here->row;
    if (homeRow_ == HomeRow::None || g.OpenPopupStack.Size > 0 || g.ActiveId != 0) return;

    // Where each direction leads from here: along the row, or to the nearest spot of the next row.
    const HomeSpot* left = nullptr;
    const HomeSpot* right = nullptr;
    HomeRow above = HomeRow::None;
    HomeRow below = HomeRow::None;
    for (const auto& spot : spots) {
        if (spot.row == here->row) {
            if (spot.x < here->x && (left == nullptr || spot.x > left->x)) left = &spot;
            if (spot.x > here->x && (right == nullptr || spot.x < right->x)) right = &spot;
        } else if (spot.row < here->row) {
            above = std::max(above, spot.row);
        } else if (below == HomeRow::None || spot.row < below) {
            below = spot.row;
        }
    }
    const auto nearest = [&](HomeRow row) {
        const HomeSpot* best = nullptr;
        // Coming up to the main button's row: the button itself, however far to the right the card was.
        const bool first = row == HomeRow::Main && here->row > row;
        for (const auto& spot : spots) {
            if (spot.row == row && (best == nullptr || (first ? spot.x < best->x : std::abs(spot.x - here->x) < std::abs(best->x - here->x)))) best = &spot;
        }
        return best;
    };
    const HomeSpot* up = nearest(above);
    const HomeSpot* down = nearest(below);
    const auto direction = [&](const HomeSpot* spot, std::initializer_list<ImGuiKey> keys) {
        // ImGui's own moves would go elsewhere with the same press; in TV mode not even at the edges.
        if (spot == nullptr && !tvOn_) return;
        for (const ImGuiKey key : keys) {
            if (spot != nullptr && ImGui::IsKeyPressed(key)) homeTarget_ = spot->id;
            ImGui::SetKeyOwner(key, here->id);
        }
    };
    direction(up, {ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp});
    direction(down, {ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown});
    if (homeRow_ == HomeRow::Games) return;  // the row of games moves along itself
    direction(left, {ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft});
    direction(right, {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight});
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
    // Square is Search here: holding it doesn't also pick between windows, as it does in ImGui.
    ImGui::GetCurrentContext()->ConfigNavWindowingWithGamepad = false;
    // Back closes the dialog in front, unless something is being typed or dragged or a
    // menu is open over it: ImGui closes that menu with the same press.
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool menuOnTop = g.OpenPopupStack.Size > 0 &&
                           (g.OpenPopupStack.back().Window == nullptr || (g.OpenPopupStack.back().Window->Flags & ImGuiWindowFlags_Modal) == 0);
    BackAllowed() = g.ActiveId == 0 && !padTaken_ && g.NavLayer == ImGuiNavLayer_Main && !menuOnTop;

    if (settings_.tvMode != tvOn_) {
        tvOn_ = settings_.tvMode;
        SDL_SetWindowFullscreen(window_, tvOn_);
        focusTile_ = tvOn_;
        tvFieldOpen_ = tvKeyboardOpen_ = false;  // the keyboards on screen aren't drawn outside it, so they would never let go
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

void LauncherApp::ReadTvPads() {
    if (!tvOn_ || !launcherPads_) return;
    auto& io = ImGui::GetIO();
    ImGuiContext& g = *ImGui::GetCurrentContext();
    // ImGui moves with the d-pad only, and scrolls with the left stick. What its backend just
    // queued for these is dropped, and the d-pad's keys are sent from both.
    const auto ours = [](ImGuiKey key) { return (key >= ImGuiKey_GamepadDpadLeft && key <= ImGuiKey_GamepadDpadDown) || (key >= ImGuiKey_GamepadLStickLeft && key <= ImGuiKey_GamepadRStickDown); };
    for (int i = g.InputEventsQueue.Size - 1; i >= 0; --i) {
        const auto& event = g.InputEventsQueue[i];
        if (event.Type == ImGuiInputEventType_Key && ours(event.Key.Key)) g.InputEventsQueue.erase(&g.InputEventsQueue[i]);
    }
    bool left = false, right = false, up = false, down = false;
    float scroll = 0.0f;
    for (const auto& [id, pad] : pads_) {
        const auto axis = [pad = pad](SDL_GamepadAxis which) { return static_cast<float>(SDL_GetGamepadAxis(pad, which)) / 32767.0f; };
        const float x = axis(SDL_GAMEPAD_AXIS_LEFTX);
        const float y = axis(SDL_GAMEPAD_AXIS_LEFTY);
        // Half way over, and only the way it leans most: a stick pushed right isn't also down.
        const bool sideways = std::abs(x) > std::abs(y);
        left |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || (sideways && x < -0.5f);
        right |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || (sideways && x > 0.5f);
        up |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP) || (!sideways && y < -0.5f);
        down |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || (!sideways && y > 0.5f);
        const float turn = axis(SDL_GAMEPAD_AXIS_RIGHTY);
        if (std::abs(turn) > 0.2f && std::abs(turn) > std::abs(scroll)) scroll = turn;
    }
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, left);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, right);
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, up);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, down);
    for (int key = ImGuiKey_GamepadLStickLeft; key <= ImGuiKey_GamepadLStickDown; ++key) io.AddKeyAnalogEvent(static_cast<ImGuiKey>(key), false, 0.0f);
    // Held, it keeps the launcher drawing (nothing else listens to these two).
    io.AddKeyAnalogEvent(ImGuiKey_GamepadRStickUp, scroll < 0.0f, std::max(0.0f, -scroll));
    io.AddKeyAnalogEvent(ImGuiKey_GamepadRStickDown, scroll > 0.0f, std::max(0.0f, scroll));
    // The list or page the pad is in, or the nearest around it that scrolls.
    if (scroll != 0.0f && !padTaken_ && !padTesting_) {
        ImGuiWindow* window = g.NavWindow;
        while (window != nullptr && window->ScrollMax.y <= 0.0f && (window->Flags & ImGuiWindowFlags_ChildWindow) != 0) window = window->ParentWindow;
        if (window != nullptr && window->ScrollMax.y > 0.0f && (window->Flags & ImGuiWindowFlags_NoScrollWithMouse) == 0) {
            ImGui::SetScrollY(window, window->Scroll.y + scroll * std::abs(scroll) * ImGui::GetFontSize() * 70.0f * std::min(io.DeltaTime, 0.05f));
        }
    }
}

int LauncherApp::TvTab() const {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.OpenPopupStack.Size == 0) return 0;
    // The dialog is opened in the main window, so its id is made there too.
    return g.OpenPopupStack[0].PopupId == ImGui::GetID("Settings") ? 1 : 0;
}

void LauncherApp::TvInput() {
    if (padTaken_ || padTesting_) return;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const int depth = g.OpenPopupStack.Size;
    if (depth == 0 && !ImGui::GetIO().WantTextInput) {
        // Nothing has the pad (a dialog that was open at the start has closed, Escape let go
        // of everything), or back left the view for the window around it, which has nothing to
        // move to: it goes back to the selected game.
        const bool outside = std::any_of(g.Windows.begin(), g.Windows.end(), [&](const ImGuiWindow* window) { return window->ParentWindow == g.NavWindow && window->ChildId == g.NavId; });
        if (g.NavWindow == nullptr || g.NavId == 0 || outside) focusTile_ = true;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false) || (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false))) openTvKeyboard_ = true;
        // Back on the row of games clears the search (elsewhere on the view it goes to the row).
        if (!search_.empty() && homeRow_ == HomeRow::Games && BackAllowed() && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
            search_.clear();
            focusTile_ = true;
        }
    }
    int step = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) step = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) step = -1;
    const int tab = TvTab();
    // L2 / R2 go through Settings' pages.
    int page = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR2, false)) page = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadL2, false)) page = -1;
    if (page != 0 && tab == 1 && depth == 1) {
        const int count = static_cast<int>(std::size(SettingsPages));
        int at = 0;
        for (int i = 0; i < count; ++i) {
            if (SettingsPages[i].page == settingsPage_) at = i;
        }
        settingsPage_ = SettingsPages[std::clamp(at + page, 0, count - 1)].page;
        focusSettingsPage_ = true;
        return;
    }
    // Only from a tab itself, not with a menu or another dialog over it. Settings closes as if back was pressed.
    if (depth != tab) return;
    if (tab == 0 && step > 0 && !session_ && !job_.Busy()) OpenSettings();
    if (tab == 1 && step < 0) CloseFrontDialog() = true;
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

    // Left: the tabs, the one in front underlined.
    ImGui::PushFont(nullptr, style.FontSizeBase * 1.3f);
    const char* names[] = {T("Games"), T("Settings")};
    float x = ImGui::GetCursorPosX() + 8.0f * s;
    for (int i = 0; i < 2; ++i) {
        const ImVec2 text = ImGui::CalcTextSize(names[i]);
        const bool off = i == 1 && (session_ != nullptr || job_.Busy());
        ImGui::SetCursorPos(ImVec2(x - 8.0f * s, top));
        ImGui::PushID(i);
        ImGui::BeginDisabled(off);
        const bool pressed = ImGui::InvisibleButton("tab", ImVec2(text.x + 16.0f * s, height));
        ImGui::EndDisabled();
        const bool hovered = ImGui::IsItemHovered();
        const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
        HomeSpotHere(HomeRow::Tabs);
        ImGui::PopID();
        const ImVec2 at(origin.x + (x - ImGui::GetCursorStartPos().x), origin.y + (height - text.y) * 0.5f);
        if (focused) draw->AddRect(ImVec2(at.x - 8.0f * s, origin.y + 2.0f * s), ImVec2(at.x + text.x + 8.0f * s, origin.y + height - 2.0f * s), ImGui::GetColorU32(Accent), 10.0f * s, 0, 2.0f * s);
        const ImVec4 ink = off ? style.Colors[ImGuiCol_TextDisabled] : (i == current || hovered || focused) ? style.Colors[ImGuiCol_Text] : Dim;
        draw->AddText(at, ImGui::GetColorU32(ink), names[i]);
        if (i == current) draw->AddRectFilled(ImVec2(at.x, at.y + text.y + 4.0f * s), ImVec2(at.x + text.x, at.y + text.y + 7.0f * s), ImGui::GetColorU32(Accent), 2.0f * s);
        if (pressed && i == 1 && current == 0) OpenSettings();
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
    HomeSpotHere(HomeRow::Tabs);
    if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
        const ImVec2 low = ImGui::GetItemRectMin();
        const ImVec2 high = ImGui::GetItemRectMax();
        draw->AddCircle(ImVec2((low.x + high.x) * 0.5f, (low.y + high.y) * 0.5f), (high.x - low.x) * 0.5f + 2.0f * s, ImGui::GetColorU32(Accent), 0, 2.0f * s);
    }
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

void LauncherApp::DrawTvQuickMenu() {
    if (std::exchange(openTvMenu_, false)) ImGui::OpenPopup("tv-menu");
    if (!ImGui::IsPopupOpen("tv-menu")) return;
    const float s = scale_;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(360.0f * s, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * s, 12.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 18.0f * s);
    const bool open = ImGui::BeginPopup("tv-menu", ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    if (!open) return;
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.2f);
    const std::string busy = session_ || job_.Busy() ? T("Not while a game runs or a task is busy") : "";
    if (MenuRow(T("Search games"), MenuGlyph::Search)) openTvKeyboard_ = true;
    if (MenuRow(Fmt(T("Profile: {0}"), {layout_.profile}).c_str(), MenuGlyph::Person, session_ ? T("The profile can't change while a game runs") : "")) openProfileMenu_ = true;
    if (MenuRow(T("Controllers"), MenuGlyph::Pad, busy)) {
        settingsPage_ = SettingsPage::Controls;
        OpenSettings();
    }
    if (MenuRow(T("Settings"), MenuGlyph::Sliders, busy)) OpenSettings();
    MenuDivider();
    if (MenuRow(T("Leave TV mode"), MenuGlyph::Tv)) SetTvMode(false);
    if (MenuRow(T("Close the launcher"), MenuGlyph::Power) && CloseRequested()) quitRequested_ = true;
    ImGui::PopFont();
    // Options again closes it.
    if (!ImGui::IsWindowAppearing() && ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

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
    if (tvKeyboardOpen_ || tvFieldOpen_) {
        hints = {{PadButton::South, T("Type")}, {PadButton::West, T("Delete"), "Backspace"}, {PadButton::North, T("Space"), "Space"}, {PadButton::East, T("Done")}};
    } else if (padTesting_) {
        hints = {{PadButton::East, T("Stop test")}};
    } else if (depth == 0) {
        const auto* game = SelectedGame();
        if (homeRow_ != HomeRow::Games && homeRow_ != HomeRow::None) {
            hints.push_back({PadButton::South, T("Select")});
            hints.push_back({PadButton::East, T("Back")});
        } else if (game != nullptr && !IsRunning(*game)) {
            if (PlayBlocker(*game).empty()) hints.push_back({PadButton::South, T("Play")});
            else if (InstallFor(*game) == nullptr && NeedsSelfConversion(*game) && !job_.Busy()) hints.push_back({PadButton::South, T("Convert to ELF")});
            else if (InstallFor(*game) == nullptr && InstallBlocker(*game).empty()) hints.push_back({PadButton::South, T("Install")});
        }
        if (game != nullptr) hints.push_back({PadButton::North, T("Actions")});
        hints.push_back({PadButton::West, T("Search")});
        if (!search_.empty() && homeRow_ == HomeRow::Games) hints.push_back({PadButton::East, T("Clear search")});
        hints.push_back({PadButton::Shoulders, T("Tabs")});
        hints.push_back({PadButton::Options, T("Menu")});
    } else if (!dialog) {
        hints = {{PadButton::South, T("Select")}, {PadButton::East, T("Close")}};
    } else {
        hints = {{PadButton::South, T("Select")}, {PadButton::East, T("Back")}};
        const int tab = TvTab();
        if (depth == 1 && tab == 1) hints.push_back({PadButton::Triggers, T("Pages")});
        if (depth == 1 && tab == 1) hints.push_back({PadButton::Shoulders, T("Tabs")});
    }
    PadStyle style = PadStyle::Keyboard;
    if (!pads_.empty()) style = StyleOf(SDL_GetGamepadType(pads_.begin()->second));
    // A keyboard has no keys for the tabs and the menu (click them instead), and types on the on-screen keyboard itself.
    if (style == PadStyle::Keyboard) {
        std::erase_if(hints, [&](const Hint& hint) { return hint.button == PadButton::Shoulders || hint.button == PadButton::Triggers || hint.button == PadButton::Options || (tvKeyboardOpen_ && hint.button == PadButton::South); });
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

float LauncherApp::TvKeysHeight() const { return ImGui::GetFrameHeight() * 1.25f * 5.0f + 6.0f * scale_ * 4.0f; }

LauncherApp::TvKey LauncherApp::DrawTvKeys(ImDrawList* draw, ImVec2 at, float width, bool input, std::string& text) {
    // Five rows, ten key widths each.
    struct Key {
        enum Kind { Character, Delete, Shift, Symbols, Space, Done } kind;
        char character;
        int span;
    };
    std::vector<std::vector<Key>> rows;
    const char* letters[] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm-."};
    const char* symbols[] = {"1234567890", ":\\/_.,;'\"!", "@#$%&*()+", "?=[]{}|~^"};
    for (int row = 0; row < 4; ++row) {
        rows.emplace_back();
        if (row == 3) rows.back().push_back({Key::Shift, 0, 1});
        for (const char* c = (tvSymbols_ ? symbols : letters)[row]; *c != 0; ++c) {
            rows.back().push_back({Key::Character, tvShift_ && !tvSymbols_ ? static_cast<char>(std::toupper(static_cast<unsigned char>(*c))) : *c, 1});
        }
        if (row == 2) rows.back().push_back({Key::Delete, 0, 1});
    }
    rows.push_back({{Key::Symbols, 0, 2}, {Key::Space, 0, 5}, {Key::Done, 0, 3}});

    // The key at a place on a row, and where that key starts.
    const auto keyAt = [&](int row, int column) {
        int start = 0;
        const auto& keys = rows[static_cast<std::size_t>(row)];
        for (std::size_t i = 0; i < keys.size(); ++i) {
            if (column < start + keys[i].span || i + 1 == keys.size()) return std::pair{i, start};
            start += keys[i].span;
        }
        return std::pair{std::size_t{0}, 0};
    };
    bool press = false;
    if (input) {
        const auto pressed = [](ImGuiKey pad, ImGuiKey stick) { return ImGui::IsKeyPressed(pad) || ImGui::IsKeyPressed(stick); };
        // Round the edges: from q left is p.
        if (pressed(ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp)) tvKeyRow_ = (tvKeyRow_ + 4) % 5;
        if (pressed(ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown)) tvKeyRow_ = (tvKeyRow_ + 1) % 5;
        const auto [index, start] = keyAt(tvKeyRow_, tvKeyColumn_);
        if (pressed(ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft)) tvKeyColumn_ = (start + 9) % 10;
        if (pressed(ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight)) tvKeyColumn_ = (start + rows[static_cast<std::size_t>(tvKeyRow_)][index].span) % 10;
        press = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown);
    }

    const float s = scale_;
    const float gap = 6.0f * s;
    const float keyWidth = (width - gap * 9.0f) / 10.0f;
    const float keyHeight = ImGui::GetFrameHeight() * 1.25f;
    const ImVec4 ink = ImGui::GetStyle().Colors[ImGuiCol_Text];
    const std::size_t focused = keyAt(tvKeyRow_, tvKeyColumn_).first;
    std::optional<Key> chosen;
    for (int row = 0; row < 5; ++row) {
        float x = at.x;
        const float y = at.y + static_cast<float>(row) * (keyHeight + gap);
        const auto& keys = rows[static_cast<std::size_t>(row)];
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const auto& key = keys[i];
            const ImVec2 start(x, y);
            const ImVec2 end(x + keyWidth * static_cast<float>(key.span) + gap * static_cast<float>(key.span - 1), y + keyHeight);
            x = end.x + gap;
            const bool hovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(start, end);
            const bool lit = hovered || (row == tvKeyRow_ && i == focused && !pads_.empty());
            if (input && ((press && row == tvKeyRow_ && i == focused) || (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)))) chosen = key;
            const bool on = key.kind == Key::Shift && tvShift_;
            draw->AddRectFilled(start, end, ImGui::GetColorU32(lit ? Accent : Fade(ink, on ? 0.25f : 0.08f)), 8.0f * s);
            const ImU32 color = lit ? IM_COL32_WHITE : ImGui::GetColorU32(ink);
            const ImVec2 c((start.x + end.x) * 0.5f, (start.y + end.y) * 0.5f);
            const float u = ImGui::GetFontSize() * 0.4f;
            if (key.kind == Key::Shift) {
                const ImVec2 arrow[] = {{c.x, c.y - u}, {c.x + u, c.y}, {c.x + u * 0.45f, c.y}, {c.x + u * 0.45f, c.y + u}, {c.x - u * 0.45f, c.y + u}, {c.x - u * 0.45f, c.y}, {c.x - u, c.y}};
                draw->AddPolyline(arrow, 7, color, ImDrawFlags_Closed, 1.6f * s);
                continue;
            }
            const char character[2] = {key.character, 0};
            const char* label = key.kind == Key::Character ? character
                                : key.kind == Key::Delete  ? "<-"
                                : key.kind == Key::Symbols ? (tvSymbols_ ? "abc" : "#+=")
                                : key.kind == Key::Space   ? T("space")
                                                           : T("Done");
            const ImVec2 size = ImGui::CalcTextSize(label);
            draw->AddText(ImVec2(c.x - size.x * 0.5f, c.y - size.y * 0.5f), color, label);
        }
    }

    // The pad's other buttons: square deletes, triangle is a space, Options is Done.
    if (input && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft)) return TvKey::Delete;
    if (input && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp)) chosen = Key{Key::Space, 0, 1};
    if (input && ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false)) return TvKey::Done;
    if (!chosen) return TvKey::None;
    switch (chosen->kind) {
    case Key::Character:
        text = std::string(1, chosen->character);
        tvShift_ = false;  // for one letter, as on a phone
        return TvKey::Text;
    case Key::Space: text = " "; return TvKey::Text;
    case Key::Delete: return TvKey::Delete;
    case Key::Done: return TvKey::Done;
    case Key::Shift: tvShift_ = !tvShift_; break;
    case Key::Symbols: tvSymbols_ = !tvSymbols_; break;
    }
    return TvKey::None;
}

void LauncherApp::DrawTvFieldKeyboard() {
    // A text field opened with the pad (cross on it). The field keeps the focus and edits its
    // text itself: the keyboard is only drawn, and its keys sent to the field as typed ones.
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool wasOpen = tvFieldOpen_;
    tvFieldOpen_ = !tvKeyboardOpen_ && g.ActiveId != 0 && g.ActiveId == g.InputTextState.ID && (wasOpen || g.ActiveIdSource == ImGuiInputSource_Gamepad);
    if (!tvFieldOpen_) return;
    if (!wasOpen) {
        // ImGui selects the whole text; a folder is more often corrected than typed again.
        if (auto* field = ImGui::GetInputTextState(g.ActiveId)) field->ClearSelection();
        tvKeyRow_ = 1;
        tvKeyColumn_ = 0;
        tvShift_ = tvSymbols_ = false;
    }
    const float s = scale_;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 18.0f * s;
    const ImVec2 size(std::min(viewport->WorkSize.x * 0.72f, 900.0f * s), TvKeysHeight() + pad * 2.0f);
    // Along the bottom, or at the top when the field is down there.
    ImVec2 at(viewport->GetCenter().x - size.x * 0.5f, tvBottom_ - 12.0f * s - size.y);
    if (g.PlatformImeData.InputPos.y + g.PlatformImeData.InputLineHeight > at.y) at.y = tvTop_;
    auto* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), ImGui::GetColorU32(ImGuiCol_PopupBg, 1.0f), 16.0f * s);
    draw->AddRect(at, ImVec2(at.x + size.x, at.y + size.y), ImGui::GetColorU32(ImGuiCol_Border), 16.0f * s, 0, 1.0f * s);
    std::string typed;
    // (Not in its first frame: the press that opened the field isn't a key's.)
    const auto pressed = DrawTvKeys(draw, ImVec2(at.x + pad, at.y + pad), size.x - pad * 2.0f, wasOpen, typed);
    auto& io = ImGui::GetIO();
    const auto tap = [&](ImGuiKey key) {
        io.AddKeyEvent(key, true);
        io.AddKeyEvent(key, false);
    };
    if (pressed == TvKey::Text) io.AddInputCharactersUTF8(typed.c_str());
    else if (pressed == TvKey::Delete) tap(ImGuiKey_Backspace);
    else if (pressed == TvKey::Done) tap(ImGuiKey_Enter);
    if (wasOpen && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) ImGui::ClearActiveID();  // back: what is typed stays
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

    std::string typed;
    const float keysWidth = ImGui::GetContentRegionAvail().x;
    const ImVec2 keysAt = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(keysWidth, TvKeysHeight()));
    if (ImGui::IsWindowAppearing()) {
        tvKeyRow_ = 1;  // the pad starts on q
        tvKeyColumn_ = 0;
        tvShift_ = tvSymbols_ = false;
    }
    const auto pressed = DrawTvKeys(draw, keysAt, keysWidth, !ImGui::IsWindowAppearing(), typed);
    if (pressed == TvKey::Text) search_ += typed;
    else if (pressed == TvKey::Delete) PopCharacter(search_);
    else if (pressed == TvKey::Done) done = true;

    // A real keyboard types too (it doesn't move between keys).
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace)) PopCharacter(search_);
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) || BackPressed()) done = true;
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
