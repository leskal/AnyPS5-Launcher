// The trophies window, and the trophy summary of the details panel.

#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

const TrophySet* LauncherApp::TrophiesOf(const GameEntry& game, bool& loading) const {
    const auto found = trophies_.find(GameKey(game));
    loading = found == trophies_.end();
    return found == trophies_.end() || !found->second ? nullptr : &*found->second;
}

void LauncherApp::ProgressBar(float fraction, float width, ImVec4 color) {
    const float height = ImGui::GetFontSize() * 0.4f;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(Fade(Dim, 0.25f)), height * 0.5f);
    if (fraction > 0) draw->AddRectFilled(at, ImVec2(at.x + width * std::min(fraction, 1.0f), at.y + height), ImGui::GetColorU32(color), height * 0.5f);
    ImGui::Dummy(ImVec2(width, height));
}

void LauncherApp::DrawGradeCounts(const TrophySet& set) {
    bool first = true;
    for (const auto grade : {TrophyGrade::Platinum, TrophyGrade::Gold, TrophyGrade::Silver, TrophyGrade::Bronze}) {
        const auto count = set.Count(grade);
        if (count.total == 0) continue;
        const auto text = std::to_string(count.earned) + "/" + std::to_string(count.total);
        const float icon = ImGui::GetFontSize() * 1.15f;
        if (!first) {
            ImGui::SameLine(0, ImGui::GetFontSize() * 1.2f);
            if (ImGui::GetContentRegionAvail().x < icon + ImGui::CalcTextSize(text.c_str()).x + ImGui::GetFontSize() * 0.3f) ImGui::NewLine();
        }
        first = false;
        ImGui::BeginGroup();
        TrophyIcon(grade, icon);
        ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (icon - ImGui::GetFontSize()) * 0.5f);
        ImGui::TextColored(GradeColor(grade), "%s", text.c_str());
        ImGui::EndGroup();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(T("%s: %s earned"), T(TrophyGradeName(grade)), text.c_str());
    }
}

void LauncherApp::DrawTrophySummary(const GameEntry& game) {
    bool loading = false;
    const auto* set = TrophiesOf(game, loading);
    if (loading) {
        ImGui::TextColored(Dim, "%s", T("Reading the trophy list..."));
        return;
    }
    if (set == nullptr) {
        ImGui::TextColored(Dim, "%s", T("No trophy list in the game files (sce_sys/trophy2 or sce_sys/trophy)."));
        return;
    }
    if (set->encrypted) {
        DrawLockedTrophies(*set);
        return;
    }
    const auto count = set->Count();
    ImGui::Text(T("%d of %d earned  \xC2\xB7  %d%%"), count.earned, count.total, set->Percent());
    ProgressBar(static_cast<float>(set->Percent()) / 100.0f, ImGui::GetContentRegionAvail().x, Accent);
    DrawGradeCounts(*set);
}

void LauncherApp::DrawLockedTrophies(const TrophySet& set) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::Text(T("%d trophies"), set.lockedCount);
    const bool badKey = !settings_.ps4TrophyKey.empty();
    ImGui::TextColored(badKey ? Amber : Dim, "%s",
                       badKey ? T("The PS4 trophy key in Settings doesn't open this list. Check that it's your console's key (32 hex digits).")
                              : T("This PS4 game's trophy list is encrypted. Add your console's PS4 trophy key in Settings > Games to see the names and grades."));
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 2.0f * scale_));
    if (ChipButton(T("Open Settings"), ChipIcon::Settings, Accent)) {
        ImGui::CloseCurrentPopup();
        settingsPage_ = SettingsPage::Games;
        OpenSettings();
    }
}

void LauncherApp::OpenTrophies() {
    trophyFilter_ = 0;
    openTrophies_ = true;
    // Read the records again: a run may have changed them.
    if (const auto* game = SelectedGame()) trophyAsked_.erase(GameKey(*game));
}

void LauncherApp::DrawTrophies() {
    if (openTrophies_) {
        ImGui::OpenPopup("Trophies");
        openTrophies_ = false;
    }
    FollowWindow(0.70f, 0.86f);
    if (!BeginDialog("Trophies")) return;
    const auto* game = SelectedGame();
    bool loading = false;
    const auto* set = game != nullptr ? TrophiesOf(*game, loading) : nullptr;
    const std::string title = game == nullptr ? std::string(T("Trophies")) : T("Trophies: ") + game->metadata.name;
    const std::string note = set == nullptr || set->encrypted ? std::string() : std::to_string(set->Count().earned) + T(" of ") + std::to_string(set->Count().total) +
                                                              T(" earned, ") + std::to_string(set->Percent()) + T("%. Kept per profile (") + layout_.profile +
                                                              T("); the list updates when the game closes.");
    if (DialogHeader(title.c_str(), note.c_str())) ImGui::CloseCurrentPopup();
    if (set == nullptr) {
        ImGui::TextColored(Dim, "%s", loading ? T("Reading the trophy list...") : T("This game has no trophy list in its files (sce_sys/trophy2 or sce_sys/trophy)."));
        ImGui::EndPopup();
        return;
    }
    if (set->encrypted) {
        DrawLockedTrophies(*set);
        ImGui::EndPopup();
        return;
    }
    ProgressBar(static_cast<float>(set->Percent()) / 100.0f, ImGui::GetContentRegionAvail().x, Accent);
    ImGui::Spacing();
    DrawGradeCounts(*set);
    ImGui::Spacing();
    const char* filters[] = {T("All"), T("Earned"), T("Not earned")};
    Segmented("trophy-filter", filters, 3, trophyFilter_);
    ImGui::SameLine(0, ImGui::GetFontSize());
    ImGui::Checkbox(T("Show hidden trophies"), &showHidden_);
    ImGui::Spacing();

    ImGui::BeginChild("trophy-list", ImVec2(0, 0), ImGuiChildFlags_None);
    const float icon = ImGui::GetFontSize() * 3.2f;
    if (ImGui::BeginTable("trophies", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("icon", ImGuiTableColumnFlags_WidthFixed, icon);
        ImGui::TableSetupColumn("text", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("state", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 9.5f);
        for (const auto& trophy : set->trophies) {
            const bool earned = trophy.earnedAt.has_value();
            if ((trophyFilter_ == 1 && !earned) || (trophyFilter_ == 2 && earned)) continue;
            const bool secret = trophy.hidden && !earned && !showHidden_;
            ImGui::PushID(static_cast<int>(trophy.label * 100000 + static_cast<std::uint32_t>(trophy.id)));
            ImGui::TableNextRow(ImGuiTableRowFlags_None, icon + ImGui::GetStyle().CellPadding.y * 2);
            ImGui::TableNextColumn();
            const ImVec2 at = ImGui::GetCursorScreenPos();
            auto* draw = ImGui::GetWindowDrawList();
            const auto key = game->location / ("trophy-" + std::to_string(trophy.label) + "-" + std::to_string(trophy.id));
            auto* texture = secret ? nullptr : icons_->Get(key, trophy.icon);
            if (texture != nullptr) {
                draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), at, ImVec2(at.x + icon, at.y + icon), ImVec2(0, 0), ImVec2(1, 1),
                                      ImGui::GetColorU32(ImVec4(1, 1, 1, earned ? 1.0f : 0.35f)), 8.0f * scale_);
            } else {
                draw->AddRectFilled(at, ImVec2(at.x + icon, at.y + icon), ImGui::GetColorU32(Placeholder), 8.0f * scale_);
                if (secret) {
                    const ImVec2 size = ImGui::CalcTextSize("?");
                    draw->AddText(ImVec2(at.x + (icon - size.x) * 0.5f, at.y + (icon - size.y) * 0.5f), ImGui::GetColorU32(Dim), "?");
                }
            }
            ImGui::Dummy(ImVec2(icon, icon));
            ImGui::TableNextColumn();
            ImGui::PushTextWrapPos(0.0f);
            const ImVec4 text = earned ? ImGui::GetStyle().Colors[ImGuiCol_Text] : Fade(ImGui::GetStyle().Colors[ImGuiCol_Text], 0.6f);
            ImGui::TextColored(text, "%s", secret ? T("Hidden trophy") : (trophy.name.empty() ? (T("Trophy ") + std::to_string(trophy.id)).c_str() : trophy.name.c_str()));
            ImGui::TextColored(Dim, "%s", secret ? T("Keep playing to find out what it is.") : trophy.detail.c_str());
            if (trophy.statId && !earned) {
                ProgressBar(static_cast<float>(trophy.progress) / static_cast<float>(trophy.target), ImGui::GetContentRegionAvail().x * 0.6f, GradeColor(trophy.grade));
                ImGui::SameLine();
                ImGui::TextColored(Dim, T("%llu/%llu"), static_cast<unsigned long long>(trophy.progress), static_cast<unsigned long long>(trophy.target));
            }
            ImGui::PopTextWrapPos();
            ImGui::TableNextColumn();
            TrophyIcon(trophy.grade, ImGui::GetFontSize() * 1.6f);
            if (earned) ImGui::TextColored(Green, "%s", LocalDate(*trophy.earnedAt).c_str());
            else ImGui::TextColored(Dim, "%s", T("Not earned"));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
    ImGui::EndPopup();
}

}  // namespace app
