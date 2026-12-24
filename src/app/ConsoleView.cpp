// The console: the running game's log as it is written, in a panel under the games or in
// a window of its own, which stays when the launcher is minimized for the game.

#include <algorithm>

#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

namespace {

constexpr std::uint64_t ReadEvery = 250;           // milliseconds between looks at the log
constexpr std::uint64_t ReadAfterEnd = 3000;       // and how long they go on once the game ended
constexpr std::uint64_t ConsoleBytes = 2u << 20;  // the console keeps this much of the log's end

// A rounded button with only text; on: filled with the accent colour.
float PillWidth(const char* label) { return ImGui::CalcTextSize(label).x + ImGui::GetFontSize() * 1.5f; }

bool PillButton(const char* label, const char* tooltip, bool on = false) {
    const ImVec2 size(PillWidth(label), ImGui::GetFrameHeight());
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, size);
    const bool hovered = ImGui::IsItemHovered();
    const auto& style = ImGui::GetStyle();
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y),
                        ImGui::GetColorU32(on ? (hovered ? AccentHover : Accent) : style.Colors[hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button]), size.y * 0.5f);
    if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
        draw->AddRect(ImVec2(at.x - 2, at.y - 2), ImVec2(at.x + size.x + 2, at.y + size.y + 2), ImGui::GetColorU32(ImGuiCol_NavCursor), size.y * 0.5f + 2, 0, 2.0f);
    }
    const ImVec2 text = ImGui::CalcTextSize(label);
    draw->AddText(ImVec2(at.x + (size.x - text.x) * 0.5f, at.y + (size.y - text.y) * 0.5f), on ? IM_COL32_WHITE : ImGui::GetColorU32(ImGuiCol_Text), label);
    if (hovered && tooltip != nullptr) ImGui::SetTooltip("%s", tooltip);
    return pressed;
}

// A round x, as wide as it is tall.
bool CloseButton(const char* tooltip) {
    const float size = ImGui::GetFrameHeight();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton("##close-console", ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 c(at.x + size * 0.5f, at.y + size * 0.5f);
    draw->AddCircleFilled(c, size * 0.5f, ImGui::GetColorU32(hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button));
    const float k = size * 0.16f;
    const float line = 1.6f * ImGui::GetStyle().FontScaleDpi;
    draw->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), ImGui::GetColorU32(ImGuiCol_Text), line);
    draw->AddLine(ImVec2(c.x + k, c.y - k), ImVec2(c.x - k, c.y + k), ImGui::GetColorU32(ImGuiCol_Text), line);
    if (hovered) ImGui::SetTooltip("%s", tooltip);
    return pressed;
}

}

void LauncherApp::SaveConsoleSettings() {
    if (!PathExists(settingsFile_)) return;  // a first start closed before setting up stays a first start
    try {
        SaveSettings(settingsFile_, settings_);
    } catch (const std::exception&) {
    }
}

void LauncherApp::KeepConsoleWindowPlace() {
    if (consoleWindow_) settings_.consoleWindow = consoleWindow_->Placement();
}

void LauncherApp::SetConsole(const std::string& place) {
    if (settings_.console == place) return;
    KeepConsoleWindowPlace();
    settings_.console = place;
    consoleAsked_ = true;
    consolePane_.ToEnd();
    // It isn't read while closed: catch up at once.
    consoleCheckedAt_ = 0;
    consoleReadUntil_ = SDL_GetTicks() + ReadAfterEnd;
    SaveConsoleSettings();
}

void LauncherApp::ConsoleTick() {
    const auto now = SDL_GetTicks();
    if (consoleWindow_ && consoleWindow_->CloseAsked()) SetConsole("panel");  // back under the games

    // Ctrl + mouse wheel changed the lines' size, here or in the log viewer.
    if (settings_.logTextSize != logTextSeen_) {
        if (logTextSeen_ != 0) logTextSaveAt_ = now + 800;
        logTextSeen_ = settings_.logTextSize;
        consoleFrames_ = 3;
    }
    if (logTextSaveAt_ != 0 && now >= logTextSaveAt_) {
        logTextSaveAt_ = 0;
        SaveConsoleSettings();
    }

    // A game that starts takes the console over.
    const bool live = session_ && session_->Started() && !finishing_;
    if (live && !session_->Plan().logFile.empty() && session_->Plan().logFile != consoleFile_) {
        consoleFile_ = session_->Plan().logFile;
        consoleName_ = session_->Name();
        LogText text;
        text.file = consoleFile_;
        consolePane_.Show(std::move(text));
        consolePane_.follow = true;
        consoleCheckedAt_ = 0;
        consoleFrames_ = 3;
    }
    if (live != consoleLive_) {
        consoleLive_ = live;
        consoleFrames_ = 3;
    }
    if (live) consoleReadUntil_ = now + ReadAfterEnd;
    const bool open = settings_.console == "window" || ConsolePanelShown();
    if (open && !consoleFile_.empty() && now < consoleReadUntil_ && now - consoleCheckedAt_ >= ReadEvery) {
        consoleCheckedAt_ = now;
        if (consolePane_.Refresh(ConsoleBytes)) consoleFrames_ = 3;
    }

    if (settings_.console != "window") {
        consoleWindow_.reset();
        consoleFrames_ = 0;
        return;
    }
    if (!consoleWindow_) {
        consoleWindow_ = std::make_unique<ConsoleWindow>();
        if (!consoleWindow_->Open(T("AnyPS5 Launcher: console"), settings_.consoleWindow, baseScale_, WantDark(settings_.theme), std::exchange(consoleAsked_, false))) {
            consoleWindow_.reset();
            message_ = Message{Red, T("Can't open the console's window"), SDL_GetError()};
            SetConsole("panel");
            return;
        }
        consoleFrames_ = 3;
    }
    if (consoleWindow_->Minimized()) {
        consoleFrames_ = 0;
        return;
    }
    if (consoleWindow_->Held()) consoleFrames_ = std::max(consoleFrames_, 2);
    if (consoleFrames_ <= 0 && now >= consoleBusyUntil_) return;
    if (consoleFrames_ > 0) --consoleFrames_;
    consoleWindow_->Begin();
    // TV mode's zoom is the launcher's own window's.
    const float zoomed = std::exchange(scale_, baseScale_);
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("console", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    DrawConsole(true);
    ImGui::End();
    scale_ = zoomed;
    consoleWindow_->End();
}

bool LauncherApp::ConsolePanelShown() const { return settings_.console == "panel" && !tvOn_; }

float LauncherApp::ConsoleMostHeight() const {
    // The games keep two fifths of the window, and the Home view its Play button.
    const float height = ImGui::GetMainViewport()->WorkSize.y;
    const float most = settings_.view == "home" ? std::min(height * 0.6f, height - 510.0f * scale_) : height * 0.6f;
    return std::max(static_cast<float>(MinConsoleHeight) * scale_, most);
}

float LauncherApp::ConsolePanelHeight() const {
    if (!ConsolePanelShown()) return 0.0f;
    return std::min(static_cast<float>(settings_.consoleHeight) * scale_, ConsoleMostHeight()) + ImGui::GetStyle().ItemSpacing.y;
}

void LauncherApp::DrawConsolePanel() {
    if (!ConsolePanelShown()) return;
    const float s = scale_;
    const float height = ConsolePanelHeight() - ImGui::GetStyle().ItemSpacing.y;
    const float width = ImGui::GetContentRegionAvail().x;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Card);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * s, 10.0f * s));
    ImGui::BeginChild("console", ImVec2(0, height), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    {
        // Its top edge is dragged to make it taller or shorter.
        const ImVec2 back = ImGui::GetCursorPos();
        const float grip = 8.0f * s;
        ImGui::SetCursorScreenPos(at);
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        ImGui::InvisibleButton("##console-height", ImVec2(width, grip));
        ImGui::PopItemFlag();
        const bool held = ImGui::IsItemActive();
        const bool hovered = ImGui::IsItemHovered();
        if (hovered || held) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (ImGui::IsItemActivated()) consoleGrab_ = ImGui::GetIO().MousePos.y - at.y;
        if (held) {
            const float wanted = at.y + height + consoleGrab_ - ImGui::GetIO().MousePos.y;
            settings_.consoleHeight = std::clamp(static_cast<int>(std::min(wanted, ConsoleMostHeight()) / s), MinConsoleHeight, MaxConsoleHeight);
        }
        if (ImGui::IsItemDeactivated()) SaveConsoleSettings();
        const float mark = 44.0f * s;
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x + (width - mark) * 0.5f, at.y + 3.0f * s), ImVec2(at.x + (width + mark) * 0.5f, at.y + 6.0f * s),
                                                  ImGui::GetColorU32(hovered || held ? Accent : Fade(Dim, 0.5f)), 1.5f * s);
        ImGui::SetCursorPos(back);
    }
    DrawConsole(false);
    ImGui::EndChild();
}

void LauncherApp::DrawConsole(bool ownWindow) {
    const float s = scale_;
    const float gap = 8.0f * s;
    const float frame = ImGui::GetFrameHeight();
    auto& pane = consolePane_;
    pane.Filter();

    // The title: what it shows, and whether that is still being written.
    const float left = ImGui::GetCursorPosX();
    const float right = ImGui::GetContentRegionMax().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(T("Console"));
    if (!consoleFile_.empty()) {
        ImGui::SameLine(0, gap * 1.5f);
        const char* state = consoleLive_ ? T("Live") : T("Ended");
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float dot = ImGui::GetFontSize() * 0.26f;
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(at.x + dot, at.y + frame * 0.5f), dot, ImGui::GetColorU32(consoleLive_ ? Green : Dim));
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + dot * 2.0f + gap * 0.6f);
        ImGui::TextColored(consoleLive_ ? Green : Dim, "%s", state);
        ImGui::SameLine(0, gap * 1.5f);
        ImGui::TextColored(Dim, "%s", Elide(consoleName_, ImGui::GetFontSize() * 14.0f).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ToUtf8(consoleFile_).c_str());
    }
    ImGui::SameLine(0, gap * 2.0f);
    const float titleEnd = ImGui::GetCursorPosX();

    // The tools: at the right of the title when they fit there, else on lines of their own.
    const char* copy = pane.HasSelection() ? T("Copy selected") : T("Copy");
    const float search = ImGui::GetFontSize() * 9.0f;
    float tools = search + gap + LogPane::LevelsWidth(pane) + gap + PillWidth(T("Follow")) + gap + PillWidth(copy) + gap + PillWidth(T("Clear"));
    if (!ownWindow) tools += gap + PillWidth(T("Own window")) + gap + frame;
    const bool beside = titleEnd + tools <= right;
    float searchWidth = search;
    if (beside) {
        const float extra = std::min(right - titleEnd - tools, ImGui::GetFontSize() * 5.0f);
        searchWidth += extra;
        ImGui::SetCursorPosX(right - tools - extra);
    } else {
        ImGui::NewLine();
        ImGui::SetCursorPosX(left);
    }
    const auto next = [&](float width) {
        ImGui::SameLine(0, gap);
        if (!beside && ImGui::GetCursorPosX() + width > right) {
            ImGui::NewLine();
            ImGui::SetCursorPosX(left);
        }
    };
    SearchField("##console-search", pane.search, T("Search the log"), searchWidth, frame);
    next(LogPane::LevelsWidth(pane));
    pane.DrawLevels(s);
    next(PillWidth(T("Follow")));
    if (PillButton(T("Follow"), T("Stay at the end as the game writes; scrolling up stops it"), pane.follow)) {
        pane.follow = !pane.follow;
        if (pane.follow) pane.ToEnd();
    }
    next(PillWidth(copy));
    if (PillButton(copy, T("Click a line to select it, Shift+click to select up to it; without a selection, every line shown"))) ImGui::SetClipboardText(pane.CopyText().c_str());
    next(PillWidth(T("Clear")));
    if (PillButton(T("Clear"), T("Empty the console; the log file keeps every line"))) pane.Clear();
    if (!ownWindow) {
        next(PillWidth(T("Own window")));
        if (PillButton(T("Own window"), T("Move the console to its own window, to keep beside the game or on another screen. Closing that window brings it back here."))) SetConsole("window");
        next(frame);
        if (CloseButton(T("Close"))) SetConsole("");
    }
    pane.Filter();  // a button or the search may have just changed what is shown

    const char* nothing = consoleFile_.empty() ? T("Start a game to see its log here as it runs.") : T("Nothing written yet.");
    pane.DrawLines(ownWindow ? consoleWindow_->Mono() : MonoFont, s, settings_.logTextSize, nothing, ownWindow);
}

float LauncherApp::ConsoleChipWidth() const {
    if (tvOn_) return 0.0f;
    return ImGui::GetFontSize() * 2.85f + ImGui::CalcTextSize(T("Console")).x + ImGui::GetStyle().ItemSpacing.x;  // as ChipButton measures it
}

void LauncherApp::DrawConsoleChip() {
    const ImVec2 at = ImGui::GetCursorPos();
    ImGui::SetCursorPos(ImVec2(ImGui::GetContentRegionMax().x - ConsoleChipWidth() + ImGui::GetStyle().ItemSpacing.x, at.y + (JobRowHeight() - ImGui::GetFrameHeight()) * 0.5f));
    const bool on = !settings_.console.empty();
    if (ChipButton(T("Console"), ChipIcon::Console, on ? Accent : ImGui::GetStyle().Colors[ImGuiCol_Text])) SetConsole(on ? "" : "panel");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", on ? T("Close the console") : T("Show the running game's log, live"));
    ImGui::SetCursorPos(at);
}

}  // namespace app
