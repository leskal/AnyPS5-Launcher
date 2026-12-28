// The DLC window: a game's installed add-ons, with Remove for each, the kept packages of others,
// and Install from a package.

#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

const GameEntry* LauncherApp::DlcWindowGame() const {
    if (!dlcOpen_) return nullptr;
    for (const auto& game : result_.games) {
        if (ToUtf8(game.location) == dlcLocation_) return &game;
    }
    return nullptr;
}

void LauncherApp::OpenDlc(const GameEntry& game) {
    dlcOpen_ = true;
    openDlc_ = true;
    dlcLocation_ = ToUtf8(game.location);
    ForgetDlcList();
    RefreshDlc();
}

void LauncherApp::ForgetDlcList() {
    if (dlcList_) {
        for (const auto& [icon, bytes] : dlcList_->icons) icons_->Forget(icon);
    }
    dlcList_.reset();
}

void LauncherApp::RefreshDlc() {
    dlcWanted_ = true;
    StartDlcLoad();
}

void LauncherApp::StartDlcLoad() {
    if (!dlcWanted_ || dlcLoader_.Running()) return;
    dlcWanted_ = false;
    const auto* game = DlcWindowGame();
    if (game == nullptr) return;
    dlcLoader_.Start([location = dlcLocation_, home = HomeFor(*game), userdata = layout_.userdata, serial = game->metadata.titleId] {
        DlcLoad load;
        load.location = location;
        try {
            load.dlc = ListDlc(home);
            for (const auto& item : load.dlc) {
                if (item.icon.empty()) continue;
                std::ifstream stream(item.icon, std::ios::binary);
                load.icons[item.icon] = {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
            }
            for (auto& kept : ListKeptDlc(userdata, serial)) {
                if (std::any_of(load.dlc.begin(), load.dlc.end(), [&](const DlcDetails& item) { return item.dlc.label == kept.dlc.label; })) {
                    load.copies.insert(kept.dlc.label);
                    continue;
                }
                if (!kept.icon.empty()) load.icons[kept.package] = std::move(kept.icon);
                load.kept.push_back(std::move(kept));
            }
        } catch (const std::exception& failure) {
            load.error = ReadableText(failure.what());
        }
        return load;
    });
}

void LauncherApp::TakeDlcLoad() {
    if (auto load = dlcLoader_.Take(); load && dlcOpen_) {
        if (load->location == dlcLocation_) {
            ForgetDlcList();
            dlcList_ = std::move(*load);
        } else {
            dlcWanted_ = true;  // another game's window was opened while it read
        }
    }
    StartDlcLoad();
}

void LauncherApp::StartRemoveDlc(const GameEntry& game, const InstalledDlc& dlc) {
    if (session_ || job_.Busy()) return;
    jobSerial_ = game.metadata.titleId;
    jobLocation_ = ToUtf8(game.location);
    const auto name = DlcName(dlc);
    job_.Start(T("Remove DLC: ") + name, false, [home = HomeFor(game), label = dlc.label, name, gameName = game.metadata.name](JobControl&) {
        RemoveDlc(home, label);
        return Fmt(T("{0} is removed from {1}"), {name, gameName});
    });
}

namespace {

float DlcRowHeight(float scale) { return ImGui::GetTextLineHeight() * 3.0f + 24.0f * scale; }

}  // namespace

void LauncherApp::DrawDlcCard(const InstalledDlc& dlc, const std::filesystem::path& picture, const std::string& facts, const std::string& tooltip, const char* buttonLabel, float width) {
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const float pad = 12.0f * s;
    const float icon = ImGui::GetTextLineHeight() * 3.0f;
    const float rowHeight = DlcRowHeight(s);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at, ImVec2(at.x + width, at.y + rowHeight), ImGui::GetColorU32(CardHover), 10.0f * s);

    // The add-on's own picture, else the DLC icon.
    const ImVec2 iconAt(at.x + pad, at.y + pad);
    const ImVec2 iconEnd(iconAt.x + icon, iconAt.y + icon);
    SDL_Texture* texture = nullptr;
    if (const auto found = dlcList_->icons.find(picture); found != dlcList_->icons.end() && !found->second.empty()) {
        texture = icons_->GetSmall(picture, found->second.data(), found->second.size(), static_cast<int>(icon));
    }
    if (texture != nullptr) {
        draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), iconAt, iconEnd, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 6.0f * s);
    } else {
        draw->AddRectFilled(iconAt, iconEnd, ImGui::GetColorU32(WindowColor), 6.0f * s);
        DrawDetailGlyph(draw, DetailGlyph::Dlc, ImVec2(iconAt.x + icon * 0.5f, iconAt.y + icon * 0.5f), icon * 0.22f, ImGui::GetColorU32(Dim));
    }

    // The button on the right, the text in what is left.
    const float button = ImGui::CalcTextSize(buttonLabel).x + style.FramePadding.x * 2;
    const float textLeft = iconEnd.x + pad;
    const float textWidth = std::max(40.0f * s, at.x + width - pad * 2 - button - textLeft);
    std::string line = dlc.label;
    if (!dlc.version.empty()) line += "  \xC2\xB7  v" + dlc.version;
    line += "  \xC2\xB7  " + facts;
    const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
    const float y = at.y + (rowHeight - lineHeight * 2.0f) * 0.5f;
    draw->AddText(ImVec2(textLeft, y), ImGui::GetColorU32(ImGuiCol_Text), Elide(DlcName(dlc), textWidth).c_str());
    draw->AddText(ImVec2(textLeft, y + lineHeight), ImGui::GetColorU32(Dim), Elide(line, textWidth).c_str());
    ImGui::SetCursorScreenPos(ImVec2(textLeft, at.y));
    ImGui::InvisibleButton("text", ImVec2(textWidth, rowHeight));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", (DlcName(dlc) + "\n" + dlc.contentId + "\n" + tooltip).c_str());

    ImGui::SetCursorScreenPos(ImVec2(at.x + width - pad - button, at.y + (rowHeight - ImGui::GetFrameHeight()) * 0.5f));
}

void LauncherApp::DrawDlcRow(const GameEntry& game, const DlcDetails& item, float width, bool blocked) {
    ImGui::PushID(item.dlc.label.c_str());
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const char* removeLabel = T("Remove");
    DrawDlcCard(item.dlc, item.icon, item.hasFiles ? FormatBytes(item.size) : std::string(T("only unlocks, no files")), Fmt(T("Folder {0}"), {item.dlc.folder}), removeLabel, width);
    ImGui::BeginDisabled(blocked);
    ImGui::PushStyleColor(ImGuiCol_Text, Red);
    if (ImGui::Button(removeLabel)) ImGui::OpenPopup("remove?");
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("remove?")) {
        ImGui::TextUnformatted(Fmt(T("Remove {0}?"), {DlcName(item.dlc)}).c_str());
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
        ImGui::TextColored(Dim, "%s", dlcList_->copies.count(item.dlc.label) != 0
                                          ? T("Its files are deleted. The launcher has kept its package, so you can install it again from this window. The game and its saves stay as they are.")
                                          : T("Its files are deleted. To have it back, install its package again. The game and its saves stay as they are."));
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, Fade(Red, 0.75f));
        ImGui::BeginDisabled(blocked);
        if (ImGui::Button(removeLabel)) {
            StartRemoveDlc(game, item.dlc);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button(T("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + DlcRowHeight(scale_) + 8.0f * scale_));
    ImGui::Dummy(ImVec2(width, 0));
    ImGui::PopID();
}

void LauncherApp::DrawKeptDlcRow(const KeptDlc& kept, float width, bool blocked) {
    ImGui::PushID(("kept " + kept.dlc.label).c_str());
    const ImVec2 at = ImGui::GetCursorScreenPos();
    DrawDlcCard(kept.dlc, kept.package, Fmt(T("package kept, {0}"), {FormatBytes(kept.size)}), ToUtf8(kept.package), T("Install..."), width);
    ImGui::BeginDisabled(blocked);
    if (ImGui::Button(T("Install..."))) packagePick_ = ToUtf8(kept.package);  // read and shown like a picked one
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + DlcRowHeight(scale_) + 8.0f * scale_));
    ImGui::Dummy(ImVec2(width, 0));
    ImGui::PopID();
}

void LauncherApp::DrawDlc() {
    if (openDlc_) {
        ImGui::OpenPopup("DLC");
        openDlc_ = false;
    }
    if (!dlcOpen_) return;
    FollowWindow(0.72f, 0.86f);
    const bool open = BeginDialog("DLC");
    const auto* game = DlcWindowGame();
    if (!open || game == nullptr) {  // closed, or its game went away
        if (open) {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        dlcOpen_ = false;
        ForgetDlcList();
        return;
    }
    const auto& style = ImGui::GetStyle();
    std::string note = T("Reading the DLC...");
    if (dlcList_) {
        std::uint64_t size = 0;
        for (const auto& item : dlcList_->dlc) size += item.size;
        note = Fmt(T("{0} installed"), {std::to_string(dlcList_->dlc.size())});
        if (size > 0) note += "  \xC2\xB7  " + FormatBytes(size);
    }
    bool close = DialogHeader((T("DLC: ") + game->metadata.name).c_str(), note.c_str());

    const bool blocked = session_ != nullptr || job_.Busy() || Picker().IsOpen();
    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    const float footer = buttonHeight + style.ItemSpacing.y * 3 + ImGui::GetTextLineHeightWithSpacing();
    BeginPadBody("dlc-body", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    const float width = ImGui::GetContentRegionAvail().x - style.ScrollbarSize * 0.5f;
    if (dlcList_ && !dlcList_->error.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(Red, "%s", dlcList_->error.c_str());
        ImGui::PopTextWrapPos();
    } else if (dlcList_ && dlcList_->dlc.empty() && dlcList_->kept.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(Dim, "%s", T("No DLC installed for this game. Install one from its package (.pkg)."));
        ImGui::PopTextWrapPos();
    } else if (dlcList_) {
        for (const auto& item : dlcList_->dlc) DrawDlcRow(*game, item, width, blocked);
        if (!dlcList_->kept.empty()) {
            ImGui::TextColored(Dim, "%s", T("Not installed"));
            for (const auto& kept : dlcList_->kept) DrawKeptDlcRow(kept, width, blocked || game->home.empty() || packageReader_.Running());
        }
    }
    EndPadBody();

    // What stops the buttons, else where the DLC is.
    const auto home = HomeFor(*game);
    if (session_ != nullptr) ImGui::TextColored(Amber, "%s", T("A game is running: these wait until it closes."));
    else if (job_.Busy()) ImGui::TextColored(Dim, "%s", (job_.Title() + "...").c_str());
    else if (game->home.empty()) ImGui::TextColored(Amber, "%s", T("Install the game with AnyPS5 first, then its DLC."));
    else ImGui::TextColored(Dim, "%s", Elide(ToUtf8(home), ImGui::GetContentRegionAvail().x).c_str());
    ImGui::Spacing();
    ImGui::BeginDisabled(blocked || game->home.empty() || packageReader_.Running());
    if (PrimaryButton(T("Install DLC..."), ImVec2(0, buttonHeight))) Picker().OpenFile(window_, &packagePick_, T("PS4 or PS5 package"), "pkg");
    ImGui::EndDisabled();
    ImGui::SameLine();
    std::error_code error;
    ImGui::BeginDisabled(!std::filesystem::is_directory(home, error));
    if (ImGui::Button(T("Open folder"), ImVec2(0, buttonHeight))) OpenFolder(home);
    ImGui::EndDisabled();

    DrawPackageDialog();  // over this window
    if (close) {
        dlcOpen_ = false;
        ForgetDlcList();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace app
