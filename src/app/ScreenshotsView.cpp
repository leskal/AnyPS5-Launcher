// The screenshots window.

#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

void LauncherApp::OpenScreenshots(const GameEntry& game) {
    settingsSerial_ = game.metadata.titleId;
    settingsName_ = game.metadata.name;
    shots_.clear();
    std::error_code error;
    for (std::filesystem::directory_iterator it(layout_.Screenshots(settingsSerial_), error), end; !error && it != end; it.increment(error)) {
        if (it->is_regular_file(error) && it->path().extension() == ".png") shots_.push_back(it->path());
    }
    std::sort(shots_.begin(), shots_.end(), [](const auto& a, const auto& b) { return a.filename() > b.filename(); });
    shotViewed_ = -1;
    openScreenshots_ = true;
}

SDL_Texture* LauncherApp::ShotTexture(const std::filesystem::path& file, int& budget) {
    static const std::vector<std::uint8_t> none;
    if (shotLoaded_.count(file) == 0) {
        if (budget <= 0) return nullptr;
        --budget;
        std::ifstream stream(file, std::ios::binary);
        const std::vector<std::uint8_t> png{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
        shotLoaded_.insert(file);
        return icons_->Get(file, png);
    }
    return icons_->Get(file, none);
}

void LauncherApp::DrawScreenshots() {
    if (openScreenshots_) {
        ImGui::OpenPopup("Screenshots");
        openScreenshots_ = false;
    }
    FollowWindow(0.86f, 0.90f);
    if (!BeginDialog("Screenshots")) return;
    const std::string title = T("Screenshots: ") + settingsName_;
    const std::string note = T("F12 while playing saves one. ") + std::to_string(shots_.size()) + (shots_.size() == 1 ? T(" picture") : T(" pictures")) + T(" in profile ") + layout_.profile + ".";
    // Back from one picture goes to all of them (below); from all of them it closes.
    bool close = DialogHeader(title.c_str(), note.c_str(), shotViewed_ < 0);
    if (ImGui::Button(T("Open folder"))) OpenFolder(layout_.Screenshots(settingsSerial_));
    ImGui::Spacing();
    int budget = 2;
    if (shotViewed_ >= 0 && shotViewed_ < static_cast<int>(shots_.size())) {
        // One picture, as large as fits; arrows (or the d-pad) move, Esc goes back.
        const auto& file = shots_[static_cast<std::size_t>(shotViewed_)];
        ImGui::TextUnformatted(ToUtf8(file.filename()).c_str());
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::GetFontSize() * 16);
        if (ImGui::Button("<")) shotViewed_ = std::max(0, shotViewed_ - 1);
        ImGui::SameLine();
        if (ImGui::Button(">")) shotViewed_ = std::min(static_cast<int>(shots_.size()) - 1, shotViewed_ + 1);
        ImGui::SameLine();
        if (ImGui::Button(T("Open"))) OpenPath(file);
        ImGui::SameLine();
        if (ImGui::Button(T("Delete"))) {
            try {
                MoveToBin(file);
                shots_.erase(shots_.begin() + shotViewed_);
                if (shotViewed_ >= static_cast<int>(shots_.size())) shotViewed_ = static_cast<int>(shots_.size()) - 1;
            } catch (const std::exception& failure) {
                message_ = Message{Red, T("Can't delete"), ReadableText(failure.what())};
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(T("All"))) shotViewed_ = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft)) shotViewed_ = std::max(0, shotViewed_ - 1);
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight)) shotViewed_ = std::min(static_cast<int>(shots_.size()) - 1, shotViewed_ + 1);
        if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) shotViewed_ = -1;
        if (shotViewed_ >= 0 && shotViewed_ < static_cast<int>(shots_.size())) {
            const ImVec2 room = ImGui::GetContentRegionAvail();
            budget = 1;
            if (auto* texture = ShotTexture(shots_[static_cast<std::size_t>(shotViewed_)], budget)) {
                float w = 0;
                float h = 0;
                SDL_GetTextureSize(texture, &w, &h);
                const float fit = std::min(room.x / std::max(w, 1.0f), room.y / std::max(h, 1.0f));
                const ImVec2 size(w * fit, h * fit);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room.x - size.x) * 0.5f);
                ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), size);
            } else {
                ImGui::TextColored(Dim, "%s", T("Loading..."));
            }
        }
    } else if (shots_.empty()) {
        ImGui::TextColored(Dim, "%s", T("No screenshots yet. Press F12 while the game plays."));
    } else {
        BeginPadBody("shots", ImVec2(0, 0));
        const float gap = 10.0f * scale_;
        const float avail = ImGui::GetContentRegionAvail().x;
        const int columns = std::max(1, static_cast<int>((avail + gap) / (240.0f * scale_ + gap)));
        const float width = (avail - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns);
        const float height = width * 9.0f / 16.0f;
        for (std::size_t i = 0; i < shots_.size(); ++i) {
            if (i % static_cast<std::size_t>(columns) != 0) ImGui::SameLine(0, gap);
            ImGui::PushID(static_cast<int>(i));
            const ImVec2 at = ImGui::GetCursorScreenPos();
            // Only pictures on screen are read.
            const bool visible = ImGui::IsRectVisible(ImVec2(width, height));
            if (ImGui::InvisibleButton("shot", ImVec2(width, height), ImGuiButtonFlags_EnableNav)) shotViewed_ = static_cast<int>(i);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ToUtf8(shots_[i].filename()).c_str());
            auto* draw = ImGui::GetWindowDrawList();
            SDL_Texture* texture = visible ? ShotTexture(shots_[i], budget) : nullptr;
            if (texture != nullptr) {
                draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), at, ImVec2(at.x + width, at.y + height), ImVec2(0, 0), ImVec2(1, 1),
                                      IM_COL32_WHITE, 8.0f * scale_);
            } else {
                draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(Placeholder), 8.0f * scale_);
            }
            if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) draw->AddRect(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(Accent), 8.0f * scale_, 0, 2.0f * scale_);
            ImGui::PopID();
        }
        EndPadBody();
    }
    if (close) {
        for (const auto& file : shotLoaded_) icons_->Forget(file);
        shotLoaded_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace app
