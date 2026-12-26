// The saves window: a game's saves one by one (copy to another profile, export,
// import, delete) and its backups; and the list of every game's saves in Settings > Saves.

#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

namespace {

// A file name made from a save's title: characters Windows refuses become spaces.
std::string FileNamePart(std::string text) {
    for (auto& c : text) {
        if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 32) c = ' ';
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '.')) text.pop_back();
    return text;
}

std::vector<std::uint8_t> ReadBytes(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

}

std::string LauncherApp::SaveLabel(const SaveSlot& slot) {
    if (!slot.title.empty()) return slot.title;
    return slot.kind == SaveSlot::Kind::Memory ? Fmt(T("Memory save {0}"), {slot.name}) : slot.name;
}

std::string LauncherApp::GameNameOf(const std::string& serial) const {
    for (const auto& game : result_.games) {
        if (game.metadata.titleId == serial) return game.metadata.name;
    }
    return serial;
}

void LauncherApp::OpenSaves(const std::string& serial, const std::string& name) {
    savesSerial_ = serial;
    savesName_ = name;
    savesTab_ = 0;
    savesList_.reset();
    RefreshSaves();
    openSaves_ = true;
}

void LauncherApp::RefreshSaves() {
    savesWanted_ = true;
    StartSavesLoad();
}

void LauncherApp::StartSavesLoad() {
    if (!savesWanted_ || savesSerial_.empty() || savesLoader_.Running()) return;
    savesWanted_ = false;
    savesLoader_.Start([layout = layout_, serial = savesSerial_] {
        SavesLoad load;
        load.serial = serial;
        load.profile = layout.profile;
        try {
            load.slots = ListSaveSlots(layout, serial);
            load.backups = ListSaveBackups(layout, serial);
            for (const auto& slot : load.slots) {
                if (!slot.icon.empty()) load.icons[slot.icon] = ReadBytes(slot.icon);
            }
        } catch (const std::exception& failure) {
            load.error = ReadableText(failure.what());
        }
        return load;
    });
}

void LauncherApp::TakeSavesLoads() {
    if (auto load = savesLoader_.Take()) {
        if (load->serial == savesSerial_ && load->profile == layout_.profile) {
            if (savesList_) {
                for (const auto& slot : savesList_->slots) {
                    if (!slot.icon.empty()) icons_->Forget(slot.icon);
                }
            }
            savesList_ = std::move(*load);
        } else {
            savesWanted_ = true;  // the profile changed while it read
        }
    }
    StartSavesLoad();
    if (auto load = savedGamesLoader_.Take()) savedGames_ = std::move(*load);
    if (!saveExportPick_.empty() && !Picker().IsOpen()) {
        if (saveExporting_) StartExportSave(*saveExporting_, FromUtf8(saveExportPick_));
        saveExportPick_.clear();
        saveExporting_.reset();
    }
    if (!saveImportPick_.empty() && !Picker().IsOpen()) {
        StartImportSave(FromUtf8(saveImportPick_));
        saveImportPick_.clear();
    }
}

void LauncherApp::StartDeleteSave(const SaveSlot& slot) {
    if (session_ || job_.Busy()) return;
    const auto layout = layout_;
    const auto serial = savesSerial_;
    const auto syncRoot = FromUtf8(settings_.syncFolder);
    job_.Start(T("Delete save: ") + serial, false, [layout, serial, slot, syncRoot](JobControl& control) {
        // So the next sync knows the save was deleted here, and doesn't take it for one only the sync folder has.
        try {
            if (!syncRoot.empty()) RememberSync(layout, serial, syncRoot);
        } catch (const std::exception&) {
            // A sync folder that can't be read now doesn't stop the save from being deleted here.
        }
        const auto kept = DeleteSaveSlot(layout, serial, slot, control);
        return Fmt(T("Deleted {0}; to put it back, restore {1} under Backups"), {SaveLabel(slot), ToUtf8(kept.filename())});
    });
}

void LauncherApp::StartCopySave(const SaveSlot& slot, const std::string& profile) {
    if (session_ || job_.Busy()) return;
    const auto layout = layout_;
    const auto serial = savesSerial_;
    job_.Start(T("Copy save: ") + serial, false, [layout, serial, slot, profile](JobControl& control) {
        const auto kept = CopySaveSlot(layout, serial, slot, profile, control);
        return Fmt(T("Copied {0} to profile {1}"), {SaveLabel(slot), profile}) +
               (kept ? Fmt(T("; the save it had is kept in {0}"), {ToUtf8(kept->filename())}) : std::string());
    });
}

void LauncherApp::StartExportSave(const SaveSlot& slot, const std::filesystem::path& target) {
    if (job_.Busy()) return;
    const auto layout = layout_;
    const auto serial = savesSerial_;
    job_.Start(T("Export save: ") + serial, false, [layout, serial, slot, target](JobControl& control) {
        ExportSaveSlot(layout, serial, slot, target, control);
        return Fmt(T("{0} is in {1}"), {SaveLabel(slot), ToUtf8(target)});
    });
}

void LauncherApp::StartImportSave(const std::filesystem::path& zip) {
    if (session_ || job_.Busy()) return;
    const auto layout = layout_;
    const auto serial = savesSerial_;
    job_.Start(T("Import save: ") + serial, false, [layout, serial, zip](JobControl& control) {
        const auto kept = ImportSaveSlot(layout, serial, zip, control);
        return Fmt(T("Imported {0}"), {ToUtf8(zip.filename())}) + (kept ? Fmt(T("; the saves you had are kept in {0}"), {ToUtf8(kept->filename())}) : std::string());
    });
}

void LauncherApp::DrawSaveRow(const SaveSlot& slot, float width, bool blocked) {
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    ImGui::PushID(slot.name.c_str());
    const float pad = 12.0f * s;
    // Save pictures are wide (PS4 and PS5 ones are 228x128), so the box is 16:9 and a
    // picture of any other shape is fitted inside it with its own shape kept.
    const float icon = ImGui::GetTextLineHeight() * 3.0f;
    const float iconWidth = icon * 16.0f / 9.0f;
    const float rowHeight = icon + pad * 2;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at, ImVec2(at.x + width, at.y + rowHeight), ImGui::GetColorU32(CardHover), 10.0f * s);

    // The save's own picture when the game gave one, else the save icon.
    const ImVec2 iconAt(at.x + pad, at.y + pad);
    SDL_Texture* texture = nullptr;
    if (!slot.icon.empty() && savesList_) {
        if (const auto found = savesList_->icons.find(slot.icon); found != savesList_->icons.end() && !found->second.empty()) {
            texture = icons_->GetSmall(slot.icon, found->second.data(), found->second.size(), static_cast<int>(iconWidth));
        }
    }
    float pictureWidth = 0.0f;
    float pictureHeight = 0.0f;
    if (texture != nullptr && SDL_GetTextureSize(texture, &pictureWidth, &pictureHeight) && pictureWidth > 0.0f && pictureHeight > 0.0f) {
        const float fit = std::min(iconWidth / pictureWidth, icon / pictureHeight);
        const ImVec2 size(pictureWidth * fit, pictureHeight * fit);
        const ImVec2 from(iconAt.x + (iconWidth - size.x) * 0.5f, iconAt.y + (icon - size.y) * 0.5f);
        draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), from, ImVec2(from.x + size.x, from.y + size.y), ImVec2(0, 0), ImVec2(1, 1),
                              IM_COL32_WHITE, 6.0f * s);
    } else {
        draw->AddRectFilled(iconAt, ImVec2(iconAt.x + iconWidth, iconAt.y + icon), ImGui::GetColorU32(WindowColor), 6.0f * s);
        DrawDetailGlyph(draw, DetailGlyph::Save, ImVec2(iconAt.x + iconWidth * 0.5f, iconAt.y + icon * 0.5f), icon * 0.22f, ImGui::GetColorU32(Dim));
    }

    // The buttons on the right, the text in what is left.
    const char* copyLabel = T("Copy to...");
    const char* exportLabel = T("Export...");
    const char* deleteLabel = T("Delete");
    const float buttons = ImGui::CalcTextSize(copyLabel).x + ImGui::CalcTextSize(exportLabel).x + ImGui::CalcTextSize(deleteLabel).x + style.FramePadding.x * 6 +
                          style.ItemSpacing.x * 2;
    const float textLeft = iconAt.x + iconWidth + pad;
    const float textWidth = std::max(40.0f * s, at.x + width - pad * 2 - buttons - textLeft);
    std::string line = slot.subTitle;
    std::string facts = (slot.savedAt > 0 ? LocalDate(slot.savedAt) + "  \xC2\xB7  " : std::string()) + FormatBytes(slot.size);
    if (slot.gameBackup) facts += std::string("  \xC2\xB7  ") + T("the game keeps a backup");
    const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
    const int lines = 1 + (line.empty() ? 0 : 1) + 1;
    float y = at.y + (rowHeight - lineHeight * static_cast<float>(lines)) * 0.5f;
    draw->AddText(ImVec2(textLeft, y), ImGui::GetColorU32(ImGuiCol_Text), Elide(SaveLabel(slot), textWidth).c_str());
    y += lineHeight;
    if (!line.empty()) {
        draw->AddText(ImVec2(textLeft, y), ImGui::GetColorU32(ImGuiCol_Text), Elide(line, textWidth).c_str());
        y += lineHeight;
    }
    draw->AddText(ImVec2(textLeft, y), ImGui::GetColorU32(Dim), Elide(facts, textWidth).c_str());
    // The whole text (the detail too) when the pointer rests on it.
    ImGui::SetCursorScreenPos(ImVec2(textLeft, at.y));
    ImGui::InvisibleButton("text", ImVec2(textWidth, rowHeight));
    if (ImGui::IsItemHovered()) {
        std::string tip = SaveLabel(slot);
        if (!slot.subTitle.empty()) tip += "\n" + slot.subTitle;
        if (!slot.detail.empty()) tip += "\n" + slot.detail;
        tip += "\n" + Fmt(T("Folder {0}, {1} files"), {slot.name, std::to_string(slot.files)});
        ImGui::SetTooltip("%s", tip.c_str());
    }

    ImGui::SetCursorScreenPos(ImVec2(at.x + width - pad - buttons, at.y + (rowHeight - ImGui::GetFrameHeight()) * 0.5f));
    std::vector<std::string> others;
    for (const auto& profile : profiles_) {
        if (profile != layout_.profile) others.push_back(profile);
    }
    ImGui::BeginDisabled(blocked || others.empty());
    if (ImGui::Button(copyLabel)) ImGui::OpenPopup("copy-to");
    ImGui::EndDisabled();
    if (others.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", T("There is no other profile. Make one with the profile menu at the top right."));
    if (ImGui::BeginPopup("copy-to")) {
        ImGui::TextColored(Dim, "%s", T("Copy this save to profile:"));
        for (const auto& profile : others) {
            if (ImGui::Selectable(profile.c_str())) StartCopySave(slot, profile);
        }
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 22.0f);
        ImGui::TextColored(Dim, "%s", T("A save of the same name there is kept in that profile's backups first."));
        ImGui::PopTextWrapPos();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(job_.Busy() || Picker().IsOpen());
    if (ImGui::Button(exportLabel)) {
        saveExporting_ = slot;
        saveExportPick_ = FileNamePart(savesName_ + " - " + SaveLabel(slot)) + ".zip";
        Picker().SaveFile(window_, &saveExportPick_, T("Zip archive"), "zip");
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(blocked);
    ImGui::PushStyleColor(ImGuiCol_Text, Red);
    if (ImGui::Button(deleteLabel)) ImGui::OpenPopup("delete?");
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("delete?")) {
        ImGui::Text(T("Delete %s?"), SaveLabel(slot).c_str());
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
        ImGui::TextColored(Dim, "%s", T("All of this game's saves and trophies are zipped into its backups first, so you can put it back from Backups."));
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, Fade(Red, 0.75f));
        if (ImGui::Button(T("Delete"))) {
            StartDeleteSave(slot);
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button(T("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + rowHeight + 8.0f * s));
    ImGui::Dummy(ImVec2(width, 0));
    ImGui::PopID();
}

void LauncherApp::DrawSaves() {
    if (openSaves_) {
        ImGui::OpenPopup("Saves");
        openSaves_ = false;
    }
    FollowWindow(0.72f, 0.86f);
    if (!BeginDialog("Saves")) {
        savesInSettings_ = false;
        return;
    }
    const auto& style = ImGui::GetStyle();
    const bool ready = savesList_.has_value();
    const std::string title = T("Saves: ") + savesName_;
    std::string note;
    if (!ready) {
        note = T("Reading the saves...");
    } else {
        std::uint64_t size = 0;
        std::int64_t newest = 0;
        for (const auto& slot : savesList_->slots) {
            size += slot.size;
            newest = std::max(newest, slot.savedAt);
        }
        const auto count = savesList_->slots.size();
        note = Fmt(T("Profile {0}"), {layout_.profile}) + "  \xC2\xB7  " +
               (count == 1 ? std::string(T("1 save")) : Fmt(T("{0} saves"), {std::to_string(count)})) + "  \xC2\xB7  " + FormatBytes(size);
        if (newest > 0) note += "  \xC2\xB7  " + Fmt(T("last saved {0}"), {LocalDate(newest)});
    }
    bool close = DialogHeader(title.c_str(), note.c_str());

    // "###": the same buttons once the counts are in, so the pad's place on them stays.
    const std::string savesLabel = (ready ? Fmt(T("Saves ({0})"), {std::to_string(savesList_->slots.size())}) : std::string(T("Saves"))) + "###saves";
    const std::string backupsLabel = (ready ? Fmt(T("Backups ({0})"), {std::to_string(savesList_->backups.size())}) : std::string(T("Backups"))) + "###backups";
    const char* tabs[] = {savesLabel.c_str(), backupsLabel.c_str()};
    Segmented("saves-tab", tabs, 2, savesTab_);
    ImGui::Spacing();

    const bool blocked = session_ != nullptr || job_.Busy() || Picker().IsOpen();
    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    const float footer = buttonHeight + style.ItemSpacing.y * 3 + ImGui::GetTextLineHeightWithSpacing();
    BeginPadBody("saves-body", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    const float width = ImGui::GetContentRegionAvail().x - style.ScrollbarSize * 0.5f;
    if (!ready) {
        ImGui::TextColored(Dim, "%s", T("Reading the saves..."));
    } else if (!savesList_->error.empty()) {
        ImGui::TextColored(Red, "%s", savesList_->error.c_str());
    } else if (savesTab_ == 0) {
        if (savesList_->slots.empty()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(Dim, "%s", T("No saves of this game in this profile yet. They show here once the game has saved, or after you import one."));
            ImGui::PopTextWrapPos();
        }
        for (const auto& slot : savesList_->slots) DrawSaveRow(slot, width, blocked);
    } else {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(Dim, "%s", T("Zips of all of this game's saves and trophies: made by Back up now, and before anything here replaces or deletes a save. Restoring one keeps what there is now in a new backup first."));
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (savesList_->backups.empty()) ImGui::TextColored(Dim, "%s", T("No backups yet."));
        for (const auto& backup : savesList_->backups) {
            ImGui::PushID(ToUtf8(backup.file).c_str());
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(backup.created.c_str());
            ImGui::SameLine();
            ImGui::TextColored(Dim, "%s", FormatBytes(backup.size).c_str());
            const auto stem = ToUtf8(backup.file.stem());
            if (stem.find("-before-sync") != std::string::npos) {
                ImGui::SameLine();
                ImGui::TextColored(Dim, "%s", T("before a sync"));
            } else if (stem.find("-sync-folder") != std::string::npos) {
                ImGui::SameLine();
                ImGui::TextColored(Dim, "%s", T("from the sync folder"));
            }
            ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(T("Restore")).x - style.FramePadding.x * 2);
            ImGui::BeginDisabled(blocked);
            if (ImGui::SmallButton(T("Restore"))) ImGui::OpenPopup("restore?");
            ImGui::EndDisabled();
            if (ImGui::BeginPopup("restore?")) {
                ImGui::Text(T("Put the saves and trophies of %s back?"), backup.created.c_str());
                ImGui::TextColored(Dim, "%s", T("What the profile has now is backed up first."));
                if (PrimaryButton(T("Restore"))) {
                    StartRestoreSaves(savesSerial_, backup.file);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button(T("Cancel"))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
    }
    EndPadBody();

    // What stops the buttons, else where the saves are.
    if (session_ != nullptr) ImGui::TextColored(Amber, "%s", T("While a game runs its saves are with it: these wait until it closes."));
    else if (job_.Busy()) ImGui::TextColored(Dim, "%s", (job_.Title() + "...").c_str());
    else ImGui::TextColored(Dim, "%s", Elide(ToUtf8(savesTab_ == 0 ? layout_.Saves(savesSerial_) : SaveBackupFolder(layout_, savesSerial_)), ImGui::GetContentRegionAvail().x).c_str());
    ImGui::Spacing();
    ImGui::BeginDisabled(blocked || (ready && savesList_->slots.empty() && !HasSaves(layout_, savesSerial_)));
    if (PrimaryButton(T("Back up now"), ImVec2(0, buttonHeight))) StartBackUpSaves(savesSerial_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(blocked);
    if (ImGui::Button(T("Import a save..."), ImVec2(0, buttonHeight))) Picker().OpenFile(window_, &saveImportPick_, T("Zip archive"), "zip");
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", T("A save of this game exported with Export..., from this PC or another"));
    ImGui::SameLine();
    if (ImGui::Button(savesTab_ == 0 ? T("Open saves folder") : T("Open backups folder"), ImVec2(0, buttonHeight))) {
        const auto folder = savesTab_ == 0 ? layout_.Saves(savesSerial_) : SaveBackupFolder(layout_, savesSerial_);
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        OpenFolder(folder);
    }
    ImGui::SameLine();
    if (ImGui::Button(T("Refresh"), ImVec2(0, buttonHeight))) RefreshSaves();

    if (close) {
        if (savesList_) {
            for (const auto& slot : savesList_->slots) {
                if (!slot.icon.empty()) icons_->Forget(slot.icon);
            }
        }
        savesList_.reset();
        savesSerial_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void LauncherApp::DrawSavedGamesCard() {
    if (!savedGames_ && !savedGamesLoader_.Running()) {
        savedGamesLoader_.Start([layout = layout_] {
            SavedGamesLoad load;
            load.profile = layout.profile;
            try {
                load.games = ListSavedGames(layout);
            } catch (const std::exception&) {
            }
            return load;
        });
    }
    if (savedGames_ && savedGames_->profile != layout_.profile) savedGames_.reset();
    CardBlock("saved-games", [&](float inner) {
        const auto& style = ImGui::GetStyle();
        if (!savedGames_) {
            ImGui::TextColored(Dim, "%s", T("Counting..."));
            return;
        }
        if (savedGames_->games.empty()) {
            ImGui::TextColored(Dim, "%s", T("This profile has no saves yet"));
            return;
        }
        std::uint64_t size = 0;
        for (const auto& game : savedGames_->games) size += game.size;
        const auto count = savedGames_->games.size();
        ImGui::TextUnformatted(((count == 1 ? std::string(T("1 game")) : Fmt(T("{0} games"), {std::to_string(count)})) + "  \xC2\xB7  " + FormatBytes(size)).c_str());
        ImGui::TextColored(Dim, "%s", T("Open a game to see its saves one by one: copy one to another profile, export it, import one, delete one, or put a backup back."));
        ImGui::Spacing();
        const char* openLabel = T("Open");
        const float button = ImGui::CalcTextSize(openLabel).x + style.FramePadding.x * 2;
        for (const auto& game : savedGames_->games) {
            ImGui::PushID(game.serial.c_str());
            ImGui::Separator();
            const auto name = GameNameOf(game.serial);
            std::string facts = (game.saves == 1 ? std::string(T("1 save")) : Fmt(T("{0} saves"), {std::to_string(game.saves)})) + "  \xC2\xB7  " + FormatBytes(game.size);
            if (game.savedAt > 0) facts += "  \xC2\xB7  " + LocalDate(game.savedAt);
            const std::string backups = game.backups == 0 ? std::string(T("no backups")) : game.backups == 1 ? std::string(T("1 backup")) : Fmt(T("{0} backups"), {std::to_string(game.backups)});
            facts += "  \xC2\xB7  ";
            ImGui::AlignTextToFramePadding();
            const float left = ImGui::GetCursorScreenPos().x;
            const float textWidth = inner - button - style.ItemSpacing.x * 2;
            const auto shownName = Elide(name, textWidth * 0.4f);
            ImGui::TextUnformatted(shownName.c_str());
            ImGui::SameLine();
            const float factsWidth = std::max(20.0f * scale_, textWidth - ImGui::CalcTextSize(shownName.c_str()).x - ImGui::CalcTextSize(backups.c_str()).x - style.ItemSpacing.x);
            ImGui::TextColored(Dim, "%s", Elide(facts, factsWidth).c_str());
            ImGui::SameLine(0, 0);
            ImGui::TextColored(game.backups == 0 ? Amber : Dim, "%s", backups.c_str());
            if (game.backups == 0 && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Never backed up: Back up now in its saves window, or Back up to a zip below"));
            ImGui::SameLine();
            ImGui::SetCursorScreenPos(ImVec2(left + inner - button, ImGui::GetCursorScreenPos().y));
            if (ImGui::Button(openLabel)) {
                OpenSaves(game.serial, name);
                savesInSettings_ = true;
            }
            ImGui::PopID();
        }
    });
}

}  // namespace app
