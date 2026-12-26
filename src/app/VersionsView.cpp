// The AnyPS5 versions dialog: installed versions, releases and downloads.

#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

std::string LauncherApp::CurrentVersionLabel() const {
    if (const auto* entry = FindVersion(versions_, settings_.anyps5Version)) return entry->Label();
    if (settings_.anyps5Folder.empty()) return "none";
    const auto leaf = ToUtf8(FromUtf8(settings_.anyps5Folder).filename());
    return leaf.empty() ? std::string(T("your own build")) : leaf;
}

void LauncherApp::SelectVersion(const std::string& id) {
    const auto* entry = FindVersion(versions_, id);
    if (entry == nullptr || session_) return;
    settings_.anyps5Version = id;
    settings_.anyps5Folder = ToUtf8(entry->folder);
    try {
        SaveSettings(settingsFile_, settings_);
    } catch (const std::exception& failure) {
        message_ = Message{Red, T("Settings"), failure.what()};
    }
    missingAsked_ = true;
    ApplySettings();
    message_ = Message{Green, T("AnyPS5 ") + entry->Label(), T("Installed games converted with another version show \"Reinstall\".")};
}

void LauncherApp::OpenVersions() {
    versionProbes_.clear();
    versionsError_.clear();
    openVersions_ = true;
}

void LauncherApp::LoadReleases(const std::string& repository, bool downloadNewest) {
    if (releasesLoader_.Running()) return;
    latestWanted_ = downloadNewest;
    releasesLoader_.Start([repository] {
        ReleaseList list;
        list.repository = repository;
        try {
            list.releases = ParseReleases(HttpGetText(ReleasesUrl(repository)));
        } catch (const std::exception& failure) {
            list.error = failure.what();
        }
        return list;
    });
}

void LauncherApp::StartDownload(const std::string& repository, const Release& release) {
    if (job_.Busy()) return;
    downloaded_ = std::make_shared<std::optional<VersionEntry>>();
    auto result = downloaded_;
    const auto root = versionsRoot_;
    job_.Start(T("Download AnyPS5 ") + release.tag + (repository == OfficialRepository ? "" : " (" + repository + ")"), true,
               [root, repository, release, result](JobControl& control) {
                   *result = DownloadRelease(root, repository, release, HttpDownload, RunToFile, control);
                   return T("Downloaded to ") + ToUtf8((*result)->folder) + T(" and selected");
               });
}

const AnyPS5Probe& LauncherApp::ProbeFor(const VersionEntry& entry) {
    const auto key = ToUtf8(entry.folder);
    auto found = versionProbes_.find(key);
    if (found == versionProbes_.end()) found = versionProbes_.emplace(key, ProbeAnyPS5(key)).first;
    return found->second;
}

bool LauncherApp::IsInstalled(const std::string& repository, const std::string& tag) const {
    return FindVersion(versions_, repository + "@" + tag) != nullptr;
}

void LauncherApp::DrawMissingRelinker() {
    if (openMissing_ && !ImGui::IsPopupOpen("Settings")) {
        ImGui::OpenPopup("No AnyPS5 relinker");
        openMissing_ = false;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("No AnyPS5 relinker", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ImGui::TextUnformatted(T("The launcher needs AnyPS5's relinker and runtime to install and play games."));
    if (!settings_.anyps5Folder.empty() && !anyps5_.probe.problem.empty()) ImGui::TextColored(Amber, "%s", anyps5_.probe.problem.c_str());
    ImGui::Spacing();
    ImGui::Text(T("Download the latest release of %s?"), OfficialRepository);
    ImGui::TextColored(Dim, T("The relinker and the runtime libraries of the same release, into %s."), ToUtf8(versionsRoot_).c_str());
    ImGui::Spacing();
    ImGui::BeginDisabled(job_.Busy() || releasesLoader_.Running());
    if (ImGui::Button(T("Download the latest"))) {
        LoadReleases(OfficialRepository, true);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(T("Choose a version..."))) {
        ImGui::CloseCurrentPopup();
        OpenVersions();
    }
    ImGui::SameLine();
    if (ImGui::Button(T("Not now")) || BackPressed()) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void LauncherApp::DrawVersionCard(const VersionEntry& entry, bool busy, std::string& remove) {
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const bool selected = entry.id == settings_.anyps5Version;
    const auto& probe = ProbeFor(entry);
    const float pad = 14.0f * s;
    const float icon = 40.0f * s;
    const float width = ImGui::GetContentRegionAvail().x;
    const float nameHeight = ImGui::GetFontSize() * 1.1f;
    const float textHeight = nameHeight + style.ItemSpacing.y + ImGui::GetTextLineHeight();
    const float height = pad * 2.0f + std::max({icon, textHeight, ImGui::GetFrameHeight()});
    const ImVec2 at = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    ImGui::PushID(entry.id.c_str());

    // The card, outlined in the accent colour when it's the one in use.
    const float rounding = 12.0f * s;
    draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(CardHover), rounding);
    if (selected) {
        draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(Fade(Accent, 0.08f)), rounding);
        draw->AddRect(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(Fade(Accent, 0.75f)), rounding, 0, 1.5f * s);
    }

    // The icon: a box with an arrow for a release, a folder for a build of yours.
    const ImVec2 c(at.x + pad + icon * 0.5f, at.y + height * 0.5f);
    const ImVec4 tone = selected ? Accent : entry.Local() ? Amber : Green;
    draw->AddCircleFilled(c, icon * 0.5f, ImGui::GetColorU32(Fade(tone, 0.16f)));
    const ImU32 ink = ImGui::GetColorU32(tone);
    const float u = icon * 0.24f;
    const float line = 1.6f * s;
    if (entry.Local()) {
        draw->AddRect(ImVec2(c.x - u, c.y - u * 0.55f), ImVec2(c.x + u, c.y + u * 0.8f), ink, 2.0f * s, 0, line);
        draw->AddLine(ImVec2(c.x - u, c.y - u * 0.55f), ImVec2(c.x - u * 0.85f, c.y - u * 0.9f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.85f, c.y - u * 0.9f), ImVec2(c.x - u * 0.15f, c.y - u * 0.9f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.15f, c.y - u * 0.9f), ImVec2(c.x, c.y - u * 0.55f), ink, line);
    } else {
        draw->AddLine(ImVec2(c.x, c.y - u), ImVec2(c.x, c.y + u * 0.35f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.5f, c.y - u * 0.15f), ImVec2(c.x, c.y + u * 0.35f), ink, line);
        draw->AddLine(ImVec2(c.x + u * 0.5f, c.y - u * 0.15f), ImVec2(c.x, c.y + u * 0.35f), ink, line);
        draw->AddLine(ImVec2(c.x - u, c.y + u * 0.85f), ImVec2(c.x + u, c.y + u * 0.85f), ink, line);
    }

    // On the right: Use (or "In use"), and a menu with the rest.
    const float more = ImGui::GetFrameHeight();
    const float use = ImGui::GetFontSize() * 5.0f;
    const float actions = use + style.ItemSpacing.x + more;
    const float buttonY = at.y + (height - ImGui::GetFrameHeight()) * 0.5f;

    // The name and a line under it.
    const float textX = at.x + pad + icon + 12.0f * s;
    const float textWidth = at.x + width - pad - actions - style.ItemSpacing.x * 2.0f - textX;
    ImGui::SetCursorScreenPos(ImVec2(textX, at.y + (height - textHeight) * 0.5f));
    ImGui::BeginGroup();
    if (entry.Local() && renamingVersion_ == entry.id) {
        // Naming it in place: Enter or clicking away keeps the name, Esc drops it.
        ImGui::SetNextItemWidth(std::min(textWidth, ImGui::GetFontSize() * 16.0f));
        if (renameFocus_) {
            ImGui::SetKeyboardFocusHere();
            renameFocus_ = false;
        }
        const bool entered = ImGui::InputTextWithHint("##name", T("A name for this build"), &renameText_, ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            renamingVersion_.clear();
        } else if (entered || ImGui::IsItemDeactivated()) {
            try {
                RenameVersion(versions_, entry.id, renameText_);
                SaveVersions(versionsRoot_, versions_);
            } catch (const std::exception& failure) {
                versionsError_ = failure.what();
            }
            renamingVersion_.clear();
        }
    } else {
        ImGui::PushFont(nullptr, style.FontSizeBase * 1.1f);
        ImGui::TextUnformatted(Elide(entry.Label(), textWidth).c_str());
        ImGui::PopFont();
        if (entry.Local() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ToUtf8(entry.folder).c_str());
    }
    // A dot and the state, then where it comes from.
    {
        const ImVec4 state = probe.runtime ? Green : Amber;
        const ImVec2 dot = ImGui::GetCursorScreenPos();
        const float r = 3.5f * s;
        draw->AddCircleFilled(ImVec2(dot.x + r, dot.y + ImGui::GetTextLineHeight() * 0.5f), r, ImGui::GetColorU32(state));
        ImGui::Dummy(ImVec2(r * 2.0f + 2.0f * s, ImGui::GetTextLineHeight()));
        ImGui::SameLine(0.0f, 4.0f * s);
        ImGui::TextColored(state, "%s", probe.runtime ? T("Ready") : T("Not usable"));
        if (ImGui::IsItemHovered()) {
            if (probe.runtime) {
                ImGui::SetTooltip(T("%s, %zu runtime libraries%s"), probe.runtime->layout.c_str(), probe.runtime->libraries.size(),
                                  selected && !anyps5_.version.empty() ? (T("\nrelinker ") + anyps5_.version).c_str() : "");
            } else {
                ImGui::SetTooltip("%s", probe.problem.c_str());
            }
        }
        ImGui::SameLine(0.0f, 6.0f * s);
        const std::string from = entry.Local() ? T("Your own build  \xC2\xB7  ") + ToUtf8(entry.folder) : entry.repository;
        ImGui::TextColored(Dim, T("\xC2\xB7  %s"), Elide(from, std::max(0.0f, at.x + width - pad - actions - style.ItemSpacing.x * 2.0f - ImGui::GetCursorScreenPos().x)).c_str());
    }
    ImGui::EndGroup();

    ImGui::SetCursorScreenPos(ImVec2(at.x + width - pad - actions, buttonY));
    if (selected) {
        // "In use", centred where Use would be.
        const ImVec2 text = ImGui::CalcTextSize(T("In use"));
        const float pillWidth = text.x + 16.0f * s;
        ImGui::SetCursorScreenPos(ImVec2(at.x + width - pad - more - style.ItemSpacing.x - pillWidth, at.y + (height - text.y - 4.0f * s) * 0.5f));
        Pill(T("In use"), Accent);
    } else if (probe.runtime) {
        ImGui::BeginDisabled(busy);
        if (PrimaryButton(T("Use"), ImVec2(use, 0))) SelectVersion(entry.id);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", busy ? T("Wait for the game or the job to end") : T("Games installed from now on are relinked with this one"));
    }
    ImGui::SetCursorScreenPos(ImVec2(at.x + width - pad - more, buttonY));
    if (ImGui::Button("##more", ImVec2(more, more))) ImGui::OpenPopup("version-menu");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("More"));
    {
        // Three dots on the menu button.
        const ImVec2 b = ImGui::GetItemRectMin();
        const ImU32 dots = ImGui::GetColorU32(ImGuiCol_Text);
        for (int i = -1; i <= 1; ++i) draw->AddCircleFilled(ImVec2(b.x + more * 0.5f + static_cast<float>(i) * 5.0f * s, b.y + more * 0.5f), 1.8f * s, dots);
    }
    if (ImGui::BeginPopup("version-menu")) {
        if (entry.Local()) {
            if (ImGui::MenuItem(T("Rename"), nullptr, false, renamingVersion_.empty())) {
                renamingVersion_ = entry.id;
                renameText_ = entry.name.empty() ? entry.Label() : entry.name;
                renameFocus_ = true;
            }
        }
        if (ImGui::MenuItem(T("Open folder"))) OpenFolder(entry.folder);
        if (!entry.Local() && ImGui::MenuItem(T("Release page"))) {
            SDL_OpenURL(("https://github.com/" + entry.repository + "/releases/tag/" + entry.tag).c_str());
        }
        ImGui::Separator();
        if (ImGui::MenuItem(entry.Local() ? T("Forget") : T("Delete"), nullptr, false, !busy && !selected)) remove = entry.id;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", selected ? T("Use another version first") : entry.Local() ? T("Takes it off the list; the folder stays") : T("Deletes the downloaded folder"));
        }
        ImGui::EndPopup();
    }

    ImGui::PopID();
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + height));
    ImGui::Dummy(ImVec2(width, 8.0f * s));
}

void LauncherApp::DrawReleaseList(float inner, bool busy) {
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const float row = ImGui::GetFrameHeight() + 12.0f * s;
    const float shown = std::min(ImGui::GetFontSize() * 16.0f, row * static_cast<float>(releases_->releases.size()));
    BeginPadBody("releases", ImVec2(inner, shown), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    const auto newest = NewestRelease(releases_->releases);
    const float action = ImGui::CalcTextSize(T("Download  \xC2\xB7  999.9 MiB")).x + style.FramePadding.x * 2.0f + 8.0f * s;
    for (const auto& release : releases_->releases) {
        ImGui::PushID(release.tag.c_str());
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        auto* draw = ImGui::GetWindowDrawList();
        // A row lights up under the mouse.
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##row", ImVec2(width, row - 4.0f * s));
        if (ImGui::IsItemHovered()) draw->AddRectFilled(at, ImVec2(at.x + width, at.y + row - 4.0f * s), ImGui::GetColorU32(Fade(WindowColor, 0.7f)), 8.0f * s);
        const float y = at.y + (row - 4.0f * s - ImGui::GetFrameHeight()) * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(at.x + 10.0f * s, y));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(release.tag.c_str());
        if (newest && newest->tag == release.tag) {
            ImGui::SameLine();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + style.FramePadding.y - 2.0f * s);
            Pill(T("Latest"), Green);
        }
        if (release.prerelease) {
            ImGui::SameLine();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + style.FramePadding.y - 2.0f * s);
            Pill(T("Pre-release"), Amber);
        }
        ImGui::SetCursorScreenPos(ImVec2(at.x + width - action - ImGui::GetFontSize() * 6.5f, y));
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(Dim, "%s", release.publishedAt.substr(0, 10).c_str());
        ImGui::SetCursorScreenPos(ImVec2(at.x + width - action, y));
        std::string problem;
        const auto files = FilesFor(release, &problem);
        if (IsInstalled(releases_->repository, release.tag)) {
            ImGui::SetCursorScreenPos(ImVec2(at.x + width - action, y + style.FramePadding.y - 2.0f * s));
            Pill(T("Installed"), Dim);
        } else if (!files) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(Dim, "%s", T("not for this system"));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", problem.c_str());
        } else {
            ImGui::BeginDisabled(busy);
            const auto label = T("Download  \xC2\xB7  ") + FormatBytes(files->relinker.size + files->runtime.size);
            if (ImGui::Button(label.c_str(), ImVec2(action - 4.0f * s, 0))) StartDownload(releases_->repository, release);
            ImGui::EndDisabled();
        }
        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + row));
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, 0));
    EndPadBody();
}

void LauncherApp::DrawVersions() {
    if (openVersions_) {
        ImGui::OpenPopup("AnyPS5 versions");
        openVersions_ = false;
    }
    FollowWindow(0.84f, 0.86f);
    if (!BeginDialog("AnyPS5 versions")) return;
    const auto& style = ImGui::GetStyle();
    const bool busy = job_.Busy() || session_ != nullptr;
    bool close = DialogHeader(T("AnyPS5 versions"), T("The selected version relinks games at Install. Games keep the version they were converted with until you reinstall them."));
    const float footer = ImGui::GetFrameHeight() * 1.3f + style.ItemSpacing.y * 3 + (job_.Busy() ? ImGui::GetTextLineHeightWithSpacing() : 0.0f) +
                         (versionsError_.empty() ? 0.0f : ImGui::GetTextLineHeightWithSpacing());
    BeginPadBody("versions-body", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_None, true);

    std::string remove;
    GroupLabel(T("Installed"));
    if (versions_.versions.empty()) {
        CardBlock("none", [&](float) { ImGui::TextColored(Dim, "%s", T("None yet. Download a release below, or add your own build.")); });
    }
    for (const auto& entry : versions_.versions) DrawVersionCard(entry, busy, remove);
    if (!remove.empty()) {
        try {
            RemoveVersion(versionsRoot_, versions_, remove);
            SaveVersions(versionsRoot_, versions_);
        } catch (const std::exception& failure) {
            versionsError_ = failure.what();
        }
    }

    GroupLabel(T("Get another version"));
    CardBlock("download", [&](float inner) {
        // Title and source on one line: the repository list and Load on the right.
        const float load = ImGui::CalcTextSize(T("Load releases")).x + style.FramePadding.x * 4.0f;
        const float combo = std::min(inner * 0.42f, ImGui::GetFontSize() * 15.0f);
        const float top = ImGui::GetCursorPosY();
        ImGui::BeginGroup();
        ImGui::TextUnformatted(T("Download a release"));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner - combo - load - style.ItemSpacing.x * 3.0f);
        ImGui::TextColored(Dim, "%s", T("From boykopovar/AnyPS5, or a fork that publishes releases the same way."));
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        const float textHeight = ImGui::GetItemRectSize().y;
        const float left = ImGui::GetItemRectMin().x - ImGui::GetWindowPos().x + ImGui::GetScrollX();
        ImGui::SetCursorPos(ImVec2(left + inner - combo - load - style.ItemSpacing.x, top + (textHeight - ImGui::GetFrameHeight()) * 0.5f));
        ImGui::SetNextItemWidth(combo);
        if (ImGui::BeginCombo("##repository", releasesRepository_.c_str())) {
            if (ImGui::Selectable(OfficialRepository, releasesRepository_ == OfficialRepository)) releasesRepository_ = OfficialRepository;
            for (const auto& repository : versions_.repositories) {
                if (ImGui::Selectable(repository.c_str(), releasesRepository_ == repository)) releasesRepository_ = repository;
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(releasesLoader_.Running());
        if (PrimaryButton(releasesLoader_.Running() ? T("Loading...") : T("Load releases"), ImVec2(load, 0))) LoadReleases(releasesRepository_, false);
        ImGui::EndDisabled();
        ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), top + textHeight + style.ItemSpacing.y));

        if (releases_ && releases_->repository == releasesRepository_) {
            ImGui::Spacing();
            if (!releases_->error.empty()) {
                ImGui::TextColored(Red, "%s", releases_->error.c_str());
            } else if (releases_->releases.empty()) {
                ImGui::TextColored(Amber, T("%s has no releases. Build it and add it under \"Your own build\"."), releases_->repository.c_str());
            } else {
                DrawReleaseList(inner, busy);
            }
        }

        // Forks: one line, opened by a small button.
        ImGui::Spacing();
        if (!addingFork_) {
            if (ChipButton(T("Add a fork"), ChipIcon::Plus, Accent)) {
                addingFork_ = true;
                forkFocus_ = true;
            }
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(Dim, T("Its releases need relinker-<tag>%s and prx-%s-<tag>%s, as AnyPS5 publishes them."), TargetIsWindows ? ".exe" : "",
                               TargetIsWindows ? "windows" : "linux", TargetIsWindows ? ".zip" : ".tar.gz");
        } else {
            const float add = ImGui::CalcTextSize(T("Add and load")).x + style.FramePadding.x * 4.0f;
            const float cancel = ImGui::CalcTextSize(T("Cancel")).x + style.FramePadding.x * 4.0f;
            ImGui::SetNextItemWidth(std::min(inner - add - cancel - style.ItemSpacing.x * 2.0f, ImGui::GetFontSize() * 18.0f));
            if (ImGui::IsWindowAppearing() || forkFocus_) {
                ImGui::SetKeyboardFocusHere();
                forkFocus_ = false;
            }
            const bool entered = ImGui::InputTextWithHint("##newrepo", T("owner/repo, as on GitHub"), &newRepository_, ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            ImGui::BeginDisabled(!IsValidRepository(newRepository_));
            const bool addIt = PrimaryButton(T("Add and load"), ImVec2(add, 0)) || (entered && IsValidRepository(newRepository_));
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button(T("Cancel"), FitLabel(T("Cancel"), ImVec2(cancel, 0)))) {
                addingFork_ = false;
                newRepository_.clear();
            }
            if (addIt) {
                if (newRepository_ != OfficialRepository &&
                    std::find(versions_.repositories.begin(), versions_.repositories.end(), newRepository_) == versions_.repositories.end()) {
                    versions_.repositories.push_back(newRepository_);
                    try {
                        SaveVersions(versionsRoot_, versions_);
                    } catch (const std::exception& failure) {
                        versionsError_ = failure.what();
                    }
                }
                releasesRepository_ = newRepository_;
                newRepository_.clear();
                addingFork_ = false;
                LoadReleases(releasesRepository_, false);
            }
        }
    });

    {
        const float relinker = ImGui::CalcTextSize(T("Choose a relinker...")).x + style.FramePadding.x * 4.0f;
        const float folder = ImGui::CalcTextSize(T("Choose an AnyPS5 folder...")).x + style.FramePadding.x * 4.0f;
        SettingRow("local", T("Your own build"),
                   T("An AnyPS5 clone after a build (build\\core\\relinker), or a release with its libs\\ folder beside the relinker. A fork you built works the same way."),
                   relinker + folder + style.ItemSpacing.x, [&] {
                       ImGui::BeginDisabled(busy || Picker().IsOpen());
                       if (ImGui::Button(T("Choose a relinker..."), FitLabel(T("Choose a relinker..."), ImVec2(relinker, 0)))) Picker().OpenFile(window_, &localPick_, "Relinker", TargetIsWindows ? "exe" : "");
                       ImGui::SameLine();
                       if (ImGui::Button(T("Choose an AnyPS5 folder..."), FitLabel(T("Choose an AnyPS5 folder..."), ImVec2(folder, 0)))) Picker().Open(window_, &localPick_);
                       ImGui::EndDisabled();
                   });
    }
    EndPadBody();

    if (job_.Busy()) ImGui::TextColored(Amber, "%s...", job_.Title().c_str());
    if (!versionsError_.empty()) ImGui::TextColored(Red, "%s", Elide(versionsError_, ImGui::GetContentRegionAvail().x).c_str());
    ImGui::Spacing();
    const float buttonWidth = ImGui::GetFontSize() * 6.5f;
    {
        const auto outdated = GamesToReinstall();
        ImGui::BeginDisabled(outdated.empty() || busy || !reinstallQueue_.empty());
        const std::string label = outdated.empty() ? std::string(T("Reinstall all")) : T("Reinstall all (") + std::to_string(outdated.size()) + ")";
        if (ImGui::Button(label.c_str(), ImVec2(0, ImGui::GetFrameHeight() * 1.3f))) ReinstallAll();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", outdated.empty() ? T("Every installed game uses the relinker it was converted with") : T("Installs again, one after another, every game converted with another AnyPS5 than the one it uses now"));
        }
        ImGui::SameLine();
    }
    ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - buttonWidth);
    if (ImGui::Button(T("Close"), FitLabel(T("Close"), ImVec2(buttonWidth, ImGui::GetFrameHeight() * 1.3f)))) close = true;
    if (close) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

}  // namespace app
