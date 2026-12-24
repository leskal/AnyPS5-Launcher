#include "app/LogPane.hpp"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <string_view>
#include <utility>

#include "app/Ui.hpp"
#include "core/Settings.hpp"

namespace app {

using namespace launcher;

namespace {

constexpr float TextPoints = 13.0f;  // the lines at 100 percent; the launcher's own text is 17

bool SameLetter(unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }

bool ContainsCaseless(std::string_view line, std::string_view needle) {
    if (needle.empty()) return true;
    return std::search(line.begin(), line.end(), needle.begin(), needle.end(), SameLetter) != line.end();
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

// Not rounded, as ImGui::CalcTextSize is: pieces of a line can be added up.
float TextWidth(std::string_view text) {
    return ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.0f, text.data(), text.data() + text.size()).x;
}

float LevelPad() { return ImGui::GetFontSize() * 0.8f; }

}

void LogPane::Show(LogText text) {
    log = std::move(text);
    stale_ = true;
    cleared_ = 0;
    gone_ = 0;
    anchor_ = selected_ = -1;
    ToEnd();
}

bool LogPane::Refresh(std::uint64_t maxBytes) {
    const auto restarts = log.restarts;
    const auto dropped = log.dropped;
    if (!RefreshLog(log, maxBytes)) return false;
    if (log.restarts != restarts) {
        cleared_ = 0;
        anchor_ = selected_ = -1;
    } else if (log.dropped != dropped) {
        const auto lines = log.dropped - dropped;
        gone_ += static_cast<std::size_t>(std::count_if(shown_.begin(), shown_.end(), [&](std::uint32_t index) { return index < lines; }));
        // A selection keeps the lines that are left of it.
        if (selected_ >= 0) {
            const auto first = static_cast<std::int64_t>(log.dropped);
            if (std::max(anchor_, selected_) < first) {
                anchor_ = selected_ = -1;
            } else {
                anchor_ = std::max(anchor_, first);
                selected_ = std::max(selected_, first);
            }
        }
    }
    stale_ = true;
    if (follow) ToEnd();
    return true;
}

void LogPane::Clear() {
    cleared_ = Number(log.Lines());
    stale_ = true;
    anchor_ = selected_ = -1;
}

void LogPane::Filter() {
    if (!stale_ && levelShown_ == level_ && searchShown_ == search) return;
    shown_.clear();
    std::fill(std::begin(counts_), std::end(counts_), 0);
    const auto dropped = static_cast<std::int64_t>(log.dropped);
    for (auto i = static_cast<std::size_t>(std::max<std::int64_t>(0, cleared_ - dropped)); i < log.Lines(); ++i) {
        const auto level = log.levels[i];
        ++counts_[static_cast<int>(level)];
        if (level_ == 1 && level != LogLevel::Warning && level != LogLevel::Error) continue;
        if (level_ == 2 && level != LogLevel::Error) continue;
        if (!ContainsCaseless(log.Line(i), search)) continue;
        shown_.push_back(static_cast<std::uint32_t>(i));
    }
    stale_ = false;
    levelShown_ = level_;
    searchShown_ = search;
}

std::string LogPane::CopyText() const {
    std::string copied;
    if (selected_ >= 0) {
        for (auto number = std::min(anchor_, selected_); number <= std::max(anchor_, selected_); ++number) {
            const auto index = number - static_cast<std::int64_t>(log.dropped);
            if (index < 0 || index >= static_cast<std::int64_t>(log.Lines())) continue;
            copied.append(log.Line(static_cast<std::size_t>(index))).push_back('\n');
        }
    } else {
        for (const auto index : shown_) copied.append(log.Line(index)).push_back('\n');
    }
    return copied;
}

std::string LogPane::LevelLabel(int level) const {
    if (level == 0) return T("All");
    if (level == 1) return Fmt(T("Warnings {0}"), {std::to_string(counts_[static_cast<int>(LogLevel::Warning)])});  // shows errors too
    return Fmt(T("Errors {0}"), {std::to_string(counts_[static_cast<int>(LogLevel::Error)])});
}

float LogPane::LevelsWidth(const LogPane& pane) {
    float total = 0;
    for (int i = 0; i < 3; ++i) total += ImGui::CalcTextSize(pane.LevelLabel(i).c_str()).x + LevelPad() * 2;
    return total;
}

void LogPane::DrawLevels(float s) {
    const float height = ImGui::GetFrameHeight();
    const ImVec4 tints[] = {Accent, Amber, Red};
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    draw->AddRectFilled(at, ImVec2(at.x + LevelsWidth(*this), at.y + height), ImGui::GetColorU32(ImGuiCol_Button), height * 0.5f);
    for (int i = 0; i < 3; ++i) {
        const std::string label = LevelLabel(i);
        const ImVec2 size = ImGui::CalcTextSize(label.c_str());
        const float width = size.x + LevelPad() * 2;
        if (i > 0) ImGui::SameLine(0, 0);
        const ImVec2 start = ImGui::GetCursorScreenPos();
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("level", ImVec2(width, height), ImGuiButtonFlags_EnableNav)) level_ = i;
        ImGui::PopID();
        const bool chosen = level_ == i;
        const ImVec2 from(start.x + 2 * s, start.y + 2 * s), to(start.x + width - 2 * s, start.y + height - 2 * s);
        if (chosen) draw->AddRectFilled(from, to, ImGui::GetColorU32(Fade(tints[i], 0.30f)), height * 0.5f);
        else if (ImGui::IsItemHovered()) draw->AddRectFilled(from, to, ImGui::GetColorU32(ImGuiCol_ButtonHovered), height * 0.5f);
        draw->AddText(ImVec2(start.x + (width - size.x) * 0.5f, start.y + (height - size.y) * 0.5f),
                      ImGui::GetColorU32(chosen ? ImGui::GetStyle().Colors[ImGuiCol_Text] : Dim), label.c_str());
    }
}

void LogPane::DrawLines(ImFont* mono, float s, int& textSize, const char* nothing, bool keys) {
    // A gutter of line numbers, then the text in its level's color.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Fade(ImGui::GetStyle().Colors[ImGuiCol_FrameBg], 0.9f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * s, 8.0f * s));
    ImGui::BeginChild("lines", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_HorizontalScrollbar | (keys ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoNav));
    const auto& io = ImGui::GetIO();
    if (ImGui::IsWindowHovered() && io.KeyCtrl && io.MouseWheel != 0.0f) textSize = std::clamp(textSize + (io.MouseWheel > 0 ? 10 : -10), MinLogTextSize, MaxLogTextSize);
    if (ImGui::IsWindowFocused() && !io.WantTextInput && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_0)) textSize = 100;
    ImGui::PushFont(mono, TextPoints * static_cast<float>(textSize) / 100.0f);
    const float lineHeight = std::round(ImGui::GetFontSize() * 1.45f);
    const float heightBefore = lineHeight_ > 0.0f ? lineHeight_ : lineHeight;
    lineHeight_ = lineHeight;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));  // rows touch
    const auto gone = std::exchange(gone_, 0);
    if (lineHeight != heightBefore && follow) ToEnd();
    if (toEnd_ == 0 && (gone > 0 || lineHeight != heightBefore)) {
        // The same lines stay in view, and with another size the one under the mouse stays there.
        const float mouse = ImGui::IsWindowHovered() ? io.MousePos.y - ImGui::GetWindowPos().y - ImGui::GetCursorStartPos().y - ImGui::GetScrollY() : 0.0f;
        const float lines = (ImGui::GetScrollY() + mouse) / heightBefore - static_cast<float>(gone);
        ImGui::SetScrollY(std::max(0.0f, lines * lineHeight - mouse));
    }
    if (shown_.empty()) {
        const bool any = counts_[0] + counts_[1] + counts_[2] + counts_[3] > 0;
        ImGui::TextColored(Dim, "%s", any ? T("No line matches.") : nothing);
    } else {
        auto* draw = ImGui::GetWindowDrawList();
        const float digit = ImGui::CalcTextSize("0").x;
        const float gutter = digit * static_cast<float>(std::to_string(Number(log.Lines())).size()) + 14.0f * s;
        const bool shift = io.KeyShift;
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown_.size()), lineHeight);
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const auto index = shown_[static_cast<std::size_t>(row)];
                const auto number = Number(index);
                const auto line = log.Line(index);
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float width = std::max(ImGui::GetContentRegionAvail().x, gutter + ImGui::CalcTextSize(line.data(), line.data() + std::min<std::size_t>(line.size(), 4000)).x);
                ImGui::PushID(static_cast<int>(number));
                if (ImGui::InvisibleButton("line", ImVec2(width, lineHeight), keys ? ImGuiButtonFlags_EnableNav : ImGuiButtonFlags_None)) {
                    if (shift && anchor_ >= 0) {
                        selected_ = number;
                    } else if (selected_ == number && anchor_ == selected_) {
                        anchor_ = selected_ = -1;  // a second click unselects
                    } else {
                        anchor_ = selected_ = number;
                    }
                }
                const bool hovered = ImGui::IsItemHovered();
                ImGui::PopID();
                const bool selected = selected_ >= 0 && number >= std::min(anchor_, selected_) && number <= std::max(anchor_, selected_);
                const auto level = log.levels[index];
                if (selected) draw->AddRectFilled(at, ImVec2(at.x + width, at.y + lineHeight), ImGui::GetColorU32(Fade(Accent, 0.28f)), 4.0f * s);
                else if (level == LogLevel::Error) draw->AddRectFilled(at, ImVec2(at.x + width, at.y + lineHeight), ImGui::GetColorU32(Fade(Red, 0.10f)), 4.0f * s);
                else if (hovered) draw->AddRectFilled(at, ImVec2(at.x + width, at.y + lineHeight), ImGui::GetColorU32(ImGuiCol_ButtonHovered), 4.0f * s);
                const std::string label = std::to_string(number + 1);
                const float textY = at.y + (lineHeight - ImGui::GetFontSize()) * 0.5f;
                draw->AddText(ImVec2(at.x + gutter - 14.0f * s - ImGui::CalcTextSize(label.c_str()).x, textY), ImGui::GetColorU32(Fade(Dim, 0.7f)), label.c_str());
                // The search's matches get a mark under the text.
                const float textX = at.x + gutter;
                if (!search.empty()) {
                    const float edge = draw->GetClipRectMax().x;
                    float x = textX;  // where line[from] is
                    for (std::size_t from = 0; from < line.size() && x < edge;) {
                        const auto hit = std::search(line.begin() + static_cast<std::ptrdiff_t>(from), line.end(), search.begin(), search.end(), SameLetter);
                        if (hit == line.end()) break;
                        const auto start = static_cast<std::size_t>(hit - line.begin());
                        const float x0 = x + TextWidth(line.substr(from, start - from));
                        const float x1 = x0 + TextWidth(line.substr(start, search.size()));
                        draw->AddRectFilled(ImVec2(x0 - 1, at.y), ImVec2(x1 + 1, at.y + lineHeight), ImGui::GetColorU32(Fade(Amber, 0.35f)), 3.0f * s);
                        from = start + search.size();
                        x = x1;
                    }
                }
                draw->AddText(ImVec2(textX, textY), ImGui::GetColorU32(LevelColor(level)), line.data(), line.data() + line.size());
            }
        }
        clipper.End();
        if (toEnd_ > 0) ImGui::SetScrollHereY(1.0f);
        // Scrolling up by hand stops following, as does moving up the lines with the keys or a pad.
        const bool byKeys = keys && ImGui::IsWindowFocused() && io.NavVisible;
        const bool byHand = byKeys || (io.MouseWheel > 0 && !io.KeyCtrl && ImGui::IsWindowHovered()) || (ImGui::IsWindowFocused() && ImGui::IsMouseDown(0));
        if (follow && toEnd_ == 0 && byHand && ImGui::GetScrollY() < ImGui::GetScrollMaxY() - lineHeight) follow = false;
    }
    if (toEnd_ > 0) --toEnd_;
    ImGui::PopStyleVar();
    ImGui::PopFont();
    const bool focused = ImGui::IsWindowFocused();
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

    if (focused && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C) && HasSelection() && !io.WantTextInput) ImGui::SetClipboardText(CopyText().c_str());
}

}  // namespace app
