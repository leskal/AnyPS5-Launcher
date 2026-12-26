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

void LauncherApp::DrawGradeCounts(const TrophySet& set, std::optional<std::uint32_t> label) {
    bool first = true;
    for (const auto grade : {TrophyGrade::Platinum, TrophyGrade::Gold, TrophyGrade::Silver, TrophyGrade::Bronze}) {
        const auto count = set.Count(grade, label);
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
    trophyGame_ = 0;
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
    // A collection: its games down the side, the chosen one's trophies beside them.
    std::optional<std::uint32_t> only;
    if (set->games.size() > 1) {
        if (trophyGame_ >= set->games.size()) trophyGame_ = 0;
        DrawTrophyGames(*game, *set);
        only = set->games[trophyGame_].label;
        ImGui::SameLine(0, ImGui::GetFontSize());
        ImGui::BeginChild("trophy-game", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);  // no name above: the chosen card shows it
    }
    ProgressBar(static_cast<float>(set->Percent(only)) / 100.0f, ImGui::GetContentRegionAvail().x, Accent);
    ImGui::Spacing();
    DrawGradeCounts(*set, only);
    ImGui::Spacing();
    const char* filters[] = {T("All"), T("Earned"), T("Not earned")};
    Segmented("trophy-filter", filters, 3, trophyFilter_);
    // Beside the filter when there's room (a collection's narrower list may have none).
    const float checkbox = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(T("Show hidden trophies")).x;
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (right - ImGui::GetItemRectMax().x - ImGui::GetFontSize() >= checkbox) ImGui::SameLine(0, ImGui::GetFontSize());
    ImGui::Checkbox(T("Show hidden trophies"), &showHidden_);
    ImGui::Spacing();

    BeginPadBody("trophy-list", ImVec2(0, 0));
    const float icon = ImGui::GetFontSize() * 3.2f;
    if (ImGui::BeginTable("trophies", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("icon", ImGuiTableColumnFlags_WidthFixed, icon);
        ImGui::TableSetupColumn("text", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("state", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 9.5f);
        for (const auto& trophy : set->trophies) {
            const bool earned = trophy.earnedAt.has_value();
            if ((trophyFilter_ == 1 && !earned) || (trophyFilter_ == 2 && earned) || (only && trophy.label != *only)) continue;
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
            // The row can have the pad's or the keys' focus: moving down the list scrolls it.
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
            ImGui::Selectable("##trophy", false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_NoAutoClosePopups, ImVec2(0, icon));
            ImGui::PopStyleColor(2);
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
    EndPadBody();
    if (only) ImGui::EndChild();
    ImGui::EndPopup();
}

void LauncherApp::DrawTrophyGames(const GameEntry& game, const TrophySet& set) {
    const float font = ImGui::GetFontSize();
    const float width = font * 17.0f;
    const float pad = font * 0.55f;
    // The box a game's icon fits in: a PS4 set icon is 320x176, a PS5 one square.
    const ImVec2 box(font * 5.2f, font * 3.0f);
    const float height = font * 4.2f;
    ImGui::BeginChild("trophy-games", ImVec2(width, 0), ImGuiChildFlags_NavFlattened);
    auto* draw = ImGui::GetWindowDrawList();
    for (std::size_t index = 0; index < set.games.size(); ++index) {
        const auto& entry = set.games[index];
        const bool chosen = index == trophyGame_;
        ImGui::PushID(static_cast<int>(entry.label));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float cardWidth = ImGui::GetContentRegionAvail().x;
        if (ImGui::InvisibleButton("game", ImVec2(cardWidth, height), ImGuiButtonFlags_EnableNav)) trophyGame_ = index;  // reachable with keys and pads too
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 end(at.x + cardWidth, at.y + height);
        const float round = 10.0f * scale_;
        draw->AddRectFilled(at, end, ImGui::GetColorU32(chosen ? Fade(Accent, 0.18f) : hovered ? CardHover : Card), round);
        if (chosen) draw->AddRect(at, end, ImGui::GetColorU32(Accent), round, 0, 2.0f * scale_);
        const ImVec2 boxAt(at.x + pad, at.y + (height - box.y) * 0.5f);
        const auto key = game.location / ("trophy-game-" + std::to_string(entry.label));
        float textureWidth = 0;
        float textureHeight = 0;
        auto* texture = icons_->Get(key, entry.icon);
        if (texture != nullptr && SDL_GetTextureSize(texture, &textureWidth, &textureHeight) && textureWidth > 0 && textureHeight > 0) {
            // Its own shape, as large as the box allows, centred in it.
            const float fit = std::min(box.x / textureWidth, box.y / textureHeight);
            const ImVec2 size(textureWidth * fit, textureHeight * fit);
            const ImVec2 iconAt(boxAt.x + (box.x - size.x) * 0.5f, boxAt.y + (box.y - size.y) * 0.5f);
            draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), iconAt, ImVec2(iconAt.x + size.x, iconAt.y + size.y), ImVec2(0, 0), ImVec2(1, 1),
                                  IM_COL32_WHITE, 6.0f * scale_);
        } else {
            draw->AddRectFilled(boxAt, ImVec2(boxAt.x + box.x, boxAt.y + box.y), ImGui::GetColorU32(Placeholder), 6.0f * scale_);
        }
        // The name in up to two lines, then the game's count.
        const float textX = boxAt.x + box.x + pad;
        const float textWidth = end.x - pad - textX;
        const float lineHeight = ImGui::GetTextLineHeight();
        const float top = at.y + (height - lineHeight * 3.0f) * 0.5f;
        draw->PushClipRect(ImVec2(textX, top), ImVec2(end.x - pad, top + lineHeight * 2.0f), true);
        draw->AddText(ImGui::GetFont(), font, ImVec2(textX, top), ImGui::GetColorU32(ImGuiCol_Text), entry.title.c_str(), nullptr, textWidth);
        draw->PopClipRect();
        // The whole name when two lines cut it.
        if (hovered && ImGui::CalcTextSize(entry.title.c_str(), nullptr, false, textWidth).y > lineHeight * 2.5f) ImGui::SetTooltip("%s", entry.title.c_str());
        const auto count = set.Count(entry.label);
        const auto meta = std::to_string(count.earned) + "/" + std::to_string(count.total) + "  \xC2\xB7  " + std::to_string(set.Percent(entry.label)) + "%";
        draw->AddText(ImVec2(textX, top + lineHeight * 2.0f), ImGui::GetColorU32(Dim), meta.c_str());
        ImGui::PopID();
        ImGui::Dummy(ImVec2(0, font * 0.15f));
    }
    ImGui::EndChild();
}

}  // namespace app
