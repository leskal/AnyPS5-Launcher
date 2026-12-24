// The built-in log viewer: a game's logs, colored by level, with a search, and
// following the newest one while the game writes it.

#include <algorithm>

#include "app/Fonts.hpp"
#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

namespace {

constexpr std::uint64_t RefreshMs = 500;  // how often a followed log is read again

// "2026-12-11_09-30-00.log" as "2026-12-11 09:30:00"; install.log as "Install".
std::string LogLabel(const std::filesystem::path& file) {
    const auto name = ToUtf8(file.filename());
    if (name == "install.log") return T("Install");
    if (name.size() >= 23 && name[10] == '_') {
        auto time = name.substr(11, 8);
        std::replace(time.begin(), time.end(), '-', ':');
        return name.substr(0, 10) + " " + time;
    }
    return name;
}

}

void LauncherApp::OpenLogViewer(const std::string& serial) {
    logSerial_ = serial;
    logName_ = serial;
    for (const auto& game : result_.games) {
        if (game.metadata.titleId == serial) logName_ = game.metadata.name;
    }
    logFiles_ = ListGameLogs(layout_, serial);
    logPane_ = {};
    LoadLog(0);
    openLog_ = true;
}

void LauncherApp::LoadLog(std::size_t pick) {
    logPick_ = pick;
    logPane_.Show(pick < logFiles_.size() ? ReadLog(logFiles_[pick]) : LogText{});
    logCheckedAt_ = SDL_GetTicks();
}

void LauncherApp::DrawLogViewer() {
    if (openLog_) {
        ImGui::OpenPopup("Log");
        openLog_ = false;
    }
    FollowWindow(0.90f, 0.90f);
    if (!BeginDialog("Log")) return;
    const float s = scale_;

    // A followed log is read again now and then; new lines keep the view at the end.
    if (logPane_.follow && !logPane_.log.file.empty() && SDL_GetTicks() - logCheckedAt_ >= RefreshMs) {
        logCheckedAt_ = SDL_GetTicks();
        if (logPick_ == 0) {
            // A newer run may have started since: follow that one.
            const auto files = ListGameLogs(layout_, logSerial_);
            if (!files.empty() && !logFiles_.empty() && files.front() != logFiles_.front()) {
                logFiles_ = files;
                LoadLog(0);
            }
        }
        logPane_.Refresh();
    }
    logPane_.Filter();

    std::string note;
    if (logPane_.log.file.empty()) {
        note = T("No logs yet: one is written each time the game runs.");
    } else {
        note = ToUtf8(logPane_.log.file.filename()) + "  \xC2\xB7  " + Fmt(T("{0} lines"), {std::to_string(logPane_.log.Lines())}) + "  \xC2\xB7  " + FormatBytes(logPane_.log.fileSize);
        if (logPane_.log.skipped > 0) note += "  \xC2\xB7  " + Fmt(T("the first {0} are left out"), {FormatBytes(logPane_.log.skipped)});
        if (!logPane_.log.error.empty()) note = logPane_.log.error;
    }
    const std::string title = T("Log: ") + logName_;
    const bool close = DialogHeader(title.c_str(), note.c_str());

    // Toolbar: which log, the search, the levels, follow, and the actions.
    const float height = ImGui::GetFrameHeight();
    const float gap = 8.0f * s;
    {
        ImGui::SetNextItemWidth(std::min(ImGui::GetFontSize() * 11.0f, ImGui::GetContentRegionAvail().x * 0.3f));
        const std::string current = logPick_ < logFiles_.size() ? LogLabel(logFiles_[logPick_]) : std::string(T("None"));
        if (ImGui::BeginCombo("##which", current.c_str())) {
            for (std::size_t i = 0; i < logFiles_.size(); ++i) {
                std::string label = LogLabel(logFiles_[i]);
                if (i == 0 && label != T("Install")) label += T("  (newest)");
                if (ImGui::Selectable((label + "##" + std::to_string(i)).c_str(), i == logPick_)) LoadLog(i);
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine(0, gap);
        SearchField("##log-search", logPane_.search, T("Search the log"), std::min(ImGui::GetFontSize() * 16.0f, ImGui::GetContentRegionAvail().x * 0.35f), height);
        ImGui::SameLine(0, gap);
        logPane_.DrawLevels(s);
        logPane_.Filter();  // another log, search or level may have been picked above
        const float right = ImGui::GetWindowContentRegionMax().x + ImGui::GetWindowPos().x;
        const auto next = [&](float width, float space) {
            ImGui::SameLine(0, space);
            if (ImGui::GetCursorScreenPos().x + width > right) ImGui::NewLine();
        };
        const auto chipWidth = [&](const char* label) { return ImGui::GetFontSize() * 2.85f + ImGui::CalcTextSize(label).x; };  // as ChipButton measures it
        next(40.0f * s + gap * 0.75f + ImGui::CalcTextSize(T("Follow")).x, gap * 2);
        ImGui::AlignTextToFramePadding();
        if (Toggle("##follow", &logPane_.follow) && logPane_.follow) logPane_.ToEnd();
        ImGui::SameLine(0, gap * 0.75f);
        ImGui::TextUnformatted(T("Follow"));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Read what the game writes as it runs, and stay at the end"));
        const bool some = logPane_.HasSelection();
        next(chipWidth(some ? T("Copy selected") : T("Copy")), gap * 2);
        if (ChipButton(some ? T("Copy selected") : T("Copy"), ChipIcon::Report, ImGui::GetStyle().Colors[ImGuiCol_Text])) {
            ImGui::SetClipboardText(logPane_.CopyText().c_str());
            message_ = Message{Green, T("Copied"), some ? T("the selected lines") : T("the lines shown")};
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Click a line to select it, Shift+click to select up to it; without a selection, every line shown"));
        next(chipWidth(T("Open in app")), gap);
        if (ChipButton(T("Open in app"), ChipIcon::Log, ImGui::GetStyle().Colors[ImGuiCol_Text]) && !logPane_.log.file.empty()) OpenPath(logPane_.log.file);
        next(chipWidth(T("Folder")), gap);
        if (ChipButton(T("Folder"), ChipIcon::Folder, ImGui::GetStyle().Colors[ImGuiCol_Text])) OpenFolder(layout_.Logs(logSerial_));
    }
    ImGui::Spacing();

    logPane_.DrawLines(MonoFont, s, settings_.logTextSize, T("Nothing written yet."));
    if (close || (!ImGui::GetIO().WantTextInput && (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)))) {
        logPane_ = {};
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace app
