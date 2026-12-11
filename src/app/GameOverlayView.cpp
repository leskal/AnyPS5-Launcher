// The in-game overlay: the PS or Guide button (or Share and Options together, or Shift+F1
// on Windows) lays a bar of cards over the running game, as a console does: its trophies,
// a screenshot, the controllers, play time and Quit game. The pad's ○ or the same button
// again goes back to the game. It is a window of its own over the game's (OverlayWindow),
// drawn from Tick() like the trophy card.

#include "app/LauncherApp.hpp"
#include "app/PadGlyphs.hpp"

namespace app {

using namespace launcher;

namespace {

enum OverlayCard { CardTrophies, CardScreenshot, CardPads, CardPlaytime, CardQuit };
constexpr int CardCount = 5;

constexpr int OverlayHotkeyId = 0x4F31;
bool hotkeyPressed = false;

#ifdef _WIN32
bool SDLCALL WatchHotkey(void*, MSG* message) {
    if (win::IsHotkeyMessage(message, OverlayHotkeyId)) hotkeyPressed = true;
    return true;
}
#endif

struct ScanCode {
    unsigned short code = 0;
    bool extended = false;
};

// The PC keyboard's scan code (set 1) for a key SDL names: what SendInput presses.
// Letters, digits, F1-F12 and the keys above the arrows; nullopt for the rest.
std::optional<ScanCode> Set1ScanCode(SDL_Scancode key) {
    static const unsigned short letters[] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                             0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
    if (key >= SDL_SCANCODE_A && key <= SDL_SCANCODE_Z) return ScanCode{letters[key - SDL_SCANCODE_A], false};
    if (key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_0) return ScanCode{static_cast<unsigned short>(0x02 + (key - SDL_SCANCODE_1)), false};
    if (key >= SDL_SCANCODE_F1 && key <= SDL_SCANCODE_F10) return ScanCode{static_cast<unsigned short>(0x3B + (key - SDL_SCANCODE_F1)), false};
    switch (key) {
    case SDL_SCANCODE_F11: return ScanCode{0x57, false};
    case SDL_SCANCODE_F12: return ScanCode{0x58, false};
    case SDL_SCANCODE_PRINTSCREEN: return ScanCode{0x37, true};
    case SDL_SCANCODE_INSERT: return ScanCode{0x52, true};
    case SDL_SCANCODE_HOME: return ScanCode{0x47, true};
    case SDL_SCANCODE_PAGEUP: return ScanCode{0x49, true};
    case SDL_SCANCODE_DELETE: return ScanCode{0x53, true};
    case SDL_SCANCODE_END: return ScanCode{0x4F, true};
    case SDL_SCANCODE_PAGEDOWN: return ScanCode{0x51, true};
    default: return std::nullopt;
    }
}

ImVec2 Add(ImVec2 a, float x, float y) { return ImVec2(a.x + x, a.y + y); }

// Text in a size (points at 720), drawn at a place; returns how wide it is.
float Say(ImDrawList* draw, ImVec2 at, float size, ImU32 color, const std::string& text) {
    ImGui::PushFont(nullptr, size);
    draw->AddText(at, color, text.c_str());
    const float width = ImGui::CalcTextSize(text.c_str()).x;
    ImGui::PopFont();
    return width;
}

std::string Fit(const std::string& text, float size, float width) {
    ImGui::PushFont(nullptr, size);
    std::string fitted = Elide(text, width);
    ImGui::PopFont();
    return fitted;
}

}  // namespace

bool LauncherApp::OverlayWanted() { return settings_.gameOverlay && session_ && session_->Running(); }

bool LauncherApp::QuietEvent(const SDL_Event& event) const {
    const bool pad = event.type >= SDL_EVENT_JOYSTICK_AXIS_MOTION && event.type < SDL_EVENT_FINGER_DOWN;
    return pad && (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) == 0 && !(overlay_ && overlay_->Visible());
}

bool LauncherApp::OverlayEvent(const SDL_Event& event) {
    if (event.type == SDL_EVENT_GAMEPAD_ADDED || event.type == SDL_EVENT_GAMEPAD_REMOVED) {
        if (overlayBackground_) RefreshPads();  // so a pad plugged in while playing opens it too
        return false;
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && overlayBackground_) {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(event.gbutton.which);
        const auto button = static_cast<SDL_GamepadButton>(event.gbutton.button);
        // Share and Options (View and Menu) together, for pads whose PS or Guide button is taken.
        const bool both = pad != nullptr && ((button == SDL_GAMEPAD_BUTTON_BACK && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START)) ||
                                             (button == SDL_GAMEPAD_BUTTON_START && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK)));
        if (button == SDL_GAMEPAD_BUTTON_GUIDE || both) {
            if (overlay_ && overlay_->Visible()) CloseOverlay(true);
            else OpenOverlay();
            return true;
        }
    }
    return overlay_ && overlay_->Take(event);
}

std::string LauncherApp::ScreenshotKeyName() const {
    const auto* action = FindInputAction("Screenshot");
    if (action == nullptr || !session_) return {};
    try {
        const auto bindings = EffectiveBindings(*action, ReadInputFile(layout_.InputConfig()), ReadInputFile(layout_.GameInputConfig(session_->TitleId())));
        for (const auto& binding : bindings) {
            if (binding.rfind("KEY:", 0) == 0) return binding.substr(4);
        }
    } catch (const std::exception&) {
        return action->defaults.empty() ? std::string() : action->defaults.front().substr(4);
    }
    return {};
}

void LauncherApp::OpenOverlay() {
    if (!OverlayWanted()) return;
    if (!overlay_) overlay_ = std::make_unique<OverlayWindow>();
    std::optional<SDL_Rect> area;
    SDL_Rect rect{};
    if (session_->WindowRect(rect.x, rect.y, rect.w, rect.h) && rect.w > 0 && rect.h > 0) area = rect;
    // The list as it stands: what was earned before this session and in it.
    overlayTrophies_ = runTrophies_;
    if (overlayTrophies_) ApplyTrophyRecords(*overlayTrophies_, ReadTrophyRecords(session_->Plan().workingDirectory / "_trophy"));
    overlayShotKey_ = ScreenshotKeyName();
    RefreshPads();
    overlayCard_ = CardTrophies;
    overlayPanel_ = 0;
    overlayRow_ = 0;
    overlayScroll_ = 0.0f;
    overlay_->Show(area);
}

void LauncherApp::CloseOverlay(bool backToGame) {
    if (overlay_) overlay_->Hide();
    overlayPanel_ = 0;
    if (backToGame && session_) session_->Focus();
}

void LauncherApp::OverlayTick() {
    const bool want = OverlayWanted();
    if (want != overlayBackground_) {
        // While a game runs, the pads' presses reach the launcher too (to see the PS or
        // Guide button); the launcher's own window ignores them while it isn't in front.
        overlayBackground_ = want;
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, want ? "1" : "0");
        // The sticks move all the time while playing: their events would only wake the
        // launcher; the overlay reads the sticks' state when it draws.
        SDL_SetEventEnabled(SDL_EVENT_JOYSTICK_AXIS_MOTION, !want);
        SDL_SetEventEnabled(SDL_EVENT_GAMEPAD_AXIS_MOTION, !want);
        SDL_SetEventEnabled(SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION, !want);
#ifdef _WIN32
        if (want) {
            SDL_SetWindowsMessageHook(WatchHotkey, nullptr);
            overlayHotkey_ = win::RegisterShiftF1(OverlayHotkeyId);
        } else {
            if (overlayHotkey_) win::UnregisterHotkey(OverlayHotkeyId);
            overlayHotkey_ = false;
            SDL_SetWindowsMessageHook(nullptr, nullptr);
        }
#endif
        hotkeyPressed = false;
        if (want) RefreshPads();
    }
    if (hotkeyPressed) {
        hotkeyPressed = false;
        if (overlay_ && overlay_->Visible()) CloseOverlay(true);
        else OpenOverlay();
    }
#ifdef _WIN32
    // The screenshot: the game is in front again; its Screenshot key, pressed and let go.
    if (screenshotAt_ != 0 && SDL_GetTicks() >= screenshotAt_) {
        const auto code = Set1ScanCode(SDL_GetScancodeFromName(overlayShotKey_.c_str()));
        if (!code || !session_) {
            screenshotAt_ = 0;
            screenshotDown_ = false;
        } else if (!screenshotDown_) {
            win::SendScanCode(code->code, code->extended, false);
            screenshotDown_ = true;
            screenshotAt_ = SDL_GetTicks() + 80;
        } else {
            win::SendScanCode(code->code, code->extended, true);
            screenshotDown_ = false;
            screenshotAt_ = 0;
        }
    }
#endif
    if (!overlay_ || !overlay_->Visible()) return;
    if (!want || overlay_->CloseAsked()) {
        CloseOverlay(want);
        return;
    }
    if (overlay_->LostFocus()) {
        CloseOverlay(false);  // another window was chosen: leave it in front
        return;
    }
    const float s = overlay_->Begin();
    DrawOverlay(s);
    overlay_->End();
}

void LauncherApp::DrawOverlay(float s) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 size = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("overlay", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    auto* draw = ImGui::GetWindowDrawList();
    const std::string name = session_->Name().empty() ? session_->TitleId() : session_->Name();

    // Presses: the arrows, the d-pad or the left stick move; Enter or ✕ opens; Esc or ○ goes back.
    // Not in the first frames: the press that opened the overlay may still be held.
    const bool live = overlay_->Frames() > 2;
    const auto any = [&](std::initializer_list<ImGuiKey> keys) {
        if (!live) return false;
        for (const auto key : keys) {
            if (ImGui::IsKeyPressed(key)) return true;
        }
        return false;
    };
    const bool left = any({ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft});
    const bool right = any({ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight});
    const bool up = any({ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp});
    const bool down = any({ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown});
    const bool accept = any({ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space, ImGuiKey_GamepadFaceDown});
    const bool back = any({ImGuiKey_Escape, ImGuiKey_Backspace, ImGuiKey_GamepadFaceRight});

    // The game shows through: a little darker, and dark along the bottom under the cards.
    draw->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, overlayPanel_ != 0 ? 110 : 36));
    draw->AddRectFilledMultiColor(ImVec2(0, size.y * 0.4f), size, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 200), IM_COL32(0, 0, 0, 200));

    // The cards along the bottom.
    const float margin = 40.0f * s;
    const float gap = 16.0f * s;
    const float cardWidth = std::min(200.0f * s, (size.x - margin * 2.0f - gap * (CardCount - 1)) / CardCount);
    const float cardHeight = 150.0f * s;
    const float cardsTop = size.y - 80.0f * s - cardHeight;
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    const ImU32 dim = IM_COL32(143, 152, 168, 255);
    const auto session = session_->TitleId();
    const std::uint64_t sessionSeconds = (SDL_GetTicks() - sessionStartedAt_) / 1000;

    // What each card says under its name.
    std::string notes[CardCount];
    float trophyShare = -1.0f;
    if (!overlayTrophies_) {
        notes[CardTrophies] = T("None in this game");
    } else if (overlayTrophies_->encrypted) {
        notes[CardTrophies] = T("Needs the PS4 trophy key");
    } else {
        const auto count = overlayTrophies_->Count();
        char text[64];
        std::snprintf(text, sizeof(text), "%d / %d  \xC2\xB7  %d%%", count.earned, count.total, overlayTrophies_->Percent());
        notes[CardTrophies] = text;
        trophyShare = static_cast<float>(overlayTrophies_->Percent()) / 100.0f;
    }
#ifdef _WIN32
    const bool canShoot = !overlayShotKey_.empty() && Set1ScanCode(SDL_GetScancodeFromName(overlayShotKey_.c_str())).has_value();
#else
    const bool canShoot = false;
#endif
    char shotNote[96];
    if (canShoot) std::snprintf(shotNote, sizeof(shotNote), T("Taken with %s"), overlayShotKey_.c_str());
    else if (!overlayShotKey_.empty()) std::snprintf(shotNote, sizeof(shotNote), T("Press %s in the game"), overlayShotKey_.c_str());
    else std::snprintf(shotNote, sizeof(shotNote), "%s", T("No key set for it"));
    notes[CardScreenshot] = shotNote;
    if (pads_.empty()) {
        notes[CardPads] = T("None connected");
    } else {
        SDL_Gamepad* pad = pads_.begin()->second;
        int percent = -1;
        SDL_GetGamepadPowerInfo(pad, &percent);
        notes[CardPads] = PadTypeName(SDL_GetGamepadType(pad));
        if (percent >= 0) notes[CardPads] += "  \xC2\xB7  " + std::to_string(percent) + "%";
        if (pads_.size() > 1) notes[CardPads] += "  \xC2\xB7  +" + std::to_string(pads_.size() - 1);
    }
    notes[CardPlaytime] = sessionSeconds < 60 ? std::string(T("Just started")) : FormatPlaytime(sessionSeconds) + T(" this session");
    notes[CardQuit] = T("Asks first");
    const char* titles[CardCount] = {T("Trophies"), T("Screenshot"), T("Controllers"), T("Play time"), T("Quit game")};

    const auto activate = [&](int card) {
        switch (card) {
        case CardTrophies:
            overlayPanel_ = 1;
            overlayRow_ = 0;
            overlayScroll_ = 0.0f;
            break;
        case CardScreenshot:
            // Back to the game first: the picture is of what is on screen.
            CloseOverlay(true);
            if (canShoot) screenshotAt_ = SDL_GetTicks() + 350;
            break;
        case CardPads:
            overlayPanel_ = 2;
            overlayRow_ = 0;
            break;
        case CardQuit:
            overlayPanel_ = 3;
            overlayRow_ = 1;  // Cancel, so a stray press doesn't end the game
            break;
        default: break;
        }
    };

    const int panelBefore = overlayPanel_;  // a press that opens a panel isn't taken by it too
    if (overlayPanel_ == 0 && live) {
        // Play time only tells; focus steps over it.
        const auto step = [&](int by) {
            int next = overlayCard_;
            do {
                next = std::clamp(next + by, 0, CardCount - 1);
            } while (next == CardPlaytime && next != 0 && next != CardCount - 1);
            overlayCard_ = next;
        };
        if (left) step(-1);
        if (right) step(1);
        if (accept) activate(overlayCard_);
        else if (back) CloseOverlay(true);
    }

    const bool panelOpen = overlayPanel_ != 0;
    for (int card = 0; card < CardCount; ++card) {
        const float x = margin + static_cast<float>(card) * (cardWidth + gap);
        ImGui::SetCursorScreenPos(ImVec2(x, cardsTop));
        ImGui::PushID(card);
        const bool clicked = ImGui::InvisibleButton("card", ImVec2(cardWidth, cardHeight)) && !panelOpen && card != CardPlaytime;
        if (ImGui::IsItemHovered() && !panelOpen && io.MouseDelta.x * io.MouseDelta.x + io.MouseDelta.y * io.MouseDelta.y > 0.0f && card != CardPlaytime) overlayCard_ = card;
        ImGui::PopID();
        const bool focused = card == overlayCard_ && !panelOpen;
        const float lift = focused ? 8.0f * s : 0.0f;
        const ImVec2 at(x, cardsTop - lift);
        const ImVec2 end(x + cardWidth, at.y + cardHeight);
        const float rounding = 18.0f * s;
        const int alpha = panelOpen ? 150 : 245;
        if (focused) draw->AddRectFilled(Add(at, 0, 10.0f * s), Add(end, 0, 14.0f * s), IM_COL32(0, 0, 0, 110), rounding);
        draw->AddRectFilled(at, end, IM_COL32(27, 31, 40, alpha), rounding);
        if (focused) draw->AddRect(at, end, IM_COL32(255, 255, 255, 255), rounding, 0, 3.0f * s);
        else draw->AddRect(at, end, IM_COL32(42, 48, 64, alpha), rounding, 0, 1.0f * s);
        const ImU32 cardInk = panelOpen ? IM_COL32(232, 234, 240, 150) : ink;
        // Its picture at the top left.
        const float u = 13.0f * s;
        const ImVec2 c(at.x + 16.0f * s + u, at.y + 16.0f * s + u);
        switch (card) {
        case CardTrophies: DrawDetailGlyph(draw, DetailGlyph::Trophy, c, u * 0.95f, cardInk); break;
        case CardScreenshot: DrawDetailGlyph(draw, DetailGlyph::Picture, c, u, cardInk); break;
        case CardPads: DrawDetailGlyph(draw, DetailGlyph::Pad, c, u, cardInk); break;
        case CardPlaytime:
            draw->AddCircle(c, u * 0.9f, cardInk, 0, 2.0f * s);
            draw->AddLine(c, Add(c, 0, -u * 0.55f), cardInk, 2.0f * s);
            draw->AddLine(c, Add(c, u * 0.4f, u * 0.2f), cardInk, 2.0f * s);
            break;
        case CardQuit:
            draw->PathArcTo(c, u * 0.85f, -1.5708f + 0.75f, 4.7124f - 0.75f, 24);
            draw->PathStroke(cardInk, 0, 2.2f * s);
            draw->AddLine(Add(c, 0, -u * 1.0f), Add(c, 0, -u * 0.15f), cardInk, 2.2f * s);
            break;
        }
        // Its name and what it says, at the bottom.
        const float inner = cardWidth - 32.0f * s;
        const bool bar = card == CardTrophies && trophyShare >= 0.0f;
        const float bottom = end.y - 16.0f * s - (bar ? 14.0f * s : 0.0f);
        Say(draw, ImVec2(at.x + 16.0f * s, bottom - 17.0f * s - 4.0f * s - 14.0f * s), 17.0f, cardInk, Fit(titles[card], 17.0f, inner));
        Say(draw, ImVec2(at.x + 16.0f * s, bottom - 14.0f * s), 14.0f, panelOpen ? IM_COL32(143, 152, 168, 150) : dim, Fit(notes[card], 14.0f, inner));
        if (bar) {
            const ImVec2 barAt(at.x + 16.0f * s, end.y - 16.0f * s - 6.0f * s);
            draw->AddRectFilled(barAt, ImVec2(barAt.x + inner, barAt.y + 6.0f * s), IM_COL32(42, 47, 59, 255), 3.0f * s);
            if (trophyShare > 0.0f) draw->AddRectFilled(barAt, ImVec2(barAt.x + std::max(6.0f * s, inner * trophyShare), barAt.y + 6.0f * s), ImGui::GetColorU32(Accent), 3.0f * s);
        }
        if (clicked) {
            overlayCard_ = card;
            activate(card);
        }
    }

    // The game's name and its time above them.
    if (!panelOpen) {
        const float titleY = cardsTop - 18.0f * s - 16.0f * s - 8.0f * s - 34.0f * s;
        Say(draw, ImVec2(margin, titleY), 30.0f, IM_COL32_WHITE, Fit(name, 30.0f, size.x - margin * 2.0f));
        std::string line = std::string(T("This session ")) + (sessionSeconds < 60 ? std::string(T("under a minute")) : FormatPlaytime(sessionSeconds));
        if (const auto total = PlayedSeconds(session); total >= 60) line += std::string("  \xC2\xB7  ") + T("total ") + FormatPlaytime(total);
        line += "  \xC2\xB7  " + ClockText();
        Say(draw, ImVec2(margin, titleY + 42.0f * s), 16.0f, IM_COL32(207, 213, 223, 255), line);
    }

    // A card's panel, over the top of the screen.
    if (panelOpen) {
        const float width = std::min(800.0f * s, size.x - margin * 2.0f);
        const ImVec2 at((size.x - width) * 0.5f, 50.0f * s);
        const ImVec2 panel(width, cardsTop - 24.0f * s - at.y);
        if (overlayPanel_ == 3) {
            DrawOverlayQuit(at, panel, s);
        } else {
            draw->AddRectFilled(at, Add(at, panel.x, panel.y), IM_COL32(17, 19, 25, 242), 22.0f * s);
            draw->AddRect(at, Add(at, panel.x, panel.y), IM_COL32(42, 48, 64, 255), 22.0f * s, 0, 1.0f * s);
            if (overlayPanel_ == 1) DrawOverlayTrophies(at, panel, s);
            else DrawOverlayPads(at, panel, s);
        }
    }

    // What the buttons do, at the bottom right.
    struct Hint {
        PadButton button;
        const char* label;
        const char* key;
    };
    std::vector<Hint> hints;
    if (overlayPanel_ == 0) {
        if (overlayCard_ != CardPlaytime) hints.push_back({PadButton::South, T("Open"), "Enter"});
        hints.push_back({PadButton::East, T("Back to game"), "Esc"});
    } else {
        if (overlayPanel_ == 2 && !pads_.empty()) hints.push_back({PadButton::South, T("Vibrate"), "Enter"});
        if (overlayPanel_ == 3) hints.push_back({PadButton::South, T("Select"), "Enter"});
        hints.push_back({PadButton::East, T("Back"), "Esc"});
    }
    PadStyle style = PadStyle::Keyboard;
    if (!pads_.empty()) style = StyleOf(SDL_GetGamepadType(pads_.begin()->second));
    const float glyph = 28.0f * s;
    float x = size.x - 30.0f * s;
    const float y = size.y - 26.0f * s - glyph;
    for (auto hint = hints.rbegin(); hint != hints.rend(); ++hint) {
        ImGui::PushFont(nullptr, 16.0f);
        const float textWidth = ImGui::CalcTextSize(hint->label).x;
        x -= textWidth;
        draw->AddText(ImVec2(x, y + (glyph - ImGui::GetFontSize()) * 0.5f), IM_COL32(201, 207, 218, 255), hint->label);
        ImGui::PopFont();
        const float w = DrawPadButton(nullptr, style, hint->button, ImVec2(0, 0), glyph, hint->key);
        x -= 8.0f * s + w;
        DrawPadButton(draw, style, hint->button, ImVec2(x, y), glyph, hint->key);
        x -= 22.0f * s;
    }

    // The panels' own presses.
    if (overlayPanel_ != 0 && overlayPanel_ == panelBefore && live && overlay_->Visible()) {
        if (back) {
            overlayPanel_ = 0;
        } else if (overlayPanel_ == 1) {
            const int count = overlayTrophies_ ? static_cast<int>(overlayTrophies_->trophies.size()) : 0;
            if (up) overlayRow_ = std::max(0, overlayRow_ - 1);
            if (down) overlayRow_ = std::min(std::max(0, count - 1), overlayRow_ + 1);
            if (io.MouseWheel != 0.0f) overlayRow_ = std::clamp(overlayRow_ - static_cast<int>(io.MouseWheel * 3.0f), 0, std::max(0, count - 1));
        } else if (overlayPanel_ == 2) {
            const int count = static_cast<int>(pads_.size());
            if (up) overlayRow_ = std::max(0, overlayRow_ - 1);
            if (down) overlayRow_ = std::min(std::max(0, count - 1), overlayRow_ + 1);
            if (accept && overlayRow_ < count) SDL_RumbleGamepad(std::next(pads_.begin(), overlayRow_)->second, 0xC000, 0xC000, 400);
        } else if (overlayPanel_ == 3) {
            if (left) overlayRow_ = 0;
            if (right) overlayRow_ = 1;
            if (accept) {
                if (overlayRow_ == 0) {
                    CloseOverlay(false);
                    session_->Stop();
                } else {
                    overlayPanel_ = 0;
                }
            }
        }
    }
    ImGui::End();
}

void LauncherApp::DrawOverlayTrophies(ImVec2 at, ImVec2 size, float s) {
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 dim = IM_COL32(143, 152, 168, 255);
    const float pad = 30.0f * s;
    const std::string name = session_->Name().empty() ? session_->TitleId() : session_->Name();
    Say(draw, Add(at, pad, 26.0f * s), 24.0f, IM_COL32_WHITE, Fit(std::string(T("Trophies")) + "  \xC2\xB7  " + name, 24.0f, size.x - pad * 2.0f));
    std::string line;
    if (!overlayTrophies_) {
        line = T("This game has no trophies.");
    } else if (overlayTrophies_->encrypted) {
        line = T("This PS4 game's trophies need the PS4 trophy key: add it in the launcher, Settings > Trophies.");
    } else {
        const auto count = overlayTrophies_->Count();
        char text[96];
        std::snprintf(text, sizeof(text), T("%d of %d earned  \xC2\xB7  %d%%"), count.earned, count.total, overlayTrophies_->Percent());
        line = text;
    }
    Say(draw, Add(at, pad, 26.0f * s + 34.0f * s), 15.0f, dim, Fit(line, 15.0f, size.x - pad * 2.0f));
    if (!overlayTrophies_ || overlayTrophies_->trophies.empty()) return;

    // The list, scrolled to keep the chosen row in sight.
    const auto& trophies = overlayTrophies_->trophies;
    const float rowHeight = 64.0f * s;
    const float top = at.y + 26.0f * s + 34.0f * s + 30.0f * s;
    const float bottom = at.y + size.y - 18.0f * s;
    const float visible = bottom - top;
    const float rowTop = static_cast<float>(overlayRow_) * rowHeight;
    if (rowTop < overlayScroll_) overlayScroll_ = rowTop;
    if (rowTop + rowHeight > overlayScroll_ + visible) overlayScroll_ = rowTop + rowHeight - visible;
    overlayScroll_ = std::clamp(overlayScroll_, 0.0f, std::max(0.0f, static_cast<float>(trophies.size()) * rowHeight - visible));
    draw->PushClipRect(ImVec2(at.x, top), ImVec2(at.x + size.x, bottom), true);
    const float left = at.x + pad;
    const float right = at.x + size.x - pad;
    for (std::size_t i = 0; i < trophies.size(); ++i) {
        const float y = top + static_cast<float>(i) * rowHeight - overlayScroll_;
        if (y + rowHeight < top || y > bottom) continue;
        const auto& trophy = trophies[i];
        const bool earned = trophy.earnedAt.has_value();
        const bool secret = trophy.hidden && !earned;
        if (static_cast<int>(i) == overlayRow_) draw->AddRectFilled(ImVec2(left - 12.0f * s, y + 2.0f * s), ImVec2(right + 12.0f * s, y + rowHeight - 2.0f * s), IM_COL32(255, 255, 255, 22), 12.0f * s);
        else if (i + 1 < trophies.size()) draw->AddLine(ImVec2(left, y + rowHeight), ImVec2(right, y + rowHeight), IM_COL32(35, 40, 53, 255), 1.0f * s);
        // Its picture, or its grade's cup.
        const float box = 44.0f * s;
        const ImVec2 boxAt(left, y + (rowHeight - box) * 0.5f);
        SDL_Texture* texture = nullptr;
        if (!secret && !trophy.icon.empty()) {
            texture = overlay_->Icons().Get(std::filesystem::path("overlay") / (std::to_string(trophy.label) + "-" + std::to_string(trophy.id)), trophy.icon);
        }
        if (texture != nullptr) {
            draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), boxAt, Add(boxAt, box, box), ImVec2(0, 0), ImVec2(1, 1),
                                  earned ? IM_COL32_WHITE : IM_COL32(255, 255, 255, 110), 10.0f * s);
        } else {
            draw->AddRectFilled(boxAt, Add(boxAt, box, box), IM_COL32(42, 47, 59, 255), 10.0f * s);
            DrawTrophyCup(draw, Add(boxAt, box * 0.2f, box * 0.2f), trophy.grade, box * 0.6f);
        }
        // Its grade, name and what it is for; on the right, whether it is earned.
        const char* state = T("Locked");
        ImU32 stateColor = dim;
        char progress[48];
        if (earned) {
            state = T("Earned");
            stateColor = ImGui::GetColorU32(Green);
        } else if (trophy.target > 0) {
            std::snprintf(progress, sizeof(progress), "%llu / %llu", static_cast<unsigned long long>(std::min(trophy.progress, trophy.target)),
                          static_cast<unsigned long long>(trophy.target));
            state = progress;
        }
        ImGui::PushFont(nullptr, 15.0f);
        const float stateWidth = ImGui::CalcTextSize(state).x;
        ImGui::PopFont();
        const float textX = boxAt.x + box + 14.0f * s;
        const float textWidth = right - stateWidth - 20.0f * s - textX;
        const float cup = 15.0f * s;
        DrawTrophyCup(draw, ImVec2(textX, y + 12.0f * s + 2.0f * s), trophy.grade, cup);
        const std::string title = secret ? std::string(T("Hidden trophy")) : trophy.name.empty() ? T("Trophy ") + std::to_string(trophy.id) : trophy.name;
        Say(draw, ImVec2(textX + cup + 6.0f * s, y + 12.0f * s), 17.0f, earned ? IM_COL32_WHITE : IM_COL32(213, 218, 228, 255), Fit(title, 17.0f, textWidth - cup - 6.0f * s));
        if (!secret && !trophy.detail.empty()) Say(draw, ImVec2(textX, y + 36.0f * s), 14.0f, dim, Fit(trophy.detail, 14.0f, textWidth));
        Say(draw, ImVec2(right - stateWidth, y + (rowHeight - 15.0f * s) * 0.5f - 2.0f * s), 15.0f, stateColor, state);
    }
    draw->PopClipRect();
}

void LauncherApp::DrawOverlayPads(ImVec2 at, ImVec2 size, float s) {
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 dim = IM_COL32(143, 152, 168, 255);
    const float pad = 30.0f * s;
    Say(draw, Add(at, pad, 26.0f * s), 24.0f, IM_COL32_WHITE, T("Controllers"));
    if (pads_.empty()) {
        Say(draw, Add(at, pad, 26.0f * s + 34.0f * s), 15.0f, dim, Fit(T("No controller found."), 15.0f, size.x - pad * 2.0f));
        return;
    }
    const float rowHeight = 64.0f * s;
    float y = at.y + 26.0f * s + 34.0f * s + 20.0f * s;
    const float left = at.x + pad;
    const float right = at.x + size.x - pad;
    int index = 0;
    for (const auto& [id, gamepad] : pads_) {
        if (y + rowHeight > at.y + size.y) break;
        if (index == overlayRow_) draw->AddRectFilled(ImVec2(left - 12.0f * s, y + 2.0f * s), ImVec2(right + 12.0f * s, y + rowHeight - 2.0f * s), IM_COL32(255, 255, 255, 22), 12.0f * s);
        const char* padName = SDL_GetGamepadName(gamepad);
        DrawDetailGlyph(draw, DetailGlyph::Pad, ImVec2(left + 22.0f * s, y + rowHeight * 0.5f), 14.0f * s, ImGui::GetColorU32(ImGuiCol_Text));
        const float textX = left + 56.0f * s;
        Say(draw, ImVec2(textX, y + 12.0f * s), 17.0f, IM_COL32_WHITE,
            Fit(std::to_string(index + 1) + ". " + (padName != nullptr ? padName : T("Gamepad")), 17.0f, right - textX));
        const auto connection = SDL_GetGamepadConnectionState(gamepad);
        int percent = -1;
        const auto power = SDL_GetGamepadPowerInfo(gamepad, &percent);
        std::string facts = PadTypeName(SDL_GetGamepadType(gamepad));
        facts += connection == SDL_JOYSTICK_CONNECTION_WIRELESS ? T("  \xC2\xB7  Bluetooth") : connection == SDL_JOYSTICK_CONNECTION_WIRED ? T("  \xC2\xB7  USB") : "";
        if (power == SDL_POWERSTATE_CHARGING) facts += T("  \xC2\xB7  charging");
        if (percent >= 0) facts += T("  \xC2\xB7  battery ") + std::to_string(percent) + "%";
        const bool low = percent >= 0 && percent <= 15 && power != SDL_POWERSTATE_CHARGING;
        Say(draw, ImVec2(textX, y + 36.0f * s), 14.0f, low ? ImGui::GetColorU32(Amber) : dim, Fit(facts, 14.0f, right - textX));
        y += rowHeight;
        ++index;
    }
}

void LauncherApp::DrawOverlayQuit(ImVec2 at, ImVec2 size, float s) {
    auto* draw = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    // A small box in the middle of where the panels go.
    const float width = std::min(520.0f * s, size.x);
    const float height = 190.0f * s;
    const ImVec2 box(at.x + (size.x - width) * 0.5f, at.y + (size.y - height) * 0.5f);
    draw->AddRectFilled(box, Add(box, width, height), IM_COL32(17, 19, 25, 245), 22.0f * s);
    draw->AddRect(box, Add(box, width, height), IM_COL32(42, 48, 64, 255), 22.0f * s, 0, 1.0f * s);
    const float pad = 28.0f * s;
    const std::string name = session_->Name().empty() ? session_->TitleId() : session_->Name();
    char title[256];
    std::snprintf(title, sizeof(title), T("Quit %s?"), name.c_str());
    Say(draw, Add(box, pad, 24.0f * s), 22.0f, IM_COL32_WHITE, Fit(title, 22.0f, width - pad * 2.0f));
    Say(draw, Add(box, pad, 60.0f * s), 15.0f, IM_COL32(143, 152, 168, 255), Fit(T("What wasn't saved in the game is lost."), 15.0f, width - pad * 2.0f));
    // Two buttons: Quit game and Cancel.
    const char* labels[2] = {T("Quit game"), T("Cancel")};
    const float buttonWidth = (width - pad * 2.0f - 14.0f * s) * 0.5f;
    const float buttonHeight = 48.0f * s;
    for (int i = 0; i < 2; ++i) {
        const ImVec2 b(box.x + pad + static_cast<float>(i) * (buttonWidth + 14.0f * s), box.y + height - pad - buttonHeight);
        ImGui::SetCursorScreenPos(b);
        ImGui::PushID(i);
        const bool clicked = ImGui::InvisibleButton("quit", ImVec2(buttonWidth, buttonHeight));
        if (ImGui::IsItemHovered() && io.MouseDelta.x * io.MouseDelta.x + io.MouseDelta.y * io.MouseDelta.y > 0.0f) overlayRow_ = i;
        ImGui::PopID();
        const bool focused = overlayRow_ == i;
        const ImU32 fill = i == 0 ? (focused ? IM_COL32(214, 69, 65, 255) : IM_COL32(120, 42, 42, 255)) : (focused ? IM_COL32(232, 234, 240, 255) : IM_COL32(42, 47, 59, 255));
        const ImU32 text = i == 1 && focused ? IM_COL32(17, 17, 17, 255) : IM_COL32_WHITE;
        draw->AddRectFilled(b, Add(b, buttonWidth, buttonHeight), fill, 14.0f * s);
        ImGui::PushFont(nullptr, 17.0f);
        const ImVec2 t = ImGui::CalcTextSize(labels[i]);
        draw->AddText(ImVec2(b.x + (buttonWidth - t.x) * 0.5f, b.y + (buttonHeight - t.y) * 0.5f), text, labels[i]);
        ImGui::PopFont();
        if (clicked) {
            if (i == 0) {
                CloseOverlay(false);
                session_->Stop();
            } else {
                overlayPanel_ = 0;
            }
        }
    }
}

}  // namespace app
