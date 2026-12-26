// The Settings dialog: its pages, controls, and the controllers list and pad test it shows.

#include "app/LauncherApp.hpp"

#include <imgui_internal.h>  // SetKeyOwner, NavInitWindow

namespace app {

using namespace launcher;

const char* LauncherApp::PadTypeName(SDL_GamepadType type) {
    switch (type) {
    case SDL_GAMEPAD_TYPE_PS5: return "DualSense";
    case SDL_GAMEPAD_TYPE_PS4: return "DualShock 4";
    case SDL_GAMEPAD_TYPE_PS3: return "DualShock 3";
    case SDL_GAMEPAD_TYPE_XBOX360: return "Xbox 360";
    case SDL_GAMEPAD_TYPE_XBOXONE: return "Xbox";
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: return "Switch Pro";
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return T("Joy-Con pair");
    default: return T("Gamepad");
    }
}

void LauncherApp::RefreshPads() {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    std::set<SDL_JoystickID> present;
    for (int i = 0; i < count; ++i) {
        present.insert(ids[i]);
        if (pads_.count(ids[i]) == 0) {
            if (SDL_Gamepad* pad = SDL_OpenGamepad(ids[i])) pads_[ids[i]] = pad;
        }
    }
    SDL_free(ids);
    for (auto it = pads_.begin(); it != pads_.end();) {
        if (present.count(it->first) == 0) {
            SDL_CloseGamepad(it->second);
            it = pads_.erase(it);
        } else {
            ++it;
        }
    }
}

void LauncherApp::DrawControllers(float width) {
    RefreshPads();
    if (pads_.empty()) {
        ImGui::TextColored(Amber, "%s", T("No controller found."));
        ImGui::TextColored(Dim, "%s", T("USB: use a cable that carries data, not only charge. Bluetooth: pair it in Windows first (DualSense and DualShock 4: hold Create/Share and PS until the light flashes)."));
    }
    int player = 1;
    for (const auto& [id, pad] : pads_) {
        ImGui::PushID(static_cast<int>(id));
        const char* name = SDL_GetGamepadName(pad);
        const auto type = SDL_GetGamepadType(pad);
        const auto connection = SDL_GetGamepadConnectionState(pad);
        int percent = -1;
        const auto power = SDL_GetGamepadPowerInfo(pad, &percent);
        std::string facts = PadTypeName(type);
        facts += connection == SDL_JOYSTICK_CONNECTION_WIRELESS ? T("  \xC2\xB7  Bluetooth") : connection == SDL_JOYSTICK_CONNECTION_WIRED ? T("  \xC2\xB7  USB") : "";
        if (power == SDL_POWERSTATE_CHARGING) facts += T("  \xC2\xB7  charging");
        if (percent >= 0) facts += T("  \xC2\xB7  battery ") + std::to_string(percent) + "%";
        // Name and facts on the left; Test and Vibrate on the right, like the other rows' buttons.
        const auto& style = ImGui::GetStyle();
        const float buttonWidth = ImGui::CalcTextSize(T("Stop test")).x + style.FramePadding.x * 4.0f;
        const float buttonsWidth = buttonWidth * 2.0f + style.ItemSpacing.x;
        const float left = ImGui::GetCursorPosX();
        const float right = left + width;  // the card's inner edge, where Edit... ends
        const float top = ImGui::GetCursorPosY();
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(right - buttonsWidth - style.ItemSpacing.x * 2.0f);
        ImGui::Text("%d. %s", player++, name != nullptr ? name : T("Gamepad"));
        ImGui::TextColored(percent >= 0 && percent <= 15 && power != SDL_POWERSTATE_CHARGING ? Amber : Dim, "%s", facts.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        const float textHeight = ImGui::GetItemRectSize().y;
        const float rowHeight = std::max(textHeight, ImGui::GetFrameHeight());
        ImGui::SameLine();
        const float buttonY = top + (rowHeight - ImGui::GetFrameHeight()) * 0.5f;
        ImGui::SetCursorPos(ImVec2(right - buttonsWidth, buttonY));
        if (ImGui::Button(padTest_ == id ? T("Stop test") : T("Test"), ImVec2(buttonWidth, 0))) padTest_ = padTest_ == id ? 0 : id;
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", padTest_ == id ? T("While the test is open the pad only shows here; Stop test gives it back to the launcher.")
                                                   : T("Shows the buttons, sticks and triggers as you press them"));
        }
        ImGui::SameLine();
        ImGui::SetCursorPos(ImVec2(right - buttonWidth, buttonY));  // same height as Test
        if (ImGui::Button(T("Vibrate"), FitLabel(T("Vibrate"), ImVec2(buttonWidth, 0)))) SDL_RumbleGamepad(pad, 0xC000, 0xC000, 500);
        ImGui::SetCursorPosY(top + rowHeight + style.ItemSpacing.y);
        if (padTest_ == id) DrawPadTest(pad);
        ImGui::Spacing();
        ImGui::PopID();
    }
#ifdef _WIN32
    // Programs that take pads away from games, or change what they look like.
    struct Taker {
        const wchar_t* exe;
        const char* text;
    };
    static const Taker takers[] = {
        {L"steam.exe", T("Steam is running: Steam Input can turn a pad into a mouse or an Xbox pad. Turn it off for PlayStation pads (Steam > Settings > Controller), or close Steam before playing.")},
        {L"DS4Windows.exe", T("DS4Windows is running: it can hide the DualShock or DualSense behind a virtual Xbox pad. Close it, or turn off its 'Hide DS4 controller' option.")},
        {L"DSX.exe", T("DualSenseX is running: it can hide the DualSense behind a virtual pad. Close it before playing.")},
        {L"DualSenseX.exe", T("DualSenseX is running: it can hide the DualSense behind a virtual pad. Close it before playing.")},
        {L"HidHideClient.exe", T("HidHide's client is open: if the pad is hidden there, add the game's exe to its allowed programs.")},
    };
    for (const auto& taker : takers) {
        if (win::ProcessRunning(taker.exe)) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(Amber, "%s", taker.text);
            ImGui::PopTextWrapPos();
        }
    }
#endif
}

void LauncherApp::DrawPadTest(SDL_Gamepad* pad) {
    padTestDrawn_ = true;
    const float scale = scale_;
    // As big as fits in what's left of the page, so it never needs scrolling:
    // the space down to the window's bottom, less the card's padding.
    const float avail = ImGui::GetContentRegionAvail().x;
    // Below the test come the card's bottom padding (16), the gap after the card (10)
    // and a few item spacings; all of it has to fit too.
    const auto& style = ImGui::GetStyle();
    // Measured in the page's own coordinates, so a page already scrolled down
    // doesn't make the test bigger and keep the scroll bar.
    const float bottom = ImGui::GetWindowHeight() - style.WindowPadding.y - (16.0f + 10.0f + 6.0f) * scale - style.ItemSpacing.y * 3.0f;
    const float room = bottom - ImGui::GetCursorPosY();
    const float width = std::min(std::max(std::min(room * 2.0f, 440.0f * scale), 200.0f * scale), avail);
    const float height = width * 0.5f;
    // Centred under the pad's row.
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x + (avail - width) * 0.5f, ImGui::GetCursorScreenPos().y));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(width, height));
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(WindowColor), 16.0f * scale);
    const ImU32 off = ImGui::GetColorU32(Fade(ImGui::GetStyle().Colors[ImGuiCol_Text], 0.25f));
    const ImU32 on = ImGui::GetColorU32(Accent);
    const auto pressed = [&](SDL_GamepadButton button) { return SDL_GetGamepadButton(pad, button); };
    const auto button = [&](ImVec2 c, float r, SDL_GamepadButton which) { draw->AddCircleFilled(c, r, pressed(which) ? on : off); };
    const float u = width / 22.0f;
    // Face buttons on the right, d-pad on the left.
    const ImVec2 face(at.x + u * 17, at.y + u * 4.2f);
    button(ImVec2(face.x, face.y - u * 1.3f), u * 0.6f, SDL_GAMEPAD_BUTTON_NORTH);
    button(ImVec2(face.x, face.y + u * 1.3f), u * 0.6f, SDL_GAMEPAD_BUTTON_SOUTH);
    button(ImVec2(face.x - u * 1.3f, face.y), u * 0.6f, SDL_GAMEPAD_BUTTON_WEST);
    button(ImVec2(face.x + u * 1.3f, face.y), u * 0.6f, SDL_GAMEPAD_BUTTON_EAST);
    const ImVec2 dpad(at.x + u * 5, at.y + u * 4.2f);
    const auto arm = [&](float dx, float dy, SDL_GamepadButton which) {
        const ImVec2 c(dpad.x + dx * u * 1.2f, dpad.y + dy * u * 1.2f);
        draw->AddRectFilled(ImVec2(c.x - u * 0.55f, c.y - u * 0.55f), ImVec2(c.x + u * 0.55f, c.y + u * 0.55f), pressed(which) ? on : off, u * 0.15f);
    };
    arm(0, -1, SDL_GAMEPAD_BUTTON_DPAD_UP);
    arm(0, 1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    arm(-1, 0, SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    arm(1, 0, SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    // Shoulders and triggers along the top.
    const auto bar = [&](float x, SDL_GamepadButton bumper, SDL_GamepadAxis trigger) {
        draw->AddRectFilled(ImVec2(at.x + x, at.y + u * 0.5f), ImVec2(at.x + x + u * 3, at.y + u * 1.1f), pressed(bumper) ? on : off, u * 0.3f);
        const float t = static_cast<float>(SDL_GetGamepadAxis(pad, trigger)) / 32767.0f;
        draw->AddRect(ImVec2(at.x + x + u * 3.4f, at.y + u * 0.3f), ImVec2(at.x + x + u * 3.9f, at.y + u * 1.6f), off, u * 0.1f);
        draw->AddRectFilled(ImVec2(at.x + x + u * 3.4f, at.y + u * 1.6f - u * 1.3f * std::clamp(t, 0.0f, 1.0f)), ImVec2(at.x + x + u * 3.9f, at.y + u * 1.6f), on, u * 0.1f);
    };
    bar(u * 2.5f, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    bar(u * 15.5f, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    // Sticks, with AnyPS5's default dead zone of 0 shown as the centre dot.
    const auto stick = [&](ImVec2 c, SDL_GamepadAxis ax, SDL_GamepadAxis ay, SDL_GamepadButton click) {
        const float r = u * 1.6f;
        draw->AddCircle(c, r, off, 0, 1.5f * scale);
        const float x = static_cast<float>(SDL_GetGamepadAxis(pad, ax)) / 32767.0f;
        const float y = static_cast<float>(SDL_GetGamepadAxis(pad, ay)) / 32767.0f;
        draw->AddCircleFilled(ImVec2(c.x + std::clamp(x, -1.0f, 1.0f) * r, c.y + std::clamp(y, -1.0f, 1.0f) * r), u * 0.55f, pressed(click) ? on : ImGui::GetColorU32(ImGuiCol_Text));
    };
    stick(ImVec2(at.x + u * 8, at.y + u * 8.2f), SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, SDL_GAMEPAD_BUTTON_LEFT_STICK);
    stick(ImVec2(at.x + u * 14, at.y + u * 8.2f), SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
    // Options, Create and the touchpad in the middle.
    button(ImVec2(at.x + u * 9, at.y + u * 3), u * 0.35f, SDL_GAMEPAD_BUTTON_BACK);
    button(ImVec2(at.x + u * 13, at.y + u * 3), u * 0.35f, SDL_GAMEPAD_BUTTON_START);
    draw->AddRectFilled(ImVec2(at.x + u * 9.6f, at.y + u * 2), ImVec2(at.x + u * 12.4f, at.y + u * 4.6f), pressed(SDL_GAMEPAD_BUTTON_TOUCHPAD) ? on : off, u * 0.3f);
    button(ImVec2(at.x + u * 11, at.y + u * 5.6f), u * 0.4f, SDL_GAMEPAD_BUTTON_GUIDE);
}

void LauncherApp::OpenSettings() {
    draft_ = settings_;
    draftProfile_ = profileSettings_;
    savedGames_.reset();  // counted again: a run may have saved
    StorageChanged();
    storageError_.clear();
    RefreshDevices();
    saveError_.clear();
    openSettings_ = true;
    focusSettingsPage_ = tvOn_ || ImGui::GetIO().NavVisible;
}

void LauncherApp::FollowWindow(float widthShare, float heightShare) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float margin = 24.0f * scale_;
    // In TV mode, between the tab bar and the hints, so both stay in sight.
    ImVec2 area = viewport->WorkSize;
    ImVec2 center = viewport->GetCenter();
    if (tvOn_ && tvBottom_ > tvTop_) {
        area.y = tvBottom_ - tvTop_ + margin * 2;
        center.y = (tvTop_ + tvBottom_) * 0.5f;
    }
    const ImVec2 room(std::max(200.0f, area.x - margin * 2), std::max(160.0f, area.y - margin * 2));
    const ImVec2 size(std::min(room.x, std::max(area.x * widthShare, std::min(room.x, 560.0f * scale_))),
                      std::min(room.y, std::max(area.y * (tvOn_ ? 1.0f : heightShare), std::min(room.y, 360.0f * scale_))));
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
}

void LauncherApp::FolderField(const char* label, const char* note, const char* id, const std::string& hint, std::string& value, float width) {
    ImGui::TextUnformatted(label);
    if (note != nullptr) ImGui::TextColored(Dim, "%s", note);
    const auto& style = ImGui::GetStyle();
    const float browse = ImGui::CalcTextSize(T("Browse...")).x + style.FramePadding.x * 2 + style.ItemSpacing.x;
    if (width > 0.0f) ImGui::SetNextItemWidth(width - browse);
    else ImGui::SetNextItemWidth(-browse);
    ImGui::InputTextWithHint(id, hint.c_str(), &value);
    ImGui::SameLine();
    ImGui::PushID(id);
    ImGui::BeginDisabled(Picker().IsOpen());
    if (ImGui::Button(T("Browse..."))) Picker().Open(window_, &value);
    ImGui::EndDisabled();
    ImGui::PopID();
}

void LauncherApp::DrawPageGlyph(ImDrawList* draw, SettingsPage page, ImVec2 c, float r, ImU32 ink) {
    const float s = scale_;
    const float line = 1.6f * s;
    switch (page) {
    case SettingsPage::Library:  // a folder
        draw->AddRect(ImVec2(c.x - r, c.y - r * 0.55f), ImVec2(c.x + r, c.y + r * 0.75f), ink, 2 * s, 0, line);
        draw->AddLine(ImVec2(c.x - r, c.y - r * 0.55f), ImVec2(c.x - r * 0.15f, c.y - r * 0.55f), ink, line * 1.8f);
        break;
    case SettingsPage::Games:  // a play triangle in a circle
        draw->AddCircle(c, r, ink, 0, line);
        draw->AddTriangleFilled(ImVec2(c.x - r * 0.3f, c.y - r * 0.45f), ImVec2(c.x - r * 0.3f, c.y + r * 0.45f), ImVec2(c.x + r * 0.5f, c.y), ink);
        break;
    case SettingsPage::Appearance:  // half a moon in a circle
        draw->AddCircle(c, r, ink, 0, line);
        draw->PathArcTo(c, r, -1.5707963f, 1.5707963f, 16);
        draw->PathFillConvex(ink);
        break;
    case SettingsPage::Controls:  // a pad: body and two buttons
        draw->AddRect(ImVec2(c.x - r * 1.1f, c.y - r * 0.55f), ImVec2(c.x + r * 1.1f, c.y + r * 0.6f), ink, r * 0.5f, 0, line);
        draw->AddLine(ImVec2(c.x - r * 0.75f, c.y), ImVec2(c.x - r * 0.25f, c.y), ink, line);
        draw->AddLine(ImVec2(c.x - r * 0.5f, c.y - r * 0.25f), ImVec2(c.x - r * 0.5f, c.y + r * 0.25f), ink, line);
        draw->AddCircleFilled(ImVec2(c.x + r * 0.5f, c.y), r * 0.15f, ink);
        break;
    case SettingsPage::Saves:  // a floppy disk, as everywhere else for saves
        DrawDetailGlyph(draw, DetailGlyph::Save, c, r * 1.1f, ink);
        break;
    case SettingsPage::Playing:  // a trophy cup
        draw->AddRectFilled(ImVec2(c.x - r * 0.6f, c.y - r * 0.8f), ImVec2(c.x + r * 0.6f, c.y + r * 0.05f), ink, r * 0.5f, ImDrawFlags_RoundCornersBottom);
        draw->AddLine(ImVec2(c.x, c.y), ImVec2(c.x, c.y + r * 0.55f), ink, line);
        draw->AddLine(ImVec2(c.x - r * 0.45f, c.y + r * 0.7f), ImVec2(c.x + r * 0.45f, c.y + r * 0.7f), ink, line * 1.3f);
        break;
    case SettingsPage::Storage:  // a drive: a box with a light
        draw->AddRect(ImVec2(c.x - r, c.y - r * 0.6f), ImVec2(c.x + r, c.y + r * 0.6f), ink, r * 0.25f, 0, line);
        draw->AddLine(ImVec2(c.x - r, c.y + r * 0.1f), ImVec2(c.x + r, c.y + r * 0.1f), ink, line);
        draw->AddCircleFilled(ImVec2(c.x + r * 0.6f, c.y + r * 0.36f), r * 0.13f, ink);
        break;
    case SettingsPage::Launcher:  // an i in a circle
        draw->AddCircle(c, r, ink, 0, line);
        draw->AddCircleFilled(ImVec2(c.x, c.y - r * 0.42f), r * 0.13f, ink);
        draw->AddLine(ImVec2(c.x, c.y - r * 0.1f), ImVec2(c.x, c.y + r * 0.5f), ink, line * 1.2f);
        break;
    }
}

bool LauncherApp::EyeButton(const char* id, bool shown) {
    const float size = ImGui::GetFrameHeight();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size), ImGuiButtonFlags_EnableNav);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetTooltip("%s", shown ? T("Hide the key") : T("Show the key"));
    auto* draw = ImGui::GetWindowDrawList();
    const auto& colors = ImGui::GetStyle().Colors;
    draw->AddRectFilled(at, ImVec2(at.x + size, at.y + size), ImGui::GetColorU32(hovered ? colors[ImGuiCol_ButtonHovered] : WindowColor), ImGui::GetStyle().FrameRounding);
    const ImVec2 c(at.x + size * 0.5f, at.y + size * 0.5f);
    const float w = size * 0.32f;
    const float h = size * 0.18f;
    const ImU32 ink = ImGui::GetColorU32(hovered ? colors[ImGuiCol_Text] : Dim);
    const float line = std::max(1.3f, 1.5f * scale_);
    // The eye's outline: two curves meeting at the corners.
    draw->AddBezierQuadratic(ImVec2(c.x - w, c.y), ImVec2(c.x, c.y - h * 2.0f), ImVec2(c.x + w, c.y), ink, line, 16);
    draw->AddBezierQuadratic(ImVec2(c.x - w, c.y), ImVec2(c.x, c.y + h * 2.0f), ImVec2(c.x + w, c.y), ink, line, 16);
    draw->AddCircleFilled(c, h * 0.75f, ink);
    if (!shown) {
        draw->AddLine(ImVec2(c.x - w * 0.9f, c.y + h * 1.6f), ImVec2(c.x + w * 0.9f, c.y - h * 1.6f), ImGui::GetColorU32(WindowColor), line * 3.0f);
        draw->AddLine(ImVec2(c.x - w * 0.9f, c.y + h * 1.6f), ImVec2(c.x + w * 0.9f, c.y - h * 1.6f), ink, line);
    }
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

bool LauncherApp::Toggle(const char* id, bool* value) {
    const float s = scale_;
    const float h = 22.0f * s;
    const float w = 40.0f * s;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float frame = ImGui::GetFrameHeight();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, std::max(h, frame)), ImGuiButtonFlags_EnableNav);
    if (pressed) *value = !*value;
    const bool hovered = ImGui::IsItemHovered();
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    auto* storage = ImGui::GetStateStorage();
    const ImGuiID key = ImGui::GetItemID();
    float t = storage->GetFloat(key, *value ? 1.0f : 0.0f);
    const float target = *value ? 1.0f : 0.0f;
    t += (target - t) * std::min(1.0f, ImGui::GetIO().DeltaTime * 18.0f);
    if (std::fabs(target - t) < 0.01f) t = target;
    storage->SetFloat(key, t);
    auto* draw = ImGui::GetWindowDrawList();
    const float top = at.y + (std::max(h, frame) - h) * 0.5f;
    const ImVec4 off = Fade(Dim, hovered ? 0.6f : 0.45f);
    ImVec4 track(off.x + (Accent.x - off.x) * t, off.y + (Accent.y - off.y) * t, off.z + (Accent.z - off.z) * t, 1.0f);
    if (disabled) track.w = 0.45f;
    draw->AddRectFilled(ImVec2(at.x, top), ImVec2(at.x + w, top + h), ImGui::GetColorU32(track), h * 0.5f);
    const float knob = h * 0.5f - 3.0f * s;
    const ImVec2 kc(at.x + h * 0.5f + (w - h) * t, top + h * 0.5f);
    draw->AddCircleFilled(ImVec2(kc.x, kc.y + 1.0f * s), knob, IM_COL32(0, 0, 0, 40));
    draw->AddCircleFilled(kc, knob, disabled ? IM_COL32(255, 255, 255, 150) : IM_COL32_WHITE);
    if (hovered && !disabled) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

// The part VolumeSlider and CoverSizeSlider share; the slider is the last item.
void LauncherApp::DrawSliderTrack(float left, float right, float middle, float fraction, bool hovered, bool active, bool disabled) {
    const float s = scale_;
    // The knob grows while the mouse is on it or drags it, eased like Toggle's knob.
    const float grow = active ? 1.0f : hovered ? 0.6f : 0.0f;
    auto* storage = ImGui::GetStateStorage();
    const ImGuiID key = ImGui::GetItemID();
    float t = storage->GetFloat(key, grow);
    t += (grow - t) * std::min(1.0f, ImGui::GetIO().DeltaTime * 18.0f);
    if (std::fabs(grow - t) < 0.01f) t = grow;
    storage->SetFloat(key, t);

    auto* draw = ImGui::GetWindowDrawList();
    const float alpha = disabled ? 0.45f : 1.0f;
    // Track: a slim rounded bar, filled with the accent up to the value.
    const float bar = 6.0f * s;
    const float fill = left + (right - left) * fraction;
    const ImVec4 empty = Fade(Dim, hovered ? 0.45f : 0.32f);
    draw->AddRectFilled(ImVec2(left, middle - bar * 0.5f), ImVec2(right, middle + bar * 0.5f), ImGui::GetColorU32(Fade(empty, alpha)), bar * 0.5f);
    if (fraction > 0.0f) {
        const ImVec4 accent = active ? AccentActive : hovered ? AccentHover : Accent;
        draw->AddRectFilled(ImVec2(left, middle - bar * 0.5f), ImVec2(std::max(fill, left + bar), middle + bar * 0.5f), ImGui::GetColorU32(Fade(accent, alpha)), bar * 0.5f);
    }
    const float knob = (6.0f + 2.5f * t) * s;
    if (active) draw->AddCircleFilled(ImVec2(fill, middle), knob + 5.0f * s, ImGui::GetColorU32(Fade(Accent, 0.22f)));  // a halo while dragging
    draw->AddCircleFilled(ImVec2(fill, middle + 1.0f * s), knob, IM_COL32(0, 0, 0, 45));
    draw->AddCircleFilled(ImVec2(fill, middle), knob, disabled ? IM_COL32(255, 255, 255, 150) : IM_COL32_WHITE);
}

// Left and right change the slider that has the focus instead of moving on from it.
static void KeepSideKeys() {
    if (!ImGui::IsItemFocused()) return;
    for (const auto key : {ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight}) ImGui::SetKeyOwner(key, ImGui::GetItemID());
}

bool LauncherApp::VolumeSlider(const char* id, int* value, float width) {
    const float s = scale_;
    const float height = std::max(ImGui::GetFrameHeight(), 24.0f * s);
    const float icon = 22.0f * s;
    const float gap = 10.0f * s;
    const float labelWidth = std::max(ImGui::CalcTextSize("100%").x, ImGui::CalcTextSize(T("Off")).x);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float trackLeft = at.x + icon + gap;
    const float trackRight = at.x + width - labelWidth - gap;
    const float trackWidth = std::max(1.0f, trackRight - trackLeft);
    const int before = *value;

    ImGui::InvisibleButton(id, ImVec2(width, height), ImGuiButtonFlags_EnableNav);
    KeepSideKeys();
    const bool dragged = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);  // not Enter or the pad on it
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    auto* storage = ImGui::GetStateStorage();
    const ImGuiID remembered = ImGui::GetID("##unmuted");  // the volume to go back to after a mute
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (dragged && ImGui::IsItemActivated() && mouse.x < trackLeft - gap * 0.5f) {
        // The speaker: mute, or back to the volume it had.
        if (*value > 0) {
            storage->SetInt(remembered, *value);
            *value = 0;
        } else {
            *value = std::clamp(storage->GetInt(remembered, 50), 5, 100);
        }
        storage->SetBool(ImGui::GetID("##speaker"), true);
    } else if (dragged && ImGui::IsItemActivated()) {
        storage->SetBool(ImGui::GetID("##speaker"), false);
    }
    if (dragged && !storage->GetBool(ImGui::GetID("##speaker"), false)) {
        *value = static_cast<int>(std::lround(std::clamp((mouse.x - trackLeft) / trackWidth, 0.0f, 1.0f) * 100.0f));
    }
    if (ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY)) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) *value = std::clamp((*value / 5 + (wheel > 0 ? 1 : -1)) * 5, 0, 100);
    }
    if (ImGui::IsItemFocused()) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft)) *value = std::max(0, (*value + 4) / 5 * 5 - 5);
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight)) *value = std::min(100, *value / 5 * 5 + 5);
    }
    *value = std::clamp(*value, 0, 100);

    auto* draw = ImGui::GetWindowDrawList();
    const float middle = at.y + height * 0.5f;
    const float alpha = disabled ? 0.45f : 1.0f;
    const ImU32 ink = ImGui::GetColorU32(Fade(*value > 0 ? ImGui::GetStyle().Colors[ImGuiCol_Text] : Dim, alpha * (hovered && mouse.x < trackLeft - gap * 0.5f ? 1.0f : 0.85f)));

    // Speaker: a box and a cone, then one to three waves for the level, or a cross for off.
    const float u = icon / 22.0f;
    const float left = at.x + 2.0f * u;
    draw->AddRectFilled(ImVec2(left, middle - 3.5f * u), ImVec2(left + 4.5f * u, middle + 3.5f * u), ink, 1.0f * u);
    draw->AddQuadFilled(ImVec2(left + 4.0f * u, middle - 3.5f * u), ImVec2(left + 10.0f * u, middle - 8.0f * u), ImVec2(left + 10.0f * u, middle + 8.0f * u),
                        ImVec2(left + 4.0f * u, middle + 3.5f * u), ink);
    const ImVec2 waves(left + 10.5f * u, middle);
    if (*value == 0) {
        const float x = left + 15.5f * u;
        draw->AddLine(ImVec2(x - 3.5f * u, middle - 3.5f * u), ImVec2(x + 3.5f * u, middle + 3.5f * u), ink, 1.8f * u);
        draw->AddLine(ImVec2(x - 3.5f * u, middle + 3.5f * u), ImVec2(x + 3.5f * u, middle - 3.5f * u), ink, 1.8f * u);
    } else {
        const int count = *value <= 33 ? 1 : *value <= 66 ? 2 : 3;
        for (int i = 0; i < count; ++i) {
            draw->PathArcTo(waves, (3.5f + 3.2f * static_cast<float>(i)) * u, -0.9f, 0.9f, 10);
            draw->PathStroke(ink, 0, 1.5f * u);
        }
    }

    DrawSliderTrack(trackLeft, trackRight, middle, static_cast<float>(*value) / 100.0f, hovered, active, disabled);

    // Value, right-aligned so the track doesn't move as it changes.
    const std::string label = *value == 0 ? std::string(T("Off")) : std::to_string(*value) + "%";
    const ImVec2 size = ImGui::CalcTextSize(label.c_str());
    draw->AddText(ImVec2(at.x + width - size.x, middle - size.y * 0.5f), ImGui::GetColorU32(Fade(*value > 0 ? ImGui::GetStyle().Colors[ImGuiCol_Text] : Dim, alpha)), label.c_str());

    if (hovered && !disabled) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (hovered && !active && mouse.x < trackLeft - gap * 0.5f) ImGui::SetTooltip("%s", *value > 0 ? T("Mute") : T("Unmute"));
    return *value != before;
}

bool LauncherApp::CoverSizeSlider(const char* id, int* value, float width) {
    const float s = scale_;
    const float height = std::max(ImGui::GetFrameHeight(), 24.0f * s);
    const float smallCover = 8.0f * s;
    const float largeCover = 15.0f * s;
    const float gap = 12.0f * s;
    const float labelWidth = ImGui::CalcTextSize("200%").x;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float trackLeft = at.x + smallCover + gap;
    const float trackRight = at.x + width - labelWidth - gap * 2 - largeCover;
    const float middle = at.y + height * 0.5f;
    const int before = *value;

    ImGui::InvisibleButton(id, ImVec2(width, height), ImGuiButtonFlags_EnableNav);
    KeepSideKeys();
    const bool dragged = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);  // not Enter or the pad on it
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    constexpr int range = MaxCoverSize - MinCoverSize;
    if (dragged) {
        const float part = std::clamp((ImGui::GetIO().MousePos.x - trackLeft) / std::max(1.0f, trackRight - trackLeft), 0.0f, 1.0f);
        *value = MinCoverSize + static_cast<int>(std::lround(part * static_cast<float>(range) / 5.0f)) * 5;
    }
    int step = 0;
    if (ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY)) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) step = wheel > 0 ? 1 : -1;
    }
    if (ImGui::IsItemFocused()) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft)) step = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight)) step = 1;
    }
    *value = std::clamp(*value + step * 10, MinCoverSize, MaxCoverSize);

    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 ink = ImGui::GetColorU32(Fade(Dim, disabled ? 0.45f : 1.0f));
    const auto cover = [&](float left, float side) {
        draw->AddRect(ImVec2(left, middle - side * 0.5f), ImVec2(left + side, middle + side * 0.5f), ink, 2.0f * s, 0, 1.5f * s);
    };
    cover(at.x, smallCover);
    cover(trackRight + gap, largeCover);
    DrawSliderTrack(trackLeft, trackRight, middle, static_cast<float>(*value - MinCoverSize) / static_cast<float>(range), hovered, active, disabled);

    const std::string label = std::to_string(*value) + "%";
    const ImVec2 size = ImGui::CalcTextSize(label.c_str());
    draw->AddText(ImVec2(at.x + width - size.x, middle - size.y * 0.5f), ImGui::GetColorU32(disabled ? Dim : ImGui::GetStyle().Colors[ImGuiCol_Text]), label.c_str());
    if (hovered && !disabled) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return *value != before;
}

void LauncherApp::ToggleRow(const char* id, const char* title, const char* note, bool* value) {
    SettingRow(id, title, note, 40.0f * scale_, [&] { Toggle("##toggle", value); });
}

void LauncherApp::GroupLabel(const char* text) {
    ImGui::Dummy(ImVec2(0, 4.0f * scale_));
    ImGui::TextColored(Dim, "%s", text);
    ImGui::Dummy(ImVec2(0, 2.0f * scale_));
}

void LauncherApp::DrawSettingsNav(float width) {
    ImGui::BeginChild("settings-nav", ImVec2(width, 0), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    const float s = scale_;
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), ImGui::GetColorU32(Card), 14.0f * s);
    const float pad = 14.0f * s;
    ImGui::SetCursorScreenPos(ImVec2(origin.x + pad + 6 * s, origin.y + pad + 4 * s));
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.35f);
    ImGui::TextUnformatted(T("Settings"));
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(origin.x + pad + 6 * s, ImGui::GetCursorScreenPos().y));
    ImGui::TextColored(Dim, T("Profile %s"), layout_.profile.c_str());
    float y = ImGui::GetCursorScreenPos().y + 12 * s;
    const float rowHeight = 38.0f * s;
    for (const auto& page : SettingsPages) {
        const ImVec2 at(origin.x + pad * 0.6f, y);
        const ImVec2 end(origin.x + size.x - pad * 0.6f, y + rowHeight);
        ImGui::SetCursorScreenPos(at);
        ImGui::PushID(static_cast<int>(page.page));
        const bool clicked = ImGui::InvisibleButton("page", ImVec2(end.x - at.x, rowHeight), ImGuiButtonFlags_EnableNav);
        const bool hovered = ImGui::IsItemHovered();
        // The pad or the keys start on the page shown, and come back to it; moving onto another shows it.
        if (page.page == settingsPage_ && focusSettingsPage_) {
            focusSettingsPage_ = false;
            FocusLastItem();
        } else if (!focusSettingsPage_ && ImGui::IsItemFocused() && ImGui::GetIO().NavVisible && ImGui::GetCurrentContext()->NavJustMovedToId == ImGui::GetItemID()) {
            // (Coming from the page itself, it goes to the row of that page, not to the nearest one.)
            if (settingsListHad_) settingsPage_ = page.page;
            else focusSettingsPage_ = true;
        }
        // Right goes into the page (as a press does), wherever its first setting is: ImGui
        // moves sideways only to something at the same height.
        if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
            for (const auto key : {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight}) {
                if (ImGui::IsKeyPressed(key, false)) enterSettingsPage_ = true;
                ImGui::SetKeyOwner(key, ImGui::GetItemID());
            }
            if (clicked) enterSettingsPage_ = true;
        }
        ImGui::PopID();
        // (A quick press while the pad is still on its way to the shown page's row goes into that page.)
        if (clicked && (settingsListHad_ || !ImGui::GetIO().NavVisible)) settingsPage_ = page.page;
        const bool current = settingsPage_ == page.page;
        if (current) {
            draw->AddRectFilled(at, end, ImGui::GetColorU32(Fade(Accent, 0.18f)), 9 * s);
            draw->AddRectFilled(ImVec2(at.x, at.y + rowHeight * 0.25f), ImVec2(at.x + 3 * s, at.y + rowHeight * 0.75f), ImGui::GetColorU32(Accent), 2 * s);
        } else if (hovered) {
            draw->AddRectFilled(at, end, ImGui::GetColorU32(CardHover), 9 * s);
        }
        const ImU32 ink = ImGui::GetColorU32(current ? Accent : Dim);
        DrawPageGlyph(draw, page.page, ImVec2(at.x + 22 * s, at.y + rowHeight * 0.5f), 7.5f * s, ink);
        draw->AddText(ImVec2(at.x + 42 * s, at.y + (rowHeight - ImGui::GetTextLineHeight()) * 0.5f), ImGui::GetColorU32(current ? ImGuiCol_Text : ImGuiCol_Text),
                      T(page.title));
        y += rowHeight + 2 * s;
    }
    settingsListHad_ = ImGui::IsWindowFocused() && !focusSettingsPage_;
    ImGui::EndChild();
}

float LauncherApp::AboutButtonWidth() {
    float widest = ImGui::GetFontSize() * 9.0f;
    for (const char* label : {T("Check for updates"), T("Launcher on GitHub"), T("AnyPS5 on GitHub"), T("Update to v00.00.00")}) {
        widest = std::max(widest, ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 4);
    }
    return widest;
}

void LauncherApp::DrawSettingsPage(float width) {
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const SettingsPageText* text = &SettingsPages[0];
    for (const auto& page : SettingsPages) {
        if (page.page == settingsPage_) text = &page;
    }
    ImGui::PushFont(nullptr, style.FontSizeBase * 1.7f);
    ImGui::TextUnformatted(T(text->title));
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(Dim, "%s", T(text->note));
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 10 * s));
    const float button = ImGui::GetFontSize() * 9.0f;

    switch (settingsPage_) {
    case SettingsPage::Library:
        CardBlock("folders", [&](float inner) {
            FolderField(T("PS5 games"), T("Scanned for game folders and .zar archives."), "##games", T("the folder that holds your PS5 games"), draft_.gamesFolder, inner);
            ImGui::Spacing();
            FolderField(T("PS4 games"), T("Optional: a second folder, for your PS4 games. Both show in the library together."), "##ps4games", T("the folder that holds your PS4 games"),
                        draft_.ps4GamesFolder, inner);
            ImGui::Spacing();
            FolderField(T("Library"), T("Logs and shader caches; safe to delete, it is rebuilt."), "##library", ToUtf8(launcherFolder_ / "library"), draft_.libraryFolder, inner);
            ImGui::Spacing();
            FolderField(T("Userdata"), T("Profiles, saves and trophies: back this up. Keep it on the same drive as your games, so saves move instantly for each run."),
                        "##userdata", ToUtf8(launcherFolder_ / "userdata"), draft_.userdataFolder, inner);
        });
        break;
    case SettingsPage::Games: {
        GroupLabel(T("Converting"));
        SettingRow("versions", T("AnyPS5 version"), (T("Converts games at Install. Now: ") + CurrentVersionLabel() + ".").c_str(), button, [&] {
            if (ImGui::Button(T("Manage..."), FitLabel(T("Manage..."), ImVec2(button, 0)))) {
                openVersions_ = true;
                versionsInSettings_ = true;
            }
        });
        bool intel = UseIntelFlag(draft_, hostIntel_);
        const std::string cpu = cpuName_.empty() ? std::string(hostIntel_ ? T("an Intel CPU") : T("a CPU that isn't Intel")) : cpuName_;
        const std::string note = T("This PC has ") + cpu + ". " + (hostIntel_ ? T("On by default for Intel CPUs.") : T("Off by default; Intel CPUs need it.")) +
                                 (draft_.intelFlag ? T(" Changed from the default.") : "") + T(" Applies to games you install from now on.");
        SettingRow("intel", T("Intel flag (--to-intel)"), note.c_str(), 40.0f * s, [&] {
            if (Toggle("##intel", &intel)) draft_.intelFlag = intel == hostIntel_ ? std::nullopt : std::optional<bool>(intel);
        });
        bool windows = UseWindowsFlag(draft_, TargetIsWindows);
        const std::string windowsNote = std::string(TargetIsWindows ? T("On by default in the Windows launcher.") : T("Off by default in the Linux launcher; turn it on to convert games for Windows.")) +
                                        (draft_.windowsFlag ? T(" Changed from the default.") : "") + T(" Applies to games you install from now on.");
        SettingRow("windows", T("Windows flag (--windows)"), windowsNote.c_str(), 40.0f * s, [&] {
            if (Toggle("##windows", &windows)) draft_.windowsFlag = windows == TargetIsWindows ? std::nullopt : std::optional<bool>(windows);
        });
        GroupLabel(T("PS4 trophies"));
        {
            const bool valid = draft_.ps4TrophyKey.empty() || ParseTrophyKey(draft_.ps4TrophyKey).has_value();
            const char* note = draft_.ps4TrophyKey.empty() ? T("PS4 trophy lists are encrypted. Your console's trophy key (32 hex digits) opens them; the launcher doesn't include one.")
                               : valid                    ? T("Set. PS4 trophy lists show their names and grades.")
                                                          : T("Not a key: it needs 32 hex digits (0-9, A-F).");
            const float field = ImGui::GetFontSize() * 17.0f;
            SettingRow("ps4key", T("PS4 trophy key"), note, field, [&] {
                const float eye = ImGui::GetFrameHeight();
                ImGui::SetNextItemWidth(field - eye - ImGui::GetStyle().ItemSpacing.x);
                ImGui::InputTextWithHint("##ps4key", T("32 hex digits"), &draft_.ps4TrophyKey, showTrophyKey_ ? ImGuiInputTextFlags_None : ImGuiInputTextFlags_Password);
                ImGui::SameLine();
                if (EyeButton("##eye", showTrophyKey_)) showTrophyKey_ = !showTrophyKey_;
            });
        }
        GroupLabel(T("Online"));
        ToggleRow("online", T("Look up game updates"), T("Asks PROSPEROPatches.com (PS5) or ORBISPatches.com (PS4) for the selected game's region, publisher and newest update, with update notes for PS4 games. Only the title ID is sent; answers are kept for a day."),
                  &draft_.onlineInfo);
        break;
    }
    case SettingsPage::Appearance: {
        GroupLabel(T("Theme"));
        const float gap = 12.0f * s;
        const float cardWidth = std::min(190.0f * s, (width - gap * 2) / 3.0f);
        const ImVec2 card(cardWidth, cardWidth * 0.50f + ImGui::GetTextLineHeight() + 20 * s);
        const char* names[] = {T("Follow Windows"), T("Dark"), T("Light")};
        const char* values[] = {"system", "dark", "light"};
        for (int i = 0; i < 3; ++i) {
            if (i > 0) ImGui::SameLine(0, gap);
            ImGui::PushID(i);
            if (ChoiceCard("theme", card, draft_.theme == values[i], [&](ImDrawList* draw, ImVec2 at, ImVec2 end) {
                    const ImVec2 previewAt(at.x + 10 * s, at.y + 10 * s);
                    const ImVec2 previewEnd(end.x - 10 * s, at.y + cardWidth * 0.50f);
                    if (i == 0) {
                        const float mid = (previewAt.x + previewEnd.x) * 0.5f;
                        draw->PushClipRect(previewAt, ImVec2(mid, previewEnd.y), true);
                        DrawMiniWindow(draw, previewAt, previewEnd, DarkPalette);
                        draw->PopClipRect();
                        draw->PushClipRect(ImVec2(mid, previewAt.y), previewEnd, true);
                        DrawMiniWindow(draw, previewAt, previewEnd, LightPalette);
                        draw->PopClipRect();
                    } else {
                        DrawMiniWindow(draw, previewAt, previewEnd, i == 1 ? DarkPalette : LightPalette);
                    }
                    draw->AddText(ImVec2(at.x + 12 * s, end.y - ImGui::GetTextLineHeight() - 9 * s), ImGui::GetColorU32(ImGuiCol_Text), names[i]);
                })) {
                draft_.theme = values[i];
                auto& imguiStyle = ImGui::GetStyle();
                ApplyTheme(imguiStyle, WantDark(draft_.theme));
                imguiStyle.ScaleAllSizes(scale_);
                imguiStyle.FontScaleDpi = scale_;
            }
            ImGui::PopID();
        }
        ImGui::Dummy(ImVec2(0, 6 * s));
        GroupLabel(T("Library view"));
        const float viewWidth = std::min(290.0f * s, (width - gap) / 2.0f);
        const char* viewNames[] = {T("Grid"), T("Home row")};
        const char* viewNotes[] = {T("Covers in a grid, details on the side"), T("Big artwork, one game at a time")};
        const ImVec2 viewCard(viewWidth, ImGui::GetTextLineHeightWithSpacing() * 2 + 26 * s);
        for (int i = 0; i < 2; ++i) {
            if (i > 0) ImGui::SameLine(0, gap);
            ImGui::PushID(10 + i);
            if (ChoiceCard("view", viewCard, (draft_.view == "home") == (i == 1), [&](ImDrawList* draw, ImVec2 at, ImVec2) {
                    draw->AddText(ImVec2(at.x + 14 * s, at.y + 13 * s), ImGui::GetColorU32(ImGuiCol_Text), viewNames[i]);
                    draw->AddText(ImVec2(at.x + 14 * s, at.y + 13 * s + ImGui::GetTextLineHeightWithSpacing()), ImGui::GetColorU32(Dim), viewNotes[i]);
                })) {
                draft_.view = i == 1 ? "home" : "grid";
            }
            ImGui::PopID();
        }
        ImGui::Dummy(ImVec2(0, 4 * s));
        {
            const float field = std::min(ImGui::GetFontSize() * 16.0f, width * 0.45f);
            SettingRow("covers", T("Cover size"), T("How large the grid's covers are, whatever the window's size. Ctrl + mouse wheel over the grid changes it too."), field, [&] {
                CoverSizeSlider("##covers", &draft_.coverSize, field);
            });
            coverPreview_ = draft_.coverSize;
            SettingRow("music", T("Game music on Home"), T("The selected game's own music, as on the console's home screen, while the Home view is in front. Click the speaker to turn it off. Applies when you save."), field, [&] {
                VolumeSlider("##music", &draft_.homeMusicVolume, field);
            });
        }
        ToggleRow("tv", T("TV mode"),
                  T("Full screen and larger, for a controller from the couch: the Home row under tabs, the pad's buttons named along the bottom. F11 or the TV button on the top bar switches it at any time. Applies when you save."),
                  &draft_.tvMode);
        ImGui::Dummy(ImVec2(0, 6 * s));
        GroupLabel(T("Language"));
        {
            // The launcher's own language; games use the profile's console language.
            const float field = std::min(ImGui::GetFontSize() * 15.0f, width * 0.45f);
            SettingRow("language", T("Launcher language"), T("The language of the launcher's own texts. Games start in the profile's console language (Edit profile). Applies when you save."), field, [&] {
                LanguageCombo("##language", draft_.language, field);
            });
        }
        break;
    }
    case SettingsPage::Controls:
        GroupLabel(T("Keyboard and mouse"));
        SettingRow("keys", T("Keys for all games"), T("Every game of this profile starts from these. A game can change some of them for itself under Controls in its details."), button, [&] {
            if (ImGui::Button(T("Edit..."), FitLabel(T("Edit..."), ImVec2(button, 0)))) OpenProfileControls();
        });
        GroupLabel(T("Controllers"));
        CardBlock("pads", [&](float inner) {
            ImGui::TextColored(Dim, "%s", T("Pads the launcher sees now. Games read them through AnyPS5; the launcher can be used with one too (\xE2\x9C\x95 plays, \xE2\x96\xB3 opens a game's actions)."));
            ImGui::Spacing();
            DrawControllers(inner);
        });
        break;
    case SettingsPage::Saves:
        GroupLabel(T("Every game's saves"));
        DrawSavedGamesCard();
        CardBlock("sync", [&](float inner) {
            ImGui::TextUnformatted(T("Save sync"));
            ImGui::TextColored(Dim, "%s",
                               T("Through a folder your PCs all see (OneDrive, Dropbox, a USB stick, a network share). Before a game starts newer saves come in; after it ends this PC's go out. Whatever gets replaced is kept in the save backups first. The last 10 of those are kept for each game."));
            ImGui::Spacing();
            FolderField(T("Sync folder"), T("Empty: off."), "##sync", T("e.g. C:\\Users\\you\\OneDrive\\AnyPS5 saves"), draft_.syncFolder, inner);
            ImGui::Spacing();
            if (draft_.syncFolder.empty()) ImGui::TextColored(Dim, "%s", T("Off"));
            else ImGui::TextColored(Green, "%s", T("On: saves of each profile go to <folder>\\<profile>\\<title ID>"));
        });
        GroupLabel(T("Backup and restore"));
        DrawBackupCard();
        break;
    case SettingsPage::Playing:
        ToggleRow("hide", T("Minimize the launcher"), T("Once the game's window shows. It comes back when the game ends."), &draft_.hideWhilePlaying);
#ifdef _WIN32
        ToggleRow("overlay", T("In-game overlay"),
                  T("The PS or Guide button (or Share and Options together, or Shift+F1) opens a bar over the game: trophies, a screenshot, controllers, play time and Quit game."),
                  &draft_.gameOverlay);
#else
        ToggleRow("overlay", T("In-game overlay"),
                  T("The PS or Guide button (or Share and Options together) opens a bar over the game: trophies, a screenshot, controllers, play time and Quit game."),
                  &draft_.gameOverlay);
#endif
        GroupLabel(T("Trophies"));
        DrawTrophyCardSettings();
        GroupLabel(T("This PC"));
        DrawPcSettings(width);
        GroupLabel(T("Launch options"));
        CardBlock("launch", [&](float inner) {
            ImGui::TextUnformatted(T("Arguments for every game"));
            ImGui::TextColored(Dim, "%s", T("Passed to each game, before its own from Game settings. Quote a value with spaces: \"my value\"."));
            LaunchArgumentsField("##every-arguments", draft_.launch.arguments, inner);
            ImGui::Spacing();
            ImGui::TextUnformatted(T("Variables for every game"));
            ImGui::TextColored(Dim, "%s", T("For AnyPS5 options the launcher has no setting for. A game's own variable with the same name wins."));
            LaunchVariablesField("every-variables", draft_.launch.variables, inner);
        });
        break;
    case SettingsPage::Storage:
        DrawStorage();
        break;
    case SettingsPage::Launcher: {
        CardBlock("about", [&](float inner) {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float logo = 52.0f * s;
            DrawLogo(ImGui::GetWindowDrawList(), at, logo);
            ImGui::SetCursorScreenPos(ImVec2(at.x + logo + 16 * s, at.y + 4 * s));
            ImGui::BeginGroup();
            ImGui::PushFont(nullptr, style.FontSizeBase * 1.3f);
            ImGui::TextUnformatted(T("AnyPS5 Launcher"));
            ImGui::PopFont();
#ifdef LAUNCHER_VERSION
            ImGui::TextColored(Dim, T("Version %s  \xC2\xB7  GPL-2.0"), LAUNCHER_VERSION);
#endif
            ImGui::EndGroup();
            // The update state on the right.
            const float right = at.x + inner;
            const float buttonWidth = AboutButtonWidth();
            ImGui::SetCursorScreenPos(ImVec2(right - buttonWidth, at.y + (logo - ImGui::GetFrameHeight()) * 0.5f));
            if (launcherUpdate_) {
                ImGui::BeginDisabled(job_.Busy() || session_ != nullptr);
                if (PrimaryButton((LauncherUpdateReady() ? T("Update to ") + launcherUpdate_->release.tag : T("See ") + launcherUpdate_->release.tag).c_str(), ImVec2(buttonWidth, 0))) {
                    StartLauncherUpdate();
                }
                ImGui::EndDisabled();
            } else {
                ImGui::BeginDisabled(launcherReleases_.Running());
                if (ImGui::Button(launcherReleases_.Running() ? T("Checking...") : T("Check for updates"), ImVec2(buttonWidth, 0))) {
                    CheckLauncherUpdate();
                    CheckAnyPS5Update();
                }
                ImGui::EndDisabled();
            }
            ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + logo + 10 * s));
            if (launcherUpdate_) ImGui::TextColored(Green, T("%s is out."), launcherUpdate_->release.tag.c_str());
            else if (!launcherCheckError_.empty()) ImGui::TextColored(Amber, "%s", Elide(launcherCheckError_, inner).c_str());
            else if (launcherChecked_) ImGui::TextColored(Green, "%s", T("Up to date."));
            else ImGui::TextColored(Dim, "%s", T("Not checked yet."));
        });
        ToggleRow("check", T("Check for updates at start"), T("Looks at github.com/leskal/AnyPS5-Launcher/releases and downloads a new version in the background. Also shows a new AnyPS5 release at the top, which downloads only when you click it."), &draft_.checkUpdates);
        ToggleRow("logs", T("Built-in log viewer"), T("Open log shows a game's logs inside the launcher: colored by level, with a search, and following the log while the game runs. Off: logs open in the app that opens .log files."), &draft_.logViewer);
        GroupLabel(T("Links"));
        CardBlock("links", [&](float) {
            ImGui::TextColored(Dim, "%s", T("Links like anyps5://play/PPSA01234 start a game from anywhere: a shortcut, a browser, another app. Copy link is in a game's actions."));
            ImGui::Spacing();
            const ImVec2 linkButton(AboutButtonWidth(), 0);  // the size of Check for updates
            if (ImGui::Button(T("Launcher on GitHub"), linkButton)) SDL_OpenURL(("https://github.com/" + std::string(LauncherRepository)).c_str());
            ImGui::SameLine();
            if (ImGui::Button(T("AnyPS5 on GitHub"), linkButton)) SDL_OpenURL("https://github.com/boykopovar/AnyPS5");
        });
        break;
    }
    }
}

void LauncherApp::DrawSettings() {
    if (openSettings_) {
        ImGui::OpenPopup("Settings");
        openSettings_ = false;
    }
    // Follows the launcher's window every frame: resizing or maximising it resizes
    // Settings, and the page scrolls when there isn't room.
    FollowWindow(0.8f, 0.86f);
    if (!BeginDialog("Settings")) return;
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    bool cancel = false;
    const float side = std::clamp(ImGui::GetContentRegionAvail().x * 0.24f, 190.0f * s, 250.0f * s);
    DrawSettingsNav(side);
    ImGui::SameLine(0, 22.0f * s);

    ImGui::BeginGroup();
    const float pageLeft = ImGui::GetCursorScreenPos().x;
    const float width = ImGui::GetContentRegionAvail().x;
    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    const float footer = buttonHeight + style.ItemSpacing.y * 3 + 4.0f + (saveError_.empty() ? 0.0f : ImGui::GetTextLineHeightWithSpacing());
    BeginPadBody("settings-page", ImVec2(width, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    if (std::exchange(enterSettingsPage_, false)) StartPadBody();
    // Back on the pad ends its test, whose Stop test it can't press meanwhile.
    const bool endTest = padTesting_ && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && BackAllowed() && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    if (endTest) padTest_ = 0;
    // On a pad, back from a page's settings goes to the list of pages first: it doesn't drop the changes at once.
    const bool backToPages = !endTest && tvOn_ && settingsPageHad_ && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && BackAllowed() &&
                             ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    if (backToPages) focusSettingsPage_ = true;
    DrawSettingsPage(ImGui::GetContentRegionAvail().x - style.ScrollbarSize * 0.5f);
    settingsPageHad_ = ImGui::IsWindowFocused() && ImGui::GetIO().NavVisible;  // (back has let go of it by the next frame)
    EndPadBody();

    if (!saveError_.empty()) ImGui::TextColored(Red, "%s", Elide(saveError_, width).c_str());
    ImGui::Spacing();
    const float buttonWidth = ImGui::GetFontSize() * 6.5f;
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(Dim, "%s", T("Changes take effect when you save."));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(T("Saved in %s"), ToUtf8(settingsFile_).c_str());
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(pageLeft + width - buttonWidth * 2 - style.ItemSpacing.x, ImGui::GetCursorScreenPos().y));
    ImGui::BeginDisabled(Picker().IsOpen());
    if (ImGui::Button(T("Cancel"), FitLabel(T("Cancel"), ImVec2(buttonWidth, buttonHeight))) || (!endTest && !backToPages && BackPressed())) cancel = true;
    ImGui::SameLine();
    if (PrimaryButton(T("Save"), ImVec2(buttonWidth, buttonHeight))) {
        try {
            const auto library = EffectiveLibrary(draft_, launcherFolder_);
            const auto userdata = EffectiveUserdata(draft_, launcherFolder_);
            for (const auto& games : GameFolders(draft_)) {
                for (const auto& [label, folder] : {std::pair{"library", library}, std::pair{"userdata", userdata}}) {
                    const auto relative = folder.lexically_normal().lexically_relative(games);
                    if (!relative.empty() && ToUtf8(*relative.begin()) != "..") {
                        throw std::runtime_error(std::string(T("the ")) + label + T(" folder is inside a games folder (") + ToUtf8(games) + T("); choose another place"));
                    }
                }
            }
            if (const auto check = CheckVariables(draft_.launch.variables); check.problem != VariableProblem::None) throw std::runtime_error(VariableProblemText(check));
            draft_.launch.variables = UsableVariables(draft_.launch.variables);
            // The AnyPS5 version is chosen in "AnyPS5 versions", not here: keep whatever is current.
            draft_.anyps5Folder = settings_.anyps5Folder;
            draft_.anyps5Version = settings_.anyps5Version;
            // The console may have been moved, closed or its text resized from its own window meanwhile.
            draft_.console = settings_.console;
            draft_.consoleHeight = settings_.consoleHeight;
            draft_.logTextSize = settings_.logTextSize;
            draft_.consoleWindow = settings_.consoleWindow;
            SaveSettings(settingsFile_, draft_);
            const bool gamesChanged = draft_.gamesFolder != settings_.gamesFolder || draft_.ps4GamesFolder != settings_.ps4GamesFolder;
            if (draft_.ps4TrophyKey != settings_.ps4TrophyKey) {
                trophies_.clear();  // read the lists again with the new key
                trophyAsked_.clear();
            }
            const bool languageChanged = draft_.language != settings_.language;
            settings_ = draft_;
            settingsError_.clear();
            if (languageChanged) languageWanted_ = true;  // switched before the next frame, not in the middle of this one
            ApplySettings();
            ApplyCurrentTheme();
            CreateProfile(layout_);
            SaveProfile(layout_, draftProfile_);
            profileSettings_ = draftProfile_;
            profiles_ = ListProfiles(layout_.userdata);
            if (gamesChanged || !scanned_) {
                result_ = {};
                scanned_ = false;
                icons_->Clear();
            }
            rescanWanted_ = true;
            ImGui::CloseCurrentPopup();
        } catch (const std::exception& failure) {
            saveError_ = std::string(T("Could not save: ")) + failure.what();
        }
    }
    ImGui::EndDisabled();
    if (cancel && !Picker().IsOpen()) {
        ApplyCurrentTheme();  // undo a previewed appearance
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndGroup();
    if (controlsScope_ == 1) DrawControls();
    if (savesInSettings_) DrawSaves();
    // Opened from the Games page: on top of Settings, so the unsaved changes stay.
    if (versionsInSettings_) {
        DrawVersions();
        if (!openVersions_ && !ImGui::IsPopupOpen("AnyPS5 versions")) versionsInSettings_ = false;
    }
    ImGui::EndPopup();
}

void LauncherApp::RefreshDevices() {
    ++devicesAsked_;
    cards_.reset();
    microphones_.reset();
}

void LauncherApp::WantGraphicsCards() {
    if (auto cards = cardsLoader_.Take(); cards && cards->first == devicesAsked_) cards_ = std::move(cards->second);
    if (!cards_ && !cardsLoader_.Running()) cardsLoader_.Start([asked = devicesAsked_] { return std::pair(asked, GraphicsCards()); });
}

void LauncherApp::DeviceCombo(const char* id, std::string& value, const std::vector<std::string>& devices, const std::vector<std::pair<std::string, std::string>>& first,
                              bool looking) {
    std::string shown = value;
    bool known = std::find(devices.begin(), devices.end(), value) != devices.end();
    for (const auto& [stored, label] : first) {
        if (value != stored) continue;
        shown = label;
        known = true;
    }
    if (!known && !looking) shown = Fmt(T("{0} (not found now)"), {value});
    if (!ImGui::BeginCombo(id, shown.c_str())) return;
    for (const auto& [stored, label] : first) {
        ImGui::PushID(stored.c_str());
        if (ImGui::Selectable(label.c_str(), value == stored)) value = stored;
        ImGui::PopID();
    }
    for (const auto& device : devices) {
        ImGui::PushID(device.c_str());
        if (ImGui::Selectable(device.c_str(), value == device)) value = device;
        ImGui::PopID();
    }
    if (looking) ImGui::TextColored(Dim, "%s", T("Looking..."));
    ImGui::EndCombo();
}

void LauncherApp::DrawPcSettings(float width) {
    WantGraphicsCards();
    if (!microphones_) microphones_ = Microphones();
    auto& pc = draft_.pc;
    const float field = std::min(ImGui::GetFontSize() * 19.0f, width * 0.45f);
    static const std::vector<std::string> none;
    SettingRow("card", T("Graphics card"), T("The card games run on. A game can use another one in its Game settings."), field, [&] {
        ImGui::SetNextItemWidth(field);
        DeviceCombo("##card", pc.graphicsCard, cards_ ? *cards_ : none, {{"", T("Automatic")}}, !cards_);
    });
    SettingRow("microphone", T("Microphone"), T("What games hear."), field, [&] {
        ImGui::SetNextItemWidth(field);
        DeviceCombo("##microphone", pc.microphone, *microphones_, {{"", T("The system's default")}}, false);
    });
    SettingRow("identify", T("Show which pad is which player"), T("A short vibration: one for player 1, two for player 2, up to four."), field, [&] {
        ImGui::SetNextItemWidth(field);
        ChoiceCombo("##identify", pc.padIdentify, {{"", T("Off")}, {"connect", T("When a pad connects")}, {"always", T("When it connects and every 30 seconds")}});
    });
    SettingRow("clock", T("Date and time"), T("How games write dates and the clock."), field, [&] {
        const float half = (field - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        ImGui::SetNextItemWidth(half);
        ChoiceCombo("##date", pc.dateFormat, {{"auto", T("Like the system")}, {"1", T("Day/month/year")}, {"2", T("Month/day/year")}, {"0", T("Year/month/day")}});
        ImGui::SameLine();
        ImGui::SetNextItemWidth(half);
        ChoiceCombo("##time", pc.timeFormat, {{"auto", T("Like the system")}, {"1", T("24-hour")}, {"0", T("12-hour")}});
    });
}

// The trophy card rows: on Settings > Playing and in the first-time setup.
void LauncherApp::DrawTrophyCardSettings() {
    const float s = scale_;
    ToggleRow("cards", T("Trophy cards"), T("A card over the game's window when a trophy is earned. It never takes the keyboard or the mouse from the game."), &draft_.trophyPopups);
    ImGui::BeginDisabled(!draft_.trophyPopups);
    ToggleRow("sound", T("Play a sound with it"), nullptr, &draft_.trophySound);
    {
        // What it looks and sounds like, where it shows, and how it comes and goes.
        static constexpr const char* styles[] = {"classic", "glint", "medal"};
        const char* styleNames[] = {T("Classic"), T("Glint"), T("Medal")};
        const bool medal = draft_.trophyStyle == "medal";
        const char* styleNote = medal                            ? T("A medal of the trophy's own metal drops in and opens the card. Each metal sounds different.")
                                : draft_.trophyStyle == "glint" ? T("The card lights up in the trophy's colour, with more bells the higher the trophy.")
                                                                : T("A plain card with a short chime, a different one for each grade, bronze to platinum.");
        static constexpr const char* positions[] = {"top-left", "top-center", "top-right", "bottom-left", "bottom-center", "bottom-right"};
        const char* positionNames[] = {T("Top left"), T("Top centre"), T("Top right"), T("Bottom left"), T("Bottom centre"), T("Bottom right")};
        static constexpr const char* animations[] = {"slide", "fade", "none"};
        const char* animationNames[] = {T("Slide in"), T("Fade in"), T("None")};
        const float width = 190.0f * s;
        const auto choose = [&](const char* id, const char* const* values, const char* const* names, int count, std::string& value) {
            int current = 0;
            for (int i = 0; i < count; ++i) {
                if (value == values[i]) current = i;
            }
            ImGui::SetNextItemWidth(width);
            if (ImGui::BeginCombo(id, names[current])) {
                for (int i = 0; i < count; ++i) {
                    if (ImGui::Selectable(names[i], i == current)) value = values[i];
                }
                ImGui::EndCombo();
            }
        };
        SettingRow("style", T("Style"), styleNote, width, [&] { choose("##style", styles, styleNames, 3, draft_.trophyStyle); });
        SettingRow("position", T("Where it shows"), T("In the game's window."), width,
                   [&] { choose("##position", positions, positionNames, 6, draft_.trophyPosition); });
        SettingRow("animation", T("How it comes and goes"), medal ? T("The medal always drops in; this is how the card leaves.") : nullptr, width,
                   [&] { choose("##animation", animations, animationNames, 3, draft_.trophyAnimation); });
        SettingRow("sample", T("Try it"), T("Shows a card on this screen as set above, before you save. Each press shows the next trophy, from bronze to platinum."), width, [&] {
            if (ImGui::Button(T("Show a sample card"), ImVec2(width, 0))) {
                ToastItem item;
                static constexpr TrophyGrade grades[] = {TrophyGrade::Bronze, TrophyGrade::Silver, TrophyGrade::Gold, TrophyGrade::Platinum};
                item.sample = true;
                item.grade = grades[sampleTrophy_];
                sampleTrophy_ = (sampleTrophy_ + 1) % 4;
                item.name = T("A sample trophy");
                item.detail = T("This is how a trophy card looks");
                item.icon.assign(LauncherIcon().begin(), LauncherIcon().end());
                toast_->Push(std::move(item), std::nullopt, draft_);
            }
        });
    }
    ImGui::EndDisabled();
}

}  // namespace app
