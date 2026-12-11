// The built-in log viewer: a game's logs, colored by level, with a search, and
// following the newest one while the game writes it.

#include <algorithm>
#include <cctype>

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

bool ContainsCaseless(std::string_view line, std::string_view needle) {
    if (needle.empty()) return true;
    return std::search(line.begin(), line.end(), needle.begin(), needle.end(),
                       [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }) != line.end();
}

ImVec4 LevelColor(LogLevel level) {
    switch (level) {
    case LogLevel::Error: return Red;
    case LogLevel::Warning: return Amber;
    case LogLevel::Debug: return Dim;
    case LogLevel::Normal: break;
    }
    return ImGui::GetStyle().Colors[ImGuiCol_Text];
}

}

void LauncherApp::OpenLogViewer(const std::string& serial) {
    logSerial_ = serial;
    logName_ = serial;
    for (const auto& game : result_.games) {
        if (game.metadata.titleId == serial) logName_ = game.metadata.name;
    }
    logFiles_ = ListGameLogs(layout_, serial);
    logSearch_.clear();
    logLevel_ = 0;
    logFollow_ = true;
    LoadLog(0);
    openLog_ = true;
}

void LauncherApp::LoadLog(std::size_t pick) {
    logPick_ = pick;
    log_ = pick < logFiles_.size() ? ReadLog(logFiles_[pick]) : LogText{};
    logLevelShown_ = -1;  // filter again
    logAnchor_ = logSelected_ = -1;
    logToEnd_ = 2;
    logCheckedAt_ = SDL_GetTicks();
}

void LauncherApp::FilterLog() {
    logShown_.clear();
    std::fill(std::begin(logCounts_), std::end(logCounts_), 0);
    for (std::size_t i = 0; i < log_.Lines(); ++i) {
        const auto level = log_.levels[i];
        ++logCounts_[static_cast<int>(level)];
        if (logLevel_ == 1 && level != LogLevel::Warning && level != LogLevel::Error) continue;
        if (logLevel_ == 2 && level != LogLevel::Error) continue;
        if (!ContainsCaseless(log_.Line(i), logSearch_)) continue;
        logShown_.push_back(static_cast<std::uint32_t>(i));
    }
    logSearchShown_ = logSearch_;
    logLevelShown_ = logLevel_;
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
    if (logFollow_ && !log_.file.empty() && SDL_GetTicks() - logCheckedAt_ >= RefreshMs) {
        logCheckedAt_ = SDL_GetTicks();
        if (logPick_ == 0) {
            // A newer run may have started since: follow that one.
            const auto files = ListGameLogs(layout_, logSerial_);
            if (!files.empty() && !logFiles_.empty() && files.front() != logFiles_.front()) {
                logFiles_ = files;
                LoadLog(0);
            }
        }
        if (RefreshLog(log_)) {
            logLevelShown_ = -1;
            logToEnd_ = 2;
        }
    }
    if (logLevelShown_ != logLevel_ || logSearchShown_ != logSearch_) FilterLog();

    std::string note;
    if (log_.file.empty()) {
        note = T("No logs yet: one is written each time the game runs.");
    } else {
        note = ToUtf8(log_.file.filename()) + "  \xC2\xB7  " + Fmt(T("{0} lines"), {std::to_string(log_.Lines())}) + "  \xC2\xB7  " + FormatBytes(log_.fileSize);
        if (log_.skipped > 0) note += "  \xC2\xB7  " + Fmt(T("the first {0} are left out"), {FormatBytes(log_.skipped)});
        if (!log_.error.empty()) note = log_.error;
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
        SearchField("##log-search", logSearch_, T("Search the log"), std::min(ImGui::GetFontSize() * 16.0f, ImGui::GetContentRegionAvail().x * 0.35f), height);
        ImGui::SameLine(0, gap);
        // Levels as a segmented control, each with its count.
        const std::string labels[] = {
            T("All"),
            Fmt(T("Warnings {0}"), {std::to_string(logCounts_[static_cast<int>(LogLevel::Warning)])}),  // shows errors too
            Fmt(T("Errors {0}"), {std::to_string(logCounts_[static_cast<int>(LogLevel::Error)])}),
        };
        const ImVec4 tints[] = {Accent, Amber, Red};
        auto* draw = ImGui::GetWindowDrawList();
        const float pad = ImGui::GetFontSize() * 0.8f;
        float total = 0;
        for (const auto& label : labels) total += ImGui::CalcTextSize(label.c_str()).x + pad * 2;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        draw->AddRectFilled(at, ImVec2(at.x + total, at.y + height), ImGui::GetColorU32(ImGuiCol_Button), height * 0.5f);
        for (int i = 0; i < 3; ++i) {
            const float width = ImGui::CalcTextSize(labels[i].c_str()).x + pad * 2;
            const ImVec2 start = ImGui::GetCursorScreenPos();
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("level", ImVec2(width, height))) logLevel_ = i;
            ImGui::PopID();
            const bool chosen = logLevel_ == i;
            if (chosen) draw->AddRectFilled(ImVec2(start.x + 2 * s, start.y + 2 * s), ImVec2(start.x + width - 2 * s, start.y + height - 2 * s), ImGui::GetColorU32(Fade(tints[i], 0.30f)), height * 0.5f);
            else if (ImGui::IsItemHovered()) draw->AddRectFilled(ImVec2(start.x + 2 * s, start.y + 2 * s), ImVec2(start.x + width - 2 * s, start.y + height - 2 * s), ImGui::GetColorU32(ImGuiCol_ButtonHovered), height * 0.5f);
            const ImVec2 size = ImGui::CalcTextSize(labels[i].c_str());
            draw->AddText(ImVec2(start.x + (width - size.x) * 0.5f, start.y + (height - size.y) * 0.5f), ImGui::GetColorU32(chosen ? ImGui::GetStyle().Colors[ImGuiCol_Text] : Dim), labels[i].c_str());
            ImGui::SameLine(0, 0);
        }
        const float right = ImGui::GetWindowContentRegionMax().x + ImGui::GetWindowPos().x;
        const auto next = [&](float width, float space) {
            ImGui::SameLine(0, space);
            if (ImGui::GetCursorScreenPos().x + width > right) ImGui::NewLine();
        };
        const auto chipWidth = [&](const char* label) { return ImGui::GetFontSize() * 2.85f + ImGui::CalcTextSize(label).x; };  // as ChipButton measures it
        next(40.0f * s + gap * 0.75f + ImGui::CalcTextSize(T("Follow")).x, gap * 2);
        ImGui::AlignTextToFramePadding();
        if (Toggle("##follow", &logFollow_) && logFollow_) logToEnd_ = 2;
        ImGui::SameLine(0, gap * 0.75f);
        ImGui::TextUnformatted(T("Follow"));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Read what the game writes as it runs, and stay at the end"));
        const bool some = logSelected_ >= 0;
        next(chipWidth(some ? T("Copy selected") : T("Copy")), gap * 2);
        if (ChipButton(some ? T("Copy selected") : T("Copy"), ChipIcon::Report, ImGui::GetStyle().Colors[ImGuiCol_Text])) {
            std::string copied;
            if (some) {
                const auto from = static_cast<std::size_t>(std::min(logAnchor_, logSelected_));
                const auto to = static_cast<std::size_t>(std::max(logAnchor_, logSelected_));
                for (std::size_t i = from; i <= to && i < log_.Lines(); ++i) copied.append(log_.Line(i)).push_back('\n');
            } else {
                for (const auto index : logShown_) copied.append(log_.Line(index)).push_back('\n');
            }
            ImGui::SetClipboardText(copied.c_str());
            message_ = Message{Green, T("Copied"), some ? T("the selected lines") : T("the lines shown")};
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Click a line to select it, Shift+click to select up to it; without a selection, every line shown"));
        next(chipWidth(T("Open in app")), gap);
        if (ChipButton(T("Open in app"), ChipIcon::Log, ImGui::GetStyle().Colors[ImGuiCol_Text]) && !log_.file.empty()) OpenPath(log_.file);
        next(chipWidth(T("Folder")), gap);
        if (ChipButton(T("Folder"), ChipIcon::Folder, ImGui::GetStyle().Colors[ImGuiCol_Text])) OpenFolder(layout_.Logs(logSerial_));
    }
    ImGui::Spacing();

    // The lines: a gutter of line numbers, then the text in its level's color.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Fade(ImGui::GetStyle().Colors[ImGuiCol_FrameBg], 0.9f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * s, 8.0f * s));
    ImGui::BeginChild("lines", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_HorizontalScrollbar);
    if (MonoFont != nullptr) ImGui::PushFont(MonoFont, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));  // rows touch
    if (log_.Lines() == 0 || logShown_.empty()) {
        ImGui::TextColored(Dim, "%s", log_.Lines() == 0 ? T("Nothing written yet.") : T("No line matches."));
    } else {
        auto* draw = ImGui::GetWindowDrawList();
        const float lineHeight = std::round(ImGui::GetFontSize() * 1.45f);
        const float digit = ImGui::CalcTextSize("0").x;
        const float gutter = digit * static_cast<float>(std::to_string(log_.Lines()).size()) + 14.0f * s;
        const bool shift = ImGui::GetIO().KeyShift;
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(logShown_.size()), lineHeight);
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const auto index = logShown_[static_cast<std::size_t>(row)];
                const auto line = log_.Line(index);
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float width = std::max(ImGui::GetContentRegionAvail().x, gutter + ImGui::CalcTextSize(line.data(), line.data() + std::min<std::size_t>(line.size(), 4000)).x);
                ImGui::PushID(static_cast<int>(index));
                if (ImGui::InvisibleButton("line", ImVec2(width, lineHeight))) {
                    if (shift && logAnchor_ >= 0) {
                        logSelected_ = index;
                    } else if (logSelected_ == static_cast<std::int64_t>(index) && logAnchor_ == logSelected_) {
                        logAnchor_ = logSelected_ = -1;  // a second click unselects
                    } else {
                        logAnchor_ = logSelected_ = index;
                    }
                }
                const bool hovered = ImGui::IsItemHovered();
                ImGui::PopID();
                const bool selected = logSelected_ >= 0 && static_cast<std::int64_t>(index) >= std::min(logAnchor_, logSelected_) &&
                                      static_cast<std::int64_t>(index) <= std::max(logAnchor_, logSelected_);
                const auto level = log_.levels[index];
                if (selected) draw->AddRectFilled(at, ImVec2(at.x + width, at.y + lineHeight), ImGui::GetColorU32(Fade(Accent, 0.28f)), 4.0f * s);
                else if (level == LogLevel::Error) draw->AddRectFilled(at, ImVec2(at.x + width, at.y + lineHeight), ImGui::GetColorU32(Fade(Red, 0.10f)), 4.0f * s);
                else if (hovered) draw->AddRectFilled(at, ImVec2(at.x + width, at.y + lineHeight), ImGui::GetColorU32(ImGuiCol_ButtonHovered), 4.0f * s);
                const std::string number = std::to_string(index + 1);
                const float textY = at.y + (lineHeight - ImGui::GetFontSize()) * 0.5f;
                draw->AddText(ImVec2(at.x + gutter - 14.0f * s - ImGui::CalcTextSize(number.c_str()).x, textY), ImGui::GetColorU32(Fade(Dim, 0.7f)), number.c_str());
                // The search's matches get a mark under the text.
                const float textX = at.x + gutter;
                if (!logSearch_.empty()) {
                    for (std::size_t from = 0; from < line.size();) {
                        const auto hit = std::search(line.begin() + static_cast<std::ptrdiff_t>(from), line.end(), logSearch_.begin(), logSearch_.end(),
                                                     [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
                        if (hit == line.end()) break;
                        const auto start = static_cast<std::size_t>(hit - line.begin());
                        const float x0 = textX + ImGui::CalcTextSize(line.data(), line.data() + start).x;
                        const float x1 = x0 + ImGui::CalcTextSize(line.data() + start, line.data() + start + logSearch_.size()).x;
                        draw->AddRectFilled(ImVec2(x0 - 1, at.y), ImVec2(x1 + 1, at.y + lineHeight), ImGui::GetColorU32(Fade(Amber, 0.35f)), 3.0f * s);
                        from = start + logSearch_.size();
                    }
                }
                draw->AddText(ImVec2(textX, textY), ImGui::GetColorU32(LevelColor(level)), line.data(), line.data() + line.size());
            }
        }
        clipper.End();
        if (logToEnd_ > 0) ImGui::SetScrollHereY(1.0f);
        // Scrolling up by hand stops following.
        if (logFollow_ && logToEnd_ == 0 && ImGui::GetScrollY() < ImGui::GetScrollMaxY() - lineHeight && (ImGui::GetIO().MouseWheel > 0 || ImGui::IsMouseDragging(0))) logFollow_ = false;
    }
    if (logToEnd_ > 0) --logToEnd_;
    ImGui::PopStyleVar();
    if (MonoFont != nullptr) ImGui::PopFont();
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C) && logSelected_ >= 0 && !ImGui::GetIO().WantTextInput) {
        std::string copied;
        for (auto i = std::min(logAnchor_, logSelected_); i <= std::max(logAnchor_, logSelected_) && i < static_cast<std::int64_t>(log_.Lines()); ++i) {
            copied.append(log_.Line(static_cast<std::size_t>(i))).push_back('\n');
        }
        ImGui::SetClipboardText(copied.c_str());
    }
    if (close || (!ImGui::GetIO().WantTextInput && (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)))) {
        log_ = LogText{};
        logShown_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace app
