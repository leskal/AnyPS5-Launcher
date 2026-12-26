// The controls (input mapping) window, for a game or the profile.

#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

std::string LauncherApp::ProfileInputHeader() const {
    return "# AnyPS5 input mapping for the profile \"" + layout_.profile + "\", written by AnyPS5 Launcher.\n"
           "# Lists only what differs from AnyPS5's built-in keys; see docs/user/INPUT_MAPPING.md in AnyPS5.\n"
           "# Bindings for one game go into anyps5-input.<serial>.ini beside this file.\n";
}

std::string LauncherApp::GameInputHeader() const {
    return "# AnyPS5 input mapping for " + controlsName_ + " (" + controlsSerial_ + ") in the profile \"" + layout_.profile + "\", written by AnyPS5 Launcher.\n"
           "# AnyPS5 reads it after anyps5-input.ini; it lists only what differs for this game.\n";
}

void LauncherApp::OpenControls(const GameEntry& game) {
    controlsSerial_ = game.metadata.titleId;
    controlsName_ = game.metadata.name;
    controlsProfile_ = ReadInputFile(layout_.InputConfig());
    controlsGame_ = ReadInputFile(layout_.GameInputConfig(controlsSerial_));
    controlsScope_ = 0;
    capture_.clear();
    controlsError_.clear();
    openControls_ = true;
}

void LauncherApp::OpenProfileControls() {
    controlsSerial_.clear();
    controlsName_.clear();
    controlsProfile_ = ReadInputFile(layout_.InputConfig());
    controlsGame_ = {};
    controlsScope_ = 1;
    capture_.clear();
    controlsError_.clear();
    openControls_ = true;
}

InputFile& LauncherApp::ControlsTarget() { return controlsScope_ == 0 ? controlsGame_ : controlsProfile_; }

std::vector<std::string> LauncherApp::ControlsEffective(const InputActionInfo& action, const char** origin) {
    static const InputFile none;
    const auto& game = controlsScope_ == 0 ? controlsGame_ : none;
    if (origin != nullptr) {
        *origin = game.bindings.count(action.name) ? T("this game") : controlsProfile_.bindings.count(action.name) ? (controlsScope_ == 0 ? T("all games") : "changed") : "built-in";
    }
    return EffectiveBindings(action, controlsProfile_, game);
}

bool LauncherApp::CaptureEvent(const SDL_Event& event) {
    if (capture_.empty()) return false;
    std::string source;
    if (event.type == SDL_EVENT_KEY_DOWN) {
        if (event.key.repeat) return true;
        if (event.key.scancode == SDL_SCANCODE_ESCAPE) {
            capture_.clear();
            return true;
        }
        const char* name = SDL_GetScancodeName(event.key.scancode);
        if (name == nullptr || name[0] == 0) return true;
        source = std::string("KEY:") + name;
    } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        switch (event.button.button) {
        case SDL_BUTTON_LEFT: source = "MOUSE:Left"; break;
        case SDL_BUTTON_MIDDLE: source = "MOUSE:Middle"; break;
        case SDL_BUTTON_RIGHT: source = "MOUSE:Right"; break;
        case SDL_BUTTON_X1: source = "MOUSE:X1"; break;
        case SDL_BUTTON_X2: source = "MOUSE:X2"; break;
        default: return true;
        }
    } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
        if (event.wheel.y > 0) source = "WHEEL:Up";
        else if (event.wheel.y < 0) source = "WHEEL:Down";
        else if (event.wheel.x > 0) source = "WHEEL:Right";
        else if (event.wheel.x < 0) source = "WHEEL:Left";
        else return true;
    } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST) {
        capture_.clear();     // back on a pad: never mind
        padCaptured_ = true;  // even when the wait began in this frame: the press isn't also the dialog's
        return true;
    } else if (event.type == SDL_EVENT_KEY_UP) {
        return false;  // ImGui saw Enter go down on the row that started this: it must see it let go too
    } else if (event.type == SDL_EVENT_MOUSE_BUTTON_UP || event.type == SDL_EVENT_TEXT_INPUT) {
        return true;
    } else {
        return false;
    }
    const auto* action = FindInputAction(capture_);
    if (action == nullptr) {
        capture_.clear();
        return true;
    }
    if (action->keysOnly && source.rfind("KEY:", 0) != 0) {
        captureNote_ = std::string(T(action->label)) + T(" takes a keyboard key only.");
        return true;
    }
    if (source.rfind("WHEEL:", 0) == 0 && std::string(action->group) == "AnyPS5") {
        captureNote_ = T("The mouse wheel can only press pad buttons.");
        return true;
    }
    AssignSource(*action, source);
    capture_.clear();
    return true;
}

void LauncherApp::AssignSource(const InputActionInfo& action, const std::string& source) {
    auto& target = ControlsTarget();
    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    // The key leaves the actions that had it, unless that would leave one with nothing.
    for (const auto& other : InputActions()) {
        if (std::string(other.name) == action.name) continue;
        auto sources = ControlsEffective(other, nullptr);
        const auto before = sources.size();
        sources.erase(std::remove_if(sources.begin(), sources.end(), [&](const std::string& kept) { return lower(kept) == lower(source); }), sources.end());
        if (sources.size() != before && !sources.empty()) target.bindings[other.name] = sources;
    }
    std::vector<std::string> sources = captureReplace_ ? std::vector<std::string>() : ControlsEffective(action, nullptr);
    if (std::none_of(sources.begin(), sources.end(), [&](const std::string& kept) { return lower(kept) == lower(source); })) sources.push_back(source);
    target.bindings[action.name] = sources;
}

bool LauncherApp::PadGlyph(std::string_view name, float size) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 c(at.x + size * 0.5f, at.y + size * 0.5f);
    const float line = std::max(1.5f, size * 0.09f);
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    const ImU32 faint = ImGui::GetColorU32(Fade(ImGui::GetStyle().Colors[ImGuiCol_Text], 0.35f));
    const auto label = [&](const char* text, float scale) {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * scale);
        const ImVec2 size2 = ImGui::CalcTextSize(text);
        draw->AddText(ImVec2(c.x - size2.x * 0.5f, c.y - size2.y * 0.5f), ink, text);
        ImGui::PopFont();
    };
    // The direction arm of a d-pad or the arrow beside a stick: 0 up, 1 right, 2 down, 3 left.
    const auto direction = [](std::string_view text) {
        if (text.ends_with("Up")) return 0;
        if (text.ends_with("Right")) return 1;
        if (text.ends_with("Down")) return 2;
        return 3;
    };
    const float r = size * 0.36f;
    if (name == "Cross") {
        const ImU32 color = IM_COL32(124, 167, 230, 255);
        draw->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), color, line * 1.2f);
        draw->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x - r, c.y + r), color, line * 1.2f);
    } else if (name == "Circle") {
        draw->AddCircle(c, r, IM_COL32(232, 104, 104, 255), 0, line * 1.2f);
    } else if (name == "Square") {
        draw->AddRect(ImVec2(c.x - r * 0.9f, c.y - r * 0.9f), ImVec2(c.x + r * 0.9f, c.y + r * 0.9f), IM_COL32(214, 140, 210, 255), size * 0.04f, 0, line * 1.2f);
    } else if (name == "Triangle") {
        draw->AddTriangle(ImVec2(c.x, c.y - r), ImVec2(c.x + r * 1.05f, c.y + r * 0.8f), ImVec2(c.x - r * 1.05f, c.y + r * 0.8f), IM_COL32(73, 200, 165, 255), line * 1.2f);
    } else if (name == "L1" || name == "R1" || name == "L2" || name == "R2") {
        // A shoulder button: a rounded tab, taller for the triggers.
        const bool trigger = name[1] == '2';
        const float top = trigger ? c.y - size * 0.40f : c.y - size * 0.30f;
        draw->AddRect(ImVec2(at.x + size * 0.04f, top), ImVec2(at.x + size * 0.96f, c.y + size * 0.30f), ink, size * (trigger ? 0.28f : 0.16f), 0, line);
        label(std::string(name).c_str(), 0.82f);
    } else if (name == "L3" || name == "R3") {
        draw->AddCircle(c, r * 1.1f, ink, 0, line);
        draw->AddCircle(c, r * 0.65f, faint, 0, line);
        label(std::string(name).c_str(), 0.72f);
    } else if (name == "Options") {
        // Three short lines, as printed on the button.
        for (int i = -1; i <= 1; ++i) draw->AddLine(ImVec2(c.x - r * 0.75f, c.y + i * r * 0.55f), ImVec2(c.x + r * 0.75f, c.y + i * r * 0.55f), ink, line);
    } else if (name == "Up" || name == "Down" || name == "Left" || name == "Right") {
        // The d-pad cross with the pressed arm filled.
        const float arm = size * 0.15f;
        const float reach = size * 0.46f;
        const int pressed = direction(name);
        const ImVec2 arms[4][2] = {{ImVec2(c.x - arm, c.y - reach), ImVec2(c.x + arm, c.y - arm)},
                                   {ImVec2(c.x + arm, c.y - arm), ImVec2(c.x + reach, c.y + arm)},
                                   {ImVec2(c.x - arm, c.y + arm), ImVec2(c.x + arm, c.y + reach)},
                                   {ImVec2(c.x - reach, c.y - arm), ImVec2(c.x - arm, c.y + arm)}};
        draw->AddRectFilled(ImVec2(c.x - arm, c.y - arm), ImVec2(c.x + arm, c.y + arm), faint);
        for (int i = 0; i < 4; ++i) draw->AddRectFilled(arms[i][0], arms[i][1], i == pressed ? ImGui::GetColorU32(Accent) : faint, size * 0.03f);
    } else if (name.starts_with("LeftStick") || name.starts_with("RightStick")) {
        // A stick seen from above, pushed toward the direction.
        const int pushed = direction(name);
        const float dx = pushed == 1 ? 1.0f : pushed == 3 ? -1.0f : 0.0f;
        const float dy = pushed == 0 ? -1.0f : pushed == 2 ? 1.0f : 0.0f;
        draw->AddCircle(c, r * 1.15f, faint, 0, line);
        const ImVec2 cap(c.x + dx * r * 0.42f, c.y + dy * r * 0.42f);
        draw->AddCircleFilled(cap, r * 0.78f, ImGui::GetColorU32(Accent));
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.75f);
        const char* letter = name.starts_with("Left") ? "L" : "R";
        const ImVec2 size2 = ImGui::CalcTextSize(letter);
        draw->AddText(ImVec2(cap.x - size2.x * 0.5f, cap.y - size2.y * 0.5f), IM_COL32_WHITE, letter);
        ImGui::PopFont();
    } else if (name == "TouchLeft" || name == "TouchRight") {
        const ImVec2 min(at.x + size * 0.04f, c.y - size * 0.28f);
        const ImVec2 max(at.x + size * 0.96f, c.y + size * 0.28f);
        const bool left = name == "TouchLeft";
        draw->AddRectFilled(left ? min : ImVec2(c.x, min.y), left ? ImVec2(c.x, max.y) : max, ImGui::GetColorU32(Fade(Accent, 0.55f)), size * 0.08f,
                            left ? ImDrawFlags_RoundCornersLeft : ImDrawFlags_RoundCornersRight);
        draw->AddRect(min, max, ink, size * 0.08f, 0, line);
    } else {
        return false;
    }
    ImGui::Dummy(ImVec2(size, size));
    return true;
}

bool LauncherApp::Keycap(const char* id, const std::string& text, bool clash, bool removable) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const ImVec2 pad(9.0f * scale, 4.0f * scale);
    const std::string shown = text;
    const ImVec2 textSize = ImGui::CalcTextSize(shown.c_str());
    const float cross = removable ? ImGui::GetFontSize() * 0.9f : 0.0f;
    const ImVec2 size(textSize.x + pad.x * 2 + cross, textSize.y + pad.y * 2);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
    const bool hovered = ImGui::IsItemHovered();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end(at.x + size.x, at.y + size.y);
    const ImVec4 text4 = clash ? Amber : ImGui::GetStyle().Colors[ImGuiCol_Text];
    draw->AddRectFilled(at, end, ImGui::GetColorU32(hovered ? CardHover : WindowColor), 6.0f * scale);
    draw->AddRect(at, end, ImGui::GetColorU32(clash ? Amber : ImGui::GetStyle().Colors[ImGuiCol_Border]), 6.0f * scale, 0, 1.0f);
    // A darker bottom edge, like a key.
    draw->AddLine(ImVec2(at.x + 4.0f * scale, end.y - 1.0f), ImVec2(end.x - 4.0f * scale, end.y - 1.0f), ImGui::GetColorU32(Fade(ImGui::GetStyle().Colors[ImGuiCol_Border], 1.0f)), 2.0f * scale);
    draw->AddText(ImVec2(at.x + pad.x, at.y + pad.y), ImGui::GetColorU32(text4), shown.c_str());
    if (removable && hovered) {
        const ImVec2 mid(end.x - pad.x - cross * 0.35f, at.y + size.y * 0.5f);
        const float arm = cross * 0.22f;
        const ImU32 color = ImGui::GetColorU32(Dim);
        draw->AddLine(ImVec2(mid.x - arm, mid.y - arm), ImVec2(mid.x + arm, mid.y + arm), color, 1.4f * scale);
        draw->AddLine(ImVec2(mid.x + arm, mid.y - arm), ImVec2(mid.x - arm, mid.y + arm), color, 1.4f * scale);
    }
    return pressed;
}

std::string LauncherApp::LowerText(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

void LauncherApp::DrawControlRow(const InputActionInfo& action, const std::map<std::string, std::vector<std::string>>& conflicts, InputFile& target) {
    const auto& style = ImGui::GetStyle();
    const float scale = style.FontScaleDpi;
    ImGui::PushID(action.name);
    const char* origin = "";
    const auto sources = ControlsEffective(action, &origin);
    const float height = ImGui::GetFontSize() * 2.3f;
    const float width = ImGui::GetContentRegionAvail().x;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 end(at.x + width, at.y + height);
    auto* draw = ImGui::GetWindowDrawList();
    const bool waiting = capture_ == action.name;

    // Keycaps are laid out right to left first, so the card's own button stops where they start.
    float keys = 0;
    const float gap = 6.0f * scale;
    const auto keycapWidth = [&](const std::string& text, bool removable) {
        return ImGui::CalcTextSize(text.c_str()).x + 18.0f * scale + (removable ? ImGui::GetFontSize() * 0.9f : 0.0f);
    };
    const bool removable = sources.size() > 1;
    for (const auto& source : sources) keys += keycapWidth(DescribeInputSource(source), removable) + gap;
    keys += keycapWidth("+", false) + gap;
    const bool changed = target.bindings.count(action.name) != 0;
    const float reset = changed ? ImGui::CalcTextSize(T("Reset")).x + style.FramePadding.x * 2 : 0.0f;
    const float right = keys + reset + 12.0f * scale;

    const bool hoveredRow = ImGui::IsMouseHoveringRect(at, end) && ImGui::IsWindowHovered();
    const ImVec4 text = style.Colors[ImGuiCol_Text];
    draw->AddRectFilled(at, end, ImGui::GetColorU32(waiting ? Fade(Accent, 0.22f) : Fade(text, hoveredRow ? 0.10f : 0.05f)), 10.0f * scale);
    if (waiting) draw->AddRect(at, end, ImGui::GetColorU32(Accent), 10.0f * scale, 0, 1.5f * scale);

    ImGui::SetCursorScreenPos(at);
    if (ImGui::InvisibleButton("row", ImVec2(std::max(1.0f, width - right), height), ImGuiButtonFlags_EnableNav)) {
        capture_ = action.name;
        captureReplace_ = true;
        captureNote_.clear();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(T("%s: click, then press the key you want"), T(action.label));

    // Symbol, then the name for actions without one.
    const float glyph = ImGui::GetFontSize() * 1.9f;
    ImGui::SetCursorScreenPos(ImVec2(at.x + 14.0f * scale, at.y + (height - glyph) * 0.5f));
    const bool symbol = PadGlyph(action.name, glyph);
    const float textY = at.y + (height - ImGui::GetFontSize()) * 0.5f;
    if (!symbol) {
        draw->AddText(ImVec2(at.x + 14.0f * scale, textY), ImGui::GetColorU32(ImGuiCol_Text), T(action.label));
    } else if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", T(action.label));
    }
    if (std::string_view(origin) != "built-in") {
        const float originX = at.x + 14.0f * scale + (symbol ? glyph + 12.0f * scale : ImGui::CalcTextSize(T(action.label)).x + 12.0f * scale);
        draw->AddText(ImVec2(originX, textY), ImGui::GetColorU32(Accent), origin);
    }
    if (waiting) {
        const char* prompt = action.keysOnly ? T("Press a key...  Esc cancels") : T("Press a key, click or turn the wheel...  Esc cancels");
        const float x = at.x + width * 0.30f;
        draw->AddText(ImVec2(x, textY), ImGui::GetColorU32(Accent), prompt);
        if (!captureNote_.empty()) draw->AddText(ImVec2(x, textY + ImGui::GetFontSize() * 0.95f), ImGui::GetColorU32(Amber), captureNote_.c_str());
    }

    // Keycaps.
    const float capHeight = ImGui::GetFontSize() + 8.0f * scale;
    float x = end.x - right + 4.0f * scale;
    for (std::size_t index = 0; index < sources.size(); ++index) {
        const auto text = DescribeInputSource(sources[index]);
        const auto conflict = conflicts.find(LowerText(sources[index]));
        const bool clash = conflict != conflicts.end();
        ImGui::SetCursorScreenPos(ImVec2(x, at.y + (height - capHeight) * 0.5f));
        if (Keycap(("key" + std::to_string(index)).c_str(), text, clash, removable) && removable) {
            auto kept = sources;
            kept.erase(kept.begin() + static_cast<std::ptrdiff_t>(index));
            target.bindings[action.name] = kept;
        }
        if (ImGui::IsItemHovered()) {
            std::string tip = removable ? T("Click to remove") : T("An action keeps at least one key; click the row to change it");
            if (clash) {
                tip += T("\nAlso used by:");
                for (const auto& user : conflict->second) {
                    if (user != action.name) tip += " " + std::string(T(FindInputAction(user)->label)) + " (" + T(FindInputAction(user)->group) + ")";
                }
            }
            ImGui::SetTooltip("%s", tip.c_str());
        }
        x += keycapWidth(text, removable) + gap;
    }
    ImGui::SetCursorScreenPos(ImVec2(x, at.y + (height - capHeight) * 0.5f));
    if (Keycap("add", "+", false, false)) {
        capture_ = action.name;
        captureReplace_ = false;
        captureNote_.clear();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Add another key or mouse button"));
    x += keycapWidth("+", false) + gap;
    if (changed) {
        ImGui::SetCursorScreenPos(ImVec2(x, at.y + (height - ImGui::GetFontSize()) * 0.5f));
        if (ImGui::SmallButton(T("Reset"))) target.bindings.erase(action.name);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", controlsScope_ == 0 ? T("Back to the keys of all games") : T("Back to AnyPS5's built-in keys"));
    }
    ImGui::SetCursorScreenPos(ImVec2(at.x, end.y + 6.0f * scale));
    ImGui::Dummy(ImVec2(width, 0));
    ImGui::PopID();
}

void LauncherApp::DrawControls() {
    if (openControls_) {
        ImGui::OpenPopup("Controls");
        openControls_ = false;
    }
    FollowWindow(0.80f, 0.90f);
    if (!BeginDialog("Controls")) return;
    const auto& style = ImGui::GetStyle();
    const bool forGame = controlsScope_ == 0;
    const std::string title = forGame ? T("Controls: ") + controlsName_ : T("Controls for all games");
    const std::string note = forGame ? T("Click a row, then press the key you want for it; Esc cancels. Changes here are for ") + controlsSerial_ +
                                           T(" only; the keys of every game are in Settings. A connected controller keeps its own buttons. AnyPS5 reads these at the game's next start, or at once with F1.")
                                     : T("Click a row, then press the key you want for it; Esc cancels. These keys are for every game of profile ") + layout_.profile +
                                           T("; a game can still change some in its own Controls. A connected controller keeps its own buttons.");
    bool close = DialogHeader(title.c_str(), note.c_str());

    const float footer = ImGui::GetFrameHeight() * 1.3f + style.ItemSpacing.y * 3 + ImGui::GetTextLineHeightWithSpacing();
    BeginPadBody("controls-body", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_None, true);
    const InputFile none;
    const auto conflicts = InputConflicts(controlsProfile_, controlsScope_ == 0 ? controlsGame_ : none);
    auto& target = ControlsTarget();
    std::string group;
    for (const auto& action : InputActions()) {
        if (group != action.group) {
            group = action.group;
            ImGui::Spacing();
            ImGui::TextColored(Dim, "%s", T(action.group));
        }
        DrawControlRow(action, conflicts, target);
    }
    ImGui::Spacing();

    ImGui::SeparatorText(T("Sticks and mouse"));
    if (ImGui::BeginTable("input-settings", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("setting", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 13.0f);
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("edit", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5.0f);
        for (const auto& setting : InputSettings()) {
            ImGui::PushID(setting.name);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(T(setting.label));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T(setting.note));
            ImGui::TableNextColumn();
            const auto own = target.settings.find(setting.name);
            std::string inherited = setting.choices.empty() ? FormatSettingValue(setting, setting.fallback) : setting.choices.front();
            const char* from = "built-in";
            if (controlsScope_ == 0) {
                if (const auto profile = controlsProfile_.settings.find(setting.name); profile != controlsProfile_.settings.end()) {
                    inherited = profile->second;
                    from = T("all games");
                }
            }
            if (own == target.settings.end()) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(Dim, "%s (%s)", inherited.c_str(), from);
                ImGui::TableNextColumn();
                if (ImGui::Button(T("Change"))) target.settings[setting.name] = inherited;
            } else {
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (!setting.choices.empty()) {
                    int current = 0;
                    for (std::size_t i = 0; i < setting.choices.size(); ++i) {
                        if (setting.choices[i] == own->second) current = static_cast<int>(i);
                    }
                    std::vector<const char*> items;
                    for (const auto& choice : setting.choices) items.push_back(choice.c_str());
                    if (ImGui::Combo("##value", &current, items.data(), static_cast<int>(items.size()))) own->second = setting.choices[static_cast<std::size_t>(current)];
                } else {
                    float value = static_cast<float>(std::atof(own->second.c_str()));
                    const bool changed = setting.integer ? ImGui::SliderFloat("##value", &value, static_cast<float>(setting.minimum), static_cast<float>(setting.maximum), "%.0f")
                                                         : ImGui::SliderFloat("##value", &value, static_cast<float>(setting.minimum), static_cast<float>(setting.maximum), "%.2f");
                    if (changed) own->second = FormatSettingValue(setting, value);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T(setting.note));
                ImGui::TableNextColumn();
                if (ImGui::Button(T("Reset"))) target.settings.erase(setting.name);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!target.other.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(Dim, T("Other lines in the file are kept as they are (%d), such as controller button swaps."), static_cast<int>(target.other.size()));
    }
    EndPadBody();

    // Footer.
    if (!conflicts.empty()) {
        ImGui::TextColored(Amber, T("%d key(s) do two things at once (shown in amber); hover one to see which."), static_cast<int>(conflicts.size()));
    } else if (!controlsError_.empty()) {
        ImGui::TextColored(Red, "%s", controlsError_.c_str());
    } else {
        ImGui::TextColored(Dim, "%s", ToUtf8(controlsScope_ == 0 ? layout_.GameInputConfig(controlsSerial_) : layout_.InputConfig()).c_str());
    }
    ImGui::Spacing();
    if (ImGui::Button(T("Reset all"))) {
        target.bindings.clear();
        target.settings.clear();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", controlsScope_ == 0 ? T("This game uses the keys of all games again") : T("Every game uses AnyPS5's built-in keys again (games with their own controls keep them)"));
    const float buttons = ImGui::CalcTextSize(T("Cancel")).x + ImGui::CalcTextSize(T("Save")).x + style.FramePadding.x * 8 + style.ItemSpacing.x + ImGui::GetFontSize() * 2;
    ImGui::SameLine(ImGui::GetContentRegionMax().x - buttons);
    if (ImGui::Button(T("Cancel"), FitLabel(T("Cancel"), ImVec2(0, ImGui::GetFrameHeight() * 1.3f)))) close = true;
    ImGui::SameLine();
    if (PrimaryButton(T("Save"), ImVec2(ImGui::GetFontSize() * 5, ImGui::GetFrameHeight() * 1.3f))) {
        try {
            if (forGame) {
                const auto gameFile = layout_.GameInputConfig(controlsSerial_);
                std::error_code error;
                if (controlsGame_.Empty()) std::filesystem::remove(gameFile, error);
                else WriteInputFile(gameFile, controlsGame_, GameInputHeader());
                message_ = Message{Green, T("Controls saved"), controlsName_ + T(" uses them from its next start (or press F1 in the game).")};
            } else {
                WriteInputFile(layout_.InputConfig(), controlsProfile_, ProfileInputHeader());
                message_ = Message{Green, T("Controls saved"), T("Every game of profile ") + layout_.profile + T(" uses them from its next start.")};
            }
            close = true;
        } catch (const std::exception& failure) {
            controlsError_ = failure.what();
        }
    }

    if (close) {
        capture_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace app
