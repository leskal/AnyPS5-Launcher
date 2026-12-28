// LauncherApp's state and actions, and the views not in a file of their own: the top bar, library,
// home, details, game menu and footer.

#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

LauncherApp::LauncherApp(SDL_Window* window, SDL_Renderer* renderer, float scale)
    : window_(window), icons_(std::make_unique<IconCache>(renderer)), artTextures_(std::make_unique<IconCache>(renderer)), scale_(scale) {
    baseScale_ = scale;
    toast_ = std::make_unique<TrophyToast>(scale);
    const char* base = SDL_GetBasePath();
    launcherFolder_ = FromUtf8(base != nullptr ? base : "");
    settingsFile_ = launcherFolder_ / SettingsFileName;
    auto loaded = LoadSettings(settingsFile_);
    settings_ = loaded.settings;
    settingsError_ = loaded.error;
    ApplyLanguage();
    versionsRoot_ = VersionsRoot(launcherFolder_);
    versions_ = LoadVersions(versionsRoot_);
    if (versions_.unread) {
        versionsError_ = T("The list of AnyPS5 versions can't be read; something may have it open. Nothing is written over it: restart the launcher to see your versions again.");
        message_ = Message{Red, T("AnyPS5 versions"), versionsError_};
    }
    AdoptConfiguredFolder();
    ApplySettings();
    ApplyCurrentTheme();
    CleanUpLauncherUpdate(LauncherExe(), launcherFolder_);
    // anyps5://play/<title ID> and anyps5://game/<title ID> open this launcher (this user only).
#ifdef _WIN32
    win::RegisterUrlScheme(L"anyps5", L"URL:AnyPS5 Launcher", LauncherExe().c_str());
#else
    RegisterLinuxDesktopEntry(LauncherExe());
#endif
    if (settings_.checkUpdates) {
        CheckLauncherUpdate();
        CheckAnyPS5Update();
    }
    if (!loaded.existed) OpenSetup();
    else if (GameFolders(settings_).empty()) OpenSettings();
    else StartScan();
}

void LauncherApp::WatchGameFolders() {
    // Changes are let settle (a game being copied in keeps changing) before a scan.
    constexpr std::uint64_t Settle = 2000;
    if (const auto changes = folderWatch_.Take(); changes.Any()) {
        bool matters = changes.overflowed;
        const auto excluded = ScanExcluded();
        for (const auto& path : changes.paths) {
            if (matters) break;
            matters = AffectsScan(path, result_, excluded);
        }
        if (matters) {
            foldersChanged_ = true;
            foldersChangedAt_ = SDL_GetTicks();
        }
    }
    if (!foldersChanged_ || SDL_GetTicks() - foldersChangedAt_ < Settle) return;
    // A task rescans when it ends; a game's run is left alone.
    if (scan_.Running() || job_.Busy() || session_ || launching_ || rescanWanted_) return;
    StartScan(true);
}

void LauncherApp::ThemeChanged() {
    ApplyCurrentTheme();
}

LauncherApp::~LauncherApp() {
    runsStop_ = true;
    storageStop_ = true;
    FlushPlaytime();
    if (coverSizeUnsaved_) {  // closed with Ctrl still held
        try {
            SaveSettings(settingsFile_, settings_);
        } catch (const std::exception&) {
        }
    }
    KeepConsoleWindowPlace();
    if (consoleWindow_ || logTextSaveAt_ != 0) SaveConsoleSettings();
    if (session_) session_->Stop();
    // A downloaded update goes in place as the launcher closes, so the next start is the new one.
    ApplyLauncherUpdate(false);
}

void LauncherApp::Update() {
    // Taken before the outcomes below, so a task that ends meanwhile is still handled before closing.
    const bool idle = !job_.Busy() && !session_;
    Picker().Poll();
    if (auto finished = scan_.Take()) {
        if (std::exchange(quietScan_, false) && scanned_ && SameScan(result_, *finished)) {
            result_.folders = std::move(finished->folders);  // nothing new: the list stays as it is
        } else {
            ApplyScan(std::move(*finished));
        }
        folderWatch_.Watch(GameFolders(settings_), result_.folders);
    }
    if (auto state = anyps5Loader_.Take(); state && !anyps5Pending_) {
        anyps5_ = std::move(*state);
        RefreshInstalls();
        if (!anyps5_.probe.runtime && !missingAsked_) {
            missingAsked_ = true;
            openMissing_ = true;
        }
    }
    if (auto list = releasesLoader_.Take()) {
        releases_ = std::move(*list);
        if (latestWanted_) {
            latestWanted_ = false;
            if (!releases_->error.empty()) {
                message_ = Message{Red, T("Can't look up AnyPS5 releases"), releases_->error};
            } else if (auto newest = NewestRelease(releases_->releases)) {
                StartDownload(releases_->repository, *newest);
            } else {
                message_ = Message{Red, T("No usable AnyPS5 release"), T("none of ") + releases_->repository + T("'s releases has a relinker and runtime for this system")};
            }
        }
    }
    if (!localPick_.empty() && !Picker().IsOpen()) {
        const auto picked = localPick_;
        localPick_.clear();
        try {
            auto entry = LocalVersion(FromUtf8(picked));
            const bool known = FindVersionByFolder(versions_, entry.folder) != nullptr;
            const auto id = PutVersion(versions_, std::move(entry));
            SaveVersions(versionsRoot_, versions_);
            SelectVersion(id);
            versionsError_.clear();
            if (!known) {
                // A new build: offer to name it straight away.
                renamingVersion_ = id;
                renameText_ = FindVersion(versions_, id)->Label();
                renameFocus_ = true;
            }
        } catch (const std::exception& failure) {
            versionsError_ = failure.what();
            message_ = Message{Red, T("Can't add that AnyPS5"), failure.what()};
        }
    }
    if (!backupPick_.empty() && !Picker().IsOpen()) {
        StartBackupAllSaves(FromUtf8(backupPick_));
        backupPick_.clear();
    }
    // A backup zip to restore from: what it holds, read off the window's thread.
    if (!restorePick_.empty() && !Picker().IsOpen()) {
        const auto path = FromUtf8(restorePick_);
        restorePick_.clear();
        restoreReader_.Start([path] {
            RestorePlan plan;
            plan.zip = path;
            try {
                plan.games = ReadSavesBackup(path);
            } catch (const std::exception& failure) {
                plan.error = ReadableText(failure.what());
            }
            return plan;
        });
    }
    if (auto plan = restoreReader_.Take()) {
        restorePlan_ = std::move(*plan);
        restorePlan_->chosen.assign(restorePlan_->games.size(), true);
        for (const auto& game : restorePlan_->games) {
            // Into the profile of the same name when there is one, else this one.
            if (!restorePlan_->into.contains(game.profile)) {
                const bool exists = std::find(profiles_.begin(), profiles_.end(), game.profile) != profiles_.end();
                restorePlan_->into[game.profile] = exists ? game.profile : layout_.profile;
            }
        }
        openRestore_ = true;
    }
    if (!exportPick_.empty() && !Picker().IsOpen()) {
        ExportGameSettings(FromUtf8(exportPick_));
        exportPick_.clear();
    }
    if (!importPick_.empty() && !Picker().IsOpen()) {
        ImportGameSettings(FromUtf8(importPick_));
        importPick_.clear();
    }
    // A package was picked: read it off the window's thread (its keys take a moment).
    if (!packagePick_.empty() && !Picker().IsOpen()) {
        const auto path = FromUtf8(packagePick_);
        packagePick_.clear();
        packageReader_.Start([path] {
            PackageCheck check;
            check.path = path;
            try {
                check.info = InspectPackage(path);
            } catch (const std::exception& failure) {
                check.error = ReadableText(failure.what());
            }
            return check;
        });
    }
    if (auto check = packageReader_.Take()) {
        packageCheck_ = std::move(*check);
        openPackageDialog_ = true;
    }
    if (auto load = trophyLoader_.Take()) trophies_[load->key] = std::move(load->set);
    if (auto facts = factsLoader_.Take(); facts && facts->serial == settingsSerial_) {
        cacheSize_ = std::move(facts->cacheSize);
        hasSaves_ = facts->hasSaves;
        backups_ = std::move(facts->backups);
        factsReady_ = true;
    }
    StartGameFacts();
    TakeSavesLoads();
    TakeDlcLoad();
    if (auto load = artLoader_.Take()) KeepArtwork(*load);
    UpdateLastRuns();
    StartGameLoads();
    if (auto lookup = onlineLoader_.Take()) {
        if (lookup->info) online_[lookup->titleId] = std::move(*lookup->info);
        if (lookup->error.empty()) onlineErrors_.erase(lookup->titleId);
        else onlineErrors_[lookup->titleId] = lookup->error;
    }
    StartOnlineLookup();
    if (anyps5Pending_ && !anyps5Loader_.Running()) {
        anyps5Pending_ = false;
        const auto folder = settings_.anyps5Folder;
        const auto scratch = layout_.library / "logs" / "relinker-version.txt";
        anyps5Loader_.Start([folder, scratch] { return LoadAnyPS5(folder, scratch); });
    }
    if (auto outcome = job_.TakeOutcome()) {
        if (outcome->succeeded) rescanWanted_ = true;
        if (downloaded_) {
            if (outcome->succeeded && *downloaded_) {
                const auto id = PutVersion(versions_, **downloaded_);
                std::string unsaved;
                try {
                    SaveVersions(versionsRoot_, versions_);
                } catch (const std::exception& failure) {
                    unsaved = failure.what();
                }
                SelectVersion(id);
                if (!unsaved.empty()) versionsError_ = unsaved;  // SelectVersion clears it
            }
            downloaded_.reset();
        }
        // A backup or restore changes what the summary counts.
        if (backupMade_ || restoreDone_) savesSummary_.reset();
        if (backupMade_) {
            if (outcome->succeeded && *backupMade_) {
                settings_.lastBackupFile = ToUtf8(**backupMade_);
                settings_.lastBackupTime = UnixNow();
                draft_.lastBackupFile = settings_.lastBackupFile;
                draft_.lastBackupTime = settings_.lastBackupTime;
                try {
                    SaveSettings(settingsFile_, settings_);
                } catch (const std::exception&) {
                }
            }
            backupMade_.reset();
        }
        if (restoreDone_) {
            if (outcome->succeeded) {
                profiles_ = ListProfiles(layout_.userdata);  // a restore may have made one
                rescanWanted_ = true;
            }
            restoreDone_ = false;
        }
        // A task may have changed the saves that the saves window or Settings shows.
        if (!savesSerial_.empty()) RefreshSaves();
        if (dlcOpen_) RefreshDlc();
        savedGames_.reset();
        if (storageFreeing_) {
            storageFreeing_ = false;
            storageError_ = outcome->succeeded ? std::string() : outcome->message;
        }
        // An install, a conversion or freed space changes what the games take.
        StorageChanged();
        if (checkResult_) {
            if (outcome->succeeded && *checkResult_) {
                filesCheck_ = std::move(**checkResult_);
                openFilesCheck_ = true;
                // Found something: the message says so in the colour it deserves.
                if (!filesCheck_->report.problems.empty()) outcome->succeeded = false;
            }
            checkResult_.reset();
        }
        message_ = Message{outcome->succeeded ? Green : outcome->cancelled ? Amber : Red, outcome->title, outcome->message};
        jobSerial_.clear();
        jobLocation_.clear();
        if (!settingsSerial_.empty()) RefreshGameFacts();  // a backup or restore may have just ended
        // A game waiting for its saves: start it now, synced or not (the message says which).
        if (!pendingPlay_.empty()) {
            const auto location = pendingPlay_;
            pendingPlay_.clear();
            for (const auto& game : result_.games) {
                if (ToUtf8(game.location) == location && PlayBlocker(game).empty()) StartGame(game);
            }
        }
    }
    // Reinstall all: one game after another.
    if (!job_.Busy() && !reinstallQueue_.empty() && !session_ && !closeAfterJob_) {
        const auto location = reinstallQueue_.front();
        reinstallQueue_.erase(reinstallQueue_.begin());
        for (const auto& game : result_.games) {
            if (ToUtf8(game.location) == location && InstallBlocker(game).empty()) StartInstall(game);
        }
    }
    HandleRequests();
    if (auto list = launcherReleases_.Take()) {
#ifdef LAUNCHER_VERSION
        if (list->error.empty()) launcherUpdate_ = FindLauncherUpdate(list->releases, LAUNCHER_VERSION);
#endif
        launcherCheckError_ = list->error;
        launcherChecked_ = true;
        StageLauncher();  // download it quietly; it's put in place on restart or when the launcher closes
    }
    if (auto staged = launcherStager_.Take()) stagedLauncher_ = std::move(*staged);
    if (auto list = anyps5Releases_.Take()) anyps5Latest_ = std::move(*list);
    if (playtimesUnread_ && SDL_GetTicks() >= nextPlaytimesRead_) ReadPlaytimes();
    TrackPlaytime();
    if (auto start = runStarter_.Take()) LaunchGame(std::move(*start));
    if (auto end = runFinisher_.Take()) SessionFinished(std::move(*end));
    if (session_ && session_->Started() && !finishing_ && !session_->Running()) FinishSession(session_->Plan());
    if (rescanWanted_ && !scan_.Running()) {
        rescanWanted_ = false;
        StartScan();
    }
    if (closeAfterJob_ && idle && !job_.Busy() && !session_) quitRequested_ = true;
}

void LauncherApp::Frame() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    // The window itself never scrolls (its parts add up to a pixel or two more than it at
    // some sizes, and the wheel would nudge everything); the lists inside scroll on their own.
    ImGui::Begin("Games", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    // F11 switches TV mode, wherever you are (but not over the first-time setup).
    if (ImGui::IsKeyPressed(ImGuiKey_F11, false) && !ImGui::IsPopupOpen("Welcome", ImGuiPopupFlags_AnyPopupLevel)) SetTvMode(!tvOn_);
    if (tvOn_) {
        TvInput();
        DrawTvTopBar();
        DrawHome();  // TV mode always shows the Home row
    } else {
        DrawTopBar();
        if (settings_.view == "home") DrawHome();
        else DrawLibrary();
        DrawConsolePanel();
    }
    DrawFooter();
    MoveHomeFocus();
    DrawSetup();
    DrawNewProfile();
    DrawEditProfile();
    DrawLauncherUpdate();
    if (!dlcOpen_) DrawPackageDialog();  // from the DLC window, it is drawn over that
    DrawFilesCheck();
    DrawRestoreDialog();
    DrawPlayWithOptions();
    DrawCloseConfirm();
    // Options on a controller, when nothing else is open: the quick menu in TV mode, else Settings.
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        if (tvOn_) openTvMenu_ = true;
        else if (!session_) OpenSettings();
    }
    if (tvOn_) DrawTvQuickMenu();
    DrawGameSettings();
    DrawScreenshots();
    if (!savesInSettings_) DrawSaves();  // opened from Settings, it is drawn over Settings
    DrawDlc();
    DrawLogViewer();
    DrawLaunchScreen();
    DrawMissingRelinker();
    if (!versionsInSettings_) DrawVersions();
    DrawSettings();
    DrawTrophies();
    if (controlsScope_ == 0) DrawControls();  // the profile's controls are drawn over Settings
    if (tvOn_) {
        DrawTvKeyboard();
        DrawTvFieldKeyboard();
        DrawTvHints();
    }
    CloseFrontDialog() = false;  // no dialog took it
    ImGui::SetScrollY(0.0f);
    ImGui::End();
}

bool LauncherApp::TakeEvent(const SDL_Event& event) {
    if (consoleWindow_ && consoleWindow_->Take(event)) {
        consoleBusyUntil_ = SDL_GetTicks() + 600;
        return true;
    }
    return OverlayEvent(event) || CaptureEvent(event);
}

void LauncherApp::BeforeFrame() {
    if (languageWanted_) {
        languageWanted_ = false;
        ApplyLanguage();
    }
    auto& io = ImGui::GetIO();
    padTesting_ = std::exchange(padTestDrawn_, false);
    // While Controls waits for a key, or the on-screen keyboard types into a field, the pad's
    // buttons are theirs. (Also in the frame after: the press that ended it is no one else's.)
    const bool capturing = std::exchange(padCaptured_, !capture_.empty()) || !capture_.empty();
    padTaken_ = capturing || tvFieldOpen_;
    if (padTesting_ || padTaken_) io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
    else io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    // While a game is in front (the pads reach the launcher then, for the overlay), the
    // launcher's own window doesn't move with them.
    const bool padsHere = (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) != 0 || !overlayBackground_;
    if (padsHere != launcherPads_) {
        launcherPads_ = padsHere;
        ImGui_ImplSDL3_SetGamepadMode(padsHere ? ImGui_ImplSDL3_GamepadMode_AutoFirst : ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);
        io.ClearInputKeys();
    }
    // While the on-screen keyboard is up, the real one types into it rather than moving around it.
    if (tvKeyboardOpen_) io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
    else io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    PrepareTvFrame();
    ReadTvPads();
}

void LauncherApp::Tick() {
    WatchTrophies(false);
    WatchGameFolders();
    // The Home view plays the selected game's music while the launcher is in front and
    // no game is starting or running.
    const auto flags = SDL_GetWindowFlags(window_);
    const bool inFront = (flags & SDL_WINDOW_INPUT_FOCUS) != 0 && (flags & SDL_WINDOW_MINIMIZED) == 0;
    const bool musicHere = (settings_.view == "home" || tvOn_) && inFront && !session_ && !launching_;
    music_.Update(musicHere ? SelectedGame() : nullptr, static_cast<float>(settings_.homeMusicVolume) / 100.0f);
    OverlayTick();
    ConsoleTick();
    toast_->Frame();
}

bool LauncherApp::Animating() const {
    return job_.Busy() || scan_.Running() || launching_ || toast_->Busy() || music_.Busy() || (overlay_ && overlay_->Visible()) || screenshotAt_ != 0 ||
           (consoleWindow_ && (consoleFrames_ > 0 || SDL_GetTicks() < consoleBusyUntil_)) || (ConsolePanelShown() && consolePane_.Scrolling());
}

void LauncherApp::ApplySettings() {
    layout_.library = EffectiveLibrary(settings_, launcherFolder_);
    layout_.userdata = EffectiveUserdata(settings_, launcherFolder_);
    profiles_ = ListProfiles(layout_.userdata);
    layout_.profile = settings_.profile;
    if (!IsValidProfileName(layout_.profile)) layout_.profile = profiles_.empty() ? DefaultProfileName : profiles_.front();
    LoadCurrentProfile();
    anyps5_ = {};
    anyps5_.probe.problem = T("checking...");
    anyps5Pending_ = true;
}

void LauncherApp::LoadCurrentProfile() {
    profileError_.clear();
    try {
        profileSettings_ = LoadProfile(layout_);
    } catch (const std::exception& failure) {
        profileSettings_ = {};
        profileError_ = failure.what();
    }
    playtimes_.clear();
    ReadPlaytimes();
}

// How long after the play time file couldn't be read it is tried again, in milliseconds.
constexpr Uint64 PlaytimeRetry = 30000;

void LauncherApp::ReadPlaytimes() {
    try {
        playtimes_ = LoadPlaytimes(layout_.PlaytimeFile());
        playtimesUnread_ = false;
    } catch (const std::exception&) {
        // Something holds the file: it isn't written over, and is read again in a while.
        playtimesUnread_ = true;
        nextPlaytimesRead_ = SDL_GetTicks() + PlaytimeRetry;
    }
}

void LauncherApp::TrackPlaytime() {
    if (!session_ || !session_->Running()) return;
    const auto now = SDL_GetTicks();
    if (windowSeenAt_ == 0) {
        if (now - windowCheckedAt_ < 500) return;
        windowCheckedAt_ = now;
        int x = 0, y = 0, w = 0, h = 0;
        if (session_->WindowRect(x, y, w, h) && w > 0) windowSeenAt_ = now;
        // Where the window can't be found, count from the start once it has run a while.
        else if (now - sessionStartedAt_ > 25000) windowSeenAt_ = sessionStartedAt_;
        return;
    }
    if (now - (countedUntil_ != 0 ? countedUntil_ : windowSeenAt_) >= 60000 && now >= nextPlaytimeFlush_) FlushPlaytime();
}

void LauncherApp::FlushPlaytime() {
    if (!session_ || windowSeenAt_ == 0) return;
    const auto now = SDL_GetTicks();
    const auto from = countedUntil_ != 0 ? countedUntil_ : windowSeenAt_;
    const auto seconds = (now - from) / 1000;
    if (seconds == 0) return;
    try {
        playtimes_[session_->TitleId()] = AddPlaytime(layout_.PlaytimeFile(), session_->TitleId(), seconds, !sessionCounted_, UnixNow());
        countedUntil_ = from + seconds * 1000;
        sessionCounted_ = true;
    } catch (const std::exception&) {
        // Tried again in a while, not at every frame: reading a file another program holds
        // takes a moment. The time isn't lost while the game runs.
        nextPlaytimeFlush_ = now + PlaytimeRetry;
    }
}

std::uint64_t LauncherApp::PlayedSeconds(const std::string& serial) const {
    std::uint64_t seconds = 0;
    if (const auto found = playtimes_.find(serial); found != playtimes_.end()) seconds = found->second.seconds;
    if (session_ && session_->TitleId() == serial && windowSeenAt_ != 0) {
        const auto from = countedUntil_ != 0 ? countedUntil_ : windowSeenAt_;
        seconds += (SDL_GetTicks() - from) / 1000;
    }
    return seconds;
}

void LauncherApp::SwitchProfile(const std::string& name) {
    if (session_) return;
    try {
        layout_.profile = name;
        CreateProfile(layout_);
        settings_.profile = name;
        SaveSettings(settingsFile_, settings_);
        profiles_ = ListProfiles(layout_.userdata);
        LoadCurrentProfile();
    } catch (const std::exception& failure) {
        message_ = Message{Red, T("Profile"), failure.what()};
    }
}

void LauncherApp::RefreshInstalls() {
    installs_.clear();
    runsWanted_ = true;  // read in the background; what is known stays shown until then
    for (const auto& game : result_.games) {
        if (game.home.empty()) continue;
        if (auto manifest = ReadInstallManifest(game.home)) installs_.emplace(ToUtf8(game.location), std::move(*manifest));
    }
}

void LauncherApp::RecoverSessions() {
    if (session_ || !pendingPlay_.empty()) return;  // a game about to start has its own put back first
    std::string recovered;
    for (const auto& game : result_.games) {
        if (game.home.empty() || !HasSession(game.home)) continue;
        try {
            MoveOutSession(game.home);
            recovered += (recovered.empty() ? "" : ", ") + game.metadata.name;
        } catch (const std::exception& failure) {
            message_ = Message{Red, T("Saves of ") + game.metadata.name + T(" are still in ") + ToUtf8(game.home), failure.what()};
            return;
        }
    }
    if (!recovered.empty()) message_ = Message{Amber, T("Moved saves back to their profile"), T("after an unfinished run of ") + recovered};
}

std::vector<std::string> LauncherApp::PreferredLanguages() {
    std::vector<std::string> codes;
    int count = 0;
    if (SDL_Locale** locales = SDL_GetPreferredLocales(&count)) {
        for (int i = 0; i < count && locales[i] != nullptr; ++i) {
            std::string code = locales[i]->language != nullptr ? locales[i]->language : "";
            if (locales[i]->country != nullptr) code += std::string("-") + locales[i]->country;
            if (!code.empty()) codes.push_back(code);
        }
        SDL_free(locales);
    }
    return codes;
}

std::string LauncherApp::SystemLanguage() {
    if (systemLanguage_.empty()) systemLanguage_ = MatchLanguage({}, PreferredLanguages(), launcherFolder_ / "lang");
    return systemLanguage_;
}

void LauncherApp::ApplyLanguage() {
    SelectLanguage(languagePreview_ ? *languagePreview_ : settings_.language, PreferredLanguages(), launcherFolder_ / "lang");
    // Trophy names follow the launcher's language (the profile's console language is
    // only for the games): read the lists again in the new one.
    if (CurrentLanguage() != trophyLanguage_) {
        trophyLanguage_ = CurrentLanguage();
        trophies_.clear();
        trophyAsked_.clear();
    }
}

bool LauncherApp::LanguageCombo(const char* id, std::string& value, float width) {
    const auto languages = AvailableLanguages();
    const auto nameOf = [&](const std::string& code) {
        for (const auto& language : languages) {
            if (language.code == code) return language.name;
        }
        return code;
    };
    const std::string automatic = Fmt(T("Same as Windows ({0})"), {nameOf(SystemLanguage())});
    const std::string shown = value.empty() ? automatic : nameOf(value);
    const std::string before = value;
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo(id, shown.c_str())) {
        if (ImGui::Selectable(automatic.c_str(), value.empty())) value.clear();
        for (const auto& language : languages) {
            if (ImGui::Selectable(language.name.c_str(), value == language.code)) value = language.code;
        }
        ImGui::EndCombo();
    }
    return value != before;
}

void LauncherApp::ApplyScan(ScanResult result) {
    icons_->Clear();
    trophyAsked_.clear();
    artAsked_.clear();
    // An install or a removal moves the game (Game.zar <-> Game\app0.zar), so its
    // old location is gone after the scan: keep the same game selected anyway.
    std::optional<std::pair<std::string, std::filesystem::path>> previous;
    if (const auto* game = SelectedGame()) previous.emplace(game->metadata.titleId, HomeFor(*game));
    result_ = std::move(result);
    StorageChanged();  // measured with the games and places of before
    if (previous && SelectedGame() == nullptr) {
        const GameEntry* same = nullptr;
        for (const auto& game : result_.games) {
            if (game.metadata.titleId != previous->first) continue;
            if (HomeFor(game) == previous->second) {
                same = &game;
                break;
            }
            if (same == nullptr) same = &game;
        }
        if (same != nullptr) selected_ = ToUtf8(same->location);
    }
    if (!selectAfterScan_.empty()) {
        for (const auto& game : result_.games) {
            if (ToUtf8(game.location) == selectAfterScan_) selected_ = selectAfterScan_;
        }
        selectAfterScan_.clear();
    }
    scanned_ = true;
    RecoverSessions();
    RefreshInstalls();
}

std::vector<std::filesystem::path> LauncherApp::ScanExcluded() const {
    return {layout_.library, layout_.userdata};
}

void LauncherApp::StartScan(bool quiet) {
    ScanOptions options;
    options.roots = GameFolders(settings_);  // PS5 and PS4
    if (options.roots.empty()) {
        folderWatch_.Stop();
        return;
    }
    if (scan_.Running()) return;
    quietScan_ = quiet;
    // This scan sees the folders as they are now; only later changes call for another.
    folderWatch_.Take();
    foldersChanged_ = false;
    options.excluded = ScanExcluded();
    options.cacheFolder = layout_.library / "cache" / "scan";
#ifdef LAUNCHER_VERSION
    options.cacheTag = LAUNCHER_VERSION;
#endif
    scan_.Start([options] {
        ScanResult result;
        try {
            result = Scan(options);
        } catch (const std::exception& failure) {
            result.problems.push_back({options.roots.front(), failure.what()});
        }
        return result;
    });
}

const AnyPS5State& LauncherApp::StateFor(const std::string& serial) const {
    const auto pin = versions_.pins.find(serial);
    if (pin == versions_.pins.end() || pin->second == settings_.anyps5Version) return anyps5_;
    const auto* entry = FindVersion(versions_, pin->second);
    if (entry == nullptr) return anyps5_;
    auto found = pinnedStates_.find(pin->second);
    if (found == pinnedStates_.end()) {
        // Read once (relinker --version and titles.json), then kept.
        found = pinnedStates_.emplace(pin->second, LoadAnyPS5(ToUtf8(entry->folder), layout_.library / "logs" / "relinker-version.txt")).first;
    }
    return found->second;
}

const TitleEntry* LauncherApp::TitleFor(const std::string& serial) const {
    const auto& state = StateFor(serial);
    const auto found = state.titles.find(serial);
    return found == state.titles.end() ? nullptr : &found->second;
}

std::string LauncherApp::VersionLabelFor(const std::string& serial) {
    const auto pin = versions_.pins.find(serial);
    if (pin == versions_.pins.end()) return CurrentVersionLabel();
    const auto* entry = FindVersion(versions_, pin->second);
    return entry != nullptr ? entry->Label() + T(" (pinned)") : CurrentVersionLabel();
}

std::vector<const GameEntry*> LauncherApp::GamesToReinstall() {
    std::vector<const GameEntry*> games;
    for (const auto& game : result_.games) {
        if (const auto* manifest = InstallFor(game); manifest != nullptr && !ReinstallReason(game, *manifest, StateFor(game.metadata.titleId).version).empty()) {
            games.push_back(&game);
        }
    }
    return games;
}

void LauncherApp::ReinstallAll() {
    for (const auto* game : GamesToReinstall()) reinstallQueue_.push_back(ToUtf8(game->location));
}

const InstallManifest* LauncherApp::InstallFor(const GameEntry& game) const {
    const auto found = installs_.find(ToUtf8(game.location));
    return found == installs_.end() ? nullptr : &found->second;
}

bool LauncherApp::JobOn(const GameEntry& game) const {
    if (!job_.Busy() || jobSerial_ != game.metadata.titleId) return false;
    return jobLocation_.empty() || jobLocation_ == ToUtf8(game.location);
}

bool LauncherApp::IsRunning(const GameEntry& game) const {
    return session_ && sessionLocation_ == ToUtf8(game.location);
}

bool LauncherApp::JustLaunched() const { return launching_ && SDL_GetTicks() - launchStarted_ < 1500; }

bool LauncherApp::NeedsSelfConversion(const GameEntry& game) {
    return game.format == PackageFormat::Folder && (game.executable.kind == ExecutableKind::Self || game.modules.self > 0);
}

std::string LauncherApp::InstallBlocker(const GameEntry& game) const {
    if (job_.Busy()) return T("Another task is running");
    if (IsRunning(game)) return T("Stop the game first");
    if (anyps5Pending_ || anyps5Loader_.Running()) return T("Still checking the AnyPS5 folder");
    const auto& state = StateFor(game.metadata.titleId);
    if (!state.probe.runtime) return T("AnyPS5: ") + state.probe.problem;
    if (game.format == PackageFormat::Zar && game.layout == ZarLayout::Nested) return T("This .zar keeps the game inside a folder: convert it to a folder first");
    if (game.executable.kind == ExecutableKind::Missing) return T("eboot.bin is missing");
    const bool usableEboot = game.unwrapped && game.unwrapped->kind == ExecutableKind::Elf;
    if (game.executable.kind == ExecutableKind::ElfEncrypted && !usableEboot) return T("eboot.bin is still encrypted: use a decrypted dump of the game");
    if (game.format == PackageFormat::Folder) {
        // The folder's own eboot.bin must be ELF: one that is SELF (even one that unwraps) isn't
        // relinked from its ELF, so Install failed on it.
        if (game.executable.kind != ExecutableKind::Elf || NeedsSelfConversion(game)) return T("Some files are still SELF: choose Convert SELF to ELF first");
    }
    if (game.format == PackageFormat::Zar && game.home.empty() && game.app0Parent.empty() && PathExists(HomeFor(game)) && !LeftoverHome(game)) {
        return FileName(HomeFor(game)) + T(" already exists next to the archive");
    }
    return {};
}

std::string LauncherApp::PlayBlocker(const GameEntry& game) const {
    if (session_) return IsRunning(game) ? T("Already running") : T("Another game is running");
    if (JobOn(game)) return storageFreeing_ ? T("Space is being freed") : T("Being installed");
    if (InstallFor(game) == nullptr) return T("Install it first");
    return {};
}

void LauncherApp::StartInstall(const GameEntry& game) {
    const auto& state = StateFor(game.metadata.titleId);
    if (!state.probe.runtime) return;
    const auto& runtime = *state.probe.runtime;
    const auto* title = TitleFor(game.metadata.titleId);
    std::optional<TitleEntry> titleCopy;
    if (title != nullptr) titleCopy = *title;
    jobSerial_ = game.metadata.titleId;
    jobLocation_ = ToUtf8(game.location);
    job_.Start(T("Install ") + game.metadata.name, true,
               [game, runtime, layout = layout_, titleCopy, version = state.version, intel = UseIntelFlag(settings_, hostIntel_),
                windows = UseWindowsFlag(settings_, TargetIsWindows)](JobControl& control) {
                   const auto manifest = InstallGame({game, runtime, layout, titleCopy ? &*titleCopy : nullptr, version, windows, intel}, RunToFile, control);
                   std::string text = T("Converted with AnyPS5");
                   if (!manifest.relinkerVersion.empty()) text += " " + manifest.relinkerVersion;
                   const auto count = [](int n, const char* word) { return std::to_string(n) + " " + word + (n == 1 ? "" : "s"); };
                   text += "; " + count(manifest.modules, "module");
                   if (manifest.restoredFiles > 0) {
                       text += Fmt(T("; put back {0} files ({1}) packed for ampr_emu"), {std::to_string(manifest.restoredFiles), FormatBytes(manifest.restoredBytes)});
                   }
                   if (!manifest.addedLibraries.empty()) {
                       std::string names;
                       for (const auto& name : manifest.addedLibraries) names += (names.empty() ? "" : ", ") + name;
                       text += T("; copied ") + names + T(" into AnyPS5's libs folder (once)");
                   }
                   return text;
               });
}

void LauncherApp::StartRemoveInstall(const GameEntry& game) {
    jobSerial_ = game.metadata.titleId;
    jobLocation_ = ToUtf8(game.location);
    job_.Start(T("Remove install: ") + game.metadata.name, false, [game, layout = layout_](JobControl&) {
        // devlog and temp0 from runs before the launcher kept them go where it keeps them now.
        PutAwayRunFolders(game.home, layout, game.metadata.titleId);
        const auto result = RemoveInstall(game);
        std::string text = T("Restored ") + ToUtf8(result.restored);
        if (result.dlc > 0) text += Fmt(T(". Its add-ons (DLC) stay in {0} for the next install"), {ToUtf8(game.home)});
        if (!result.leftovers.empty()) {
            std::string names;
            for (const auto& name : result.leftovers) names += (names.empty() ? "" : ", ") + name;
            text += T(". Left in ") + ToUtf8(game.home) + T(" because the launcher didn't make them: ") + names;
        }
        return text;
    });
}

// Moves saves the last run left beside the exe (the game crashed, or the launcher
// stopped) back to the profile. Throws when that can't be done.
static void PutSavesBack(const std::filesystem::path& home, [[maybe_unused]] const std::string& serial) {
    if (home.empty() || !HasSession(home)) return;
#ifdef _WIN32
    const auto exe = ExecutableIn(home, serial).filename();
    if (win::ProcessRunning(exe.c_str())) {
        throw std::runtime_error(ToUtf8(exe) + T(" is still running from the last time (it may hang after a crash); end it in Task Manager, then press Play again"));
    }
#endif
    try {
        MoveOutSession(home);
    } catch (const std::exception& failure) {
        throw std::runtime_error(std::string(T("the saves of the last run are still beside the exe and can't be moved back: ")) + failure.what());
    }
}

void LauncherApp::Play(const GameEntry& game, std::optional<std::string> thisTime) {
    if (closeAfterJob_) return;  // on its way out
    playArguments_ = std::move(thisTime);  // used by StartGame, now or after the saves sync
    if (!settings_.syncFolder.empty() && !job_.Busy() && !session_) {
        const auto layout = layout_;
        const auto serial = game.metadata.titleId;
        const auto root = FromUtf8(settings_.syncFolder);
        pendingPlay_ = ToUtf8(game.location);
        jobSerial_ = serial;
        jobLocation_ = pendingPlay_;
        job_.Start(T("Sync saves: ") + game.metadata.name, false, [layout, serial, root, home = game.home](JobControl& control) {
            // First: the last run's saves are newer than what the sync folder has, and
            // couldn't be moved back once older ones came in. When this fails nothing
            // syncs, and StartGame fails the same way and says why.
            PutSavesBack(home, serial);
            const auto result = PullSaves(layout, serial, root, control);
            if (result.action == SyncResult::Action::Pulled) {
                return std::string(T("Newer saves came in from the sync folder")) + (result.backup ? T("; the ones here are kept in ") + ToUtf8(result.backup->filename()) : std::string());
            }
            return std::string(T("Saves are up to date"));
        });
        return;
    }
    StartGame(game);
}

void LauncherApp::StartGame(const GameEntry& game) {
    if (closeAfterJob_ || session_) return;  // the launcher closes, or a game runs already
    try {
        // "Same as launcher" becomes the console language closest to the launcher's.
        auto profile = profileSettings_;
        auto gameSettings = LoadGameSettings(layout_.GameSettingsFile(game.metadata.titleId));
        for (auto* language : {&profile.language, &gameSettings.language}) {
            if (*language == "launcher") *language = ConsoleLanguageFor(CurrentLanguage());
        }
        std::optional<TitleEntry> title;
        if (const auto* entry = TitleFor(game.metadata.titleId)) title = *entry;
        runStarter_.Start([game, layout = layout_, profile, title, gameSettings, everyGame = settings_.launch, pc = settings_.pc, thisTime = std::exchange(playArguments_, std::nullopt)] {
            RunStart start;
            try {
                PutSavesBack(game.home, game.metadata.titleId);
                start.plan = PrepareRun(game, layout, profile, title ? &*title : nullptr, gameSettings, pc);
                AddLaunchOptions(*start.plan, everyGame, gameSettings.launch, thisTime ? &*thisTime : nullptr);
            } catch (const std::exception& failure) {
                start.error = failure.what();
            }
            return start;
        });
        session_ = std::make_unique<GameSession>(game.metadata.titleId, game.metadata.name, game.home);
        sessionLocation_ = ToUtf8(game.location);
        windowSeenAt_ = 0;
        windowCheckedAt_ = 0;
        countedUntil_ = 0;
        sessionCounted_ = false;
        startFailure_.clear();
        launching_ = true;
        launchStarted_ = SDL_GetTicks();
    } catch (const std::exception& failure) {
        message_ = Message{Red, T("Can't start ") + game.metadata.name, failure.what()};
    }
}

void LauncherApp::LaunchGame(RunStart start) {
    StorageChanged();  // the saves have moved beside the exe
    if (!start.plan) {
        message_ = Message{Red, T("Can't start ") + session_->Name(), start.error};
        session_.reset();
        launching_ = false;
        return;
    }
    const auto plan = *start.plan;
    if (!session_->StopRequested()) {
        try {
            session_->Start(std::move(*start.plan));
            sessionStartedAt_ = SDL_GetTicks();
            launchStarted_ = sessionStartedAt_;
            message_ = Message{Green, T("Playing ") + session_->Name(), T("Profile ") + layout_.profile};
            return;
        } catch (const std::exception& failure) {
            startFailure_ = failure.what();
        }
    }
    FinishSession(plan);  // puts the saves back
}

void LauncherApp::FinishSession(const RunPlan& plan) {
    FlushPlaytime();  // the last minutes, before the session goes
    windowSeenAt_ = 0;  // moving the saves back isn't play time
    WatchTrophies(true);  // an unlock in the last moments
    watchPrimed_ = false;
    launching_ = false;
    if (minimizedForGame_) {
        SDL_RestoreWindow(window_);
        SDL_RaiseWindow(window_);
        minimizedForGame_ = false;
    }
    finishing_ = true;
    runFinisher_.Start([plan, code = session_->ExitCode(), stopped = session_->StopRequested()] {
        RunEnd end;
        try {
            end.report = FinishRun(plan);
        } catch (const std::exception& failure) {
            end.error = failure.what();
            return end;
        }
        end.diagnosis = DiagnoseRun(end.report, ReadLogTail(plan.logFile, 128 * 1024), code, stopped);
        PruneRunLogs(plan.logFile, KeptRunLogs);
        return end;
    });
}

void LauncherApp::SessionFinished(RunEnd end) {
    finishing_ = false;
    StorageChanged();  // the saves are back, and the run left a log
    const auto session = std::move(session_);
    if (!end.error.empty()) {
        message_ = Message{Red, T("Saves of ") + session->Name() + T(" are still beside its exe"), end.error + T(". The launcher tries again when you press Play, and at its next start.")};
        closeAfterJob_ = false;  // "End game and close": stay open, so this is read
        return;
    }
    if (!startFailure_.empty()) {
        message_ = Message{Red, T("Can't start ") + session->Name(), std::exchange(startFailure_, {})};
        return;
    }
    trophyAsked_.clear();  // the run may have earned some
    if (!session->Started()) {
        message_ = Message{Dim, session->Name(), "stopped"};
        return;
    }
    const auto& serial = session->TitleId();
    runsSince_.insert(serial);
    diagnoses_[serial] = end.diagnosis;
    if (end.diagnosis.level == RunDiagnosis::Level::Problem) {
        message_ = Message{Red, session->Name(), T(end.diagnosis.headline) + (end.diagnosis.detail.empty() ? std::string() : ": " + end.diagnosis.detail)};
    } else if (end.report) {
        lastRuns_[serial] = *end.report;
        message_ = Message{end.report->exit == "clean" ? Green : Amber, session->Name(), end.report->summary};
    } else if (session->StopRequested()) {
        message_ = Message{Dim, session->Name(), "stopped"};
    } else {
        const auto code = session->ExitCode();
        message_ = Message{Amber, session->Name(),
                           "ended" + (code ? T(" with exit code ") + std::to_string(*code) : std::string()) + T(" without a run report; see ") + ToUtf8(session->Plan().logFile)};
    }
    PushAfterRun(serial);
}

void LauncherApp::PushAfterRun(const std::string& serial) {
    if (settings_.syncFolder.empty() || job_.Busy()) return;
    const auto layout = layout_;
    const auto root = FromUtf8(settings_.syncFolder);
    job_.Start(T("Sync saves: ") + serial, false, [layout, serial, root](JobControl& control) {
        const auto result = PushSaves(layout, serial, root, control);
        if (result.action == SyncResult::Action::Pushed) return std::string(T("Saves sent to the sync folder"));
        return std::string(T("The sync folder already has these saves"));
    });
}

void LauncherApp::StartBackupAllSaves(std::filesystem::path target) {
    if (job_.Busy() || session_) return;
    if (target.extension() != ".zip") target += ".zip";
    const auto profiles = backupAllProfiles_ ? profiles_ : std::vector<std::string>{layout_.profile};
    backupMade_ = std::make_shared<std::optional<std::filesystem::path>>();
    job_.Start(T("Back up saves"), true, [userdata = layout_.userdata, profiles, target, made = backupMade_](JobControl& control) {
        const auto result = BackUpAllSaves(userdata, profiles, target, control);
        *made = target;
        return T("Saves of ") + std::to_string(result.games) + (result.games == 1 ? T(" game") : T(" games")) +
               (result.profiles > 1 ? T(" from ") + std::to_string(result.profiles) + T(" profiles") : std::string()) + T(" in ") + ToUtf8(target);
    });
}

void LauncherApp::BoxArrow(ImVec2 at, float size, bool up, ImU32 ink) {
    auto* draw = ImGui::GetWindowDrawList();
    const float line = std::max(1.5f, size * 0.08f);
    const ImVec2 c(at.x + size * 0.5f, at.y + size * 0.5f);
    const float r = size * 0.5f;
    draw->AddRect(ImVec2(c.x - r * 0.85f, c.y - r * 0.05f), ImVec2(c.x + r * 0.85f, c.y + r * 0.85f), ink, r * 0.2f, 0, line);
    const float tip = up ? c.y - r * 0.95f : c.y + r * 0.45f;
    const float tail = up ? c.y + r * 0.45f : c.y - r * 0.95f;
    const float wing = up ? r * 0.38f : -r * 0.38f;
    draw->AddLine(ImVec2(c.x, tail), ImVec2(c.x, tip), ink, line);
    draw->AddLine(ImVec2(c.x - r * 0.38f, tip + wing), ImVec2(c.x, tip), ink, line);
    draw->AddLine(ImVec2(c.x + r * 0.38f, tip + wing), ImVec2(c.x, tip), ink, line);
}

void LauncherApp::DrawBackupCard() {
    const float s = scale_;
    const auto& style = ImGui::GetStyle();
    // How much there is, for the profile or for every profile: counted again when
    // the choice changes, or after a backup or restore.
    if ((!savesSummary_ || savesSummary_->all != backupAllProfiles_) && !savesCounter_.Running()) {
        const bool all = backupAllProfiles_;
        const auto profiles = all ? profiles_ : std::vector<std::string>{layout_.profile};
        savesCounter_.Start([all, profiles, userdata = layout_.userdata] { return SummaryCount{all, SummarizeSaves(userdata, profiles)}; });
        savesSummary_.reset();
    }
    if (auto counted = savesCounter_.Take()) savesSummary_ = *counted;

    CardBlock("backup", [&](float inner) {
        // What there is to back up, and when it last was.
        const std::string mine = T("This profile (") + layout_.profile + ")";
        const std::string all = T("All profiles (") + std::to_string(profiles_.size()) + ")";
        const char* labels[] = {mine.c_str(), all.c_str()};
        int scope = backupAllProfiles_ ? 1 : 0;
        if (Segmented("backup-scope", labels, 2, scope)) backupAllProfiles_ = scope == 1;
        ImGui::Spacing();
        std::string counted;
        if (!savesSummary_ || savesSummary_->all != backupAllProfiles_) {
            counted = T("Counting...");
        } else if (savesSummary_->summary.games == 0) {
            counted = backupAllProfiles_ ? T("No profile has saves yet") : T("This profile has no saves yet");
        } else {
            const auto& summary = savesSummary_->summary;
            counted = (summary.games == 1 ? std::string(T("1 game")) : Fmt(T("{0} games"), {std::to_string(summary.games)})) + "  \xC2\xB7  " + FormatBytes(summary.bytes);
            if (backupAllProfiles_) counted += "  \xC2\xB7  " + (summary.profiles == 1 ? std::string(T("1 profile")) : Fmt(T("{0} profiles"), {std::to_string(summary.profiles)}));
        }
        ImGui::TextUnformatted(counted.c_str());
        if (!settings_.lastBackupFile.empty()) {
            const auto file = FromUtf8(settings_.lastBackupFile);
            std::error_code error;
            const bool there = std::filesystem::exists(file, error);
            ImGui::TextColored(there ? Dim : Amber, "%s",
                               (T("Last backup: ") + LocalDate(settings_.lastBackupTime) + "  \xC2\xB7  " + ToUtf8(file.filename()) + (there ? "" : T(" (no longer there)"))).c_str());
            if (there) {
                ImGui::SameLine();
                if (ImGui::TextLink(T("Show"))) OpenPath(file.parent_path());
            }
        } else {
            ImGui::TextColored(Amber, "%s", T("No backup made yet"));
        }
        ImGui::Spacing();
        ImGui::Spacing();

        // The two things to do: back up, restore.
        const float gap = style.ItemSpacing.x * 1.5f;
        const float half = (inner - gap) * 0.5f;
        const float pad = 14.0f * s;
        const float textWidth = half - pad * 2;
        const char* backupNote = T("Every game's saves and trophies in one zip, a folder per profile and game. Keep it anywhere: another drive, a USB stick, the cloud.");
        const char* restoreNote = T("Puts saves back from a backup zip, the games you choose. What each game has now is kept in its own backups first, so a restore can be undone.");
        const float noteHeight = std::max(ImGui::CalcTextSize(backupNote, nullptr, false, textWidth).y, ImGui::CalcTextSize(restoreNote, nullptr, false, textWidth).y);
        const bool blocked = job_.Busy() || session_ != nullptr || Picker().IsOpen() || restoreReader_.Running();
        const auto tile = [&](const char* id, bool up, const char* title, const char* note, const char* button, bool primary) {
            bool pressed = false;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, WindowColor);
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
            ImGui::BeginChild(id, ImVec2(half, 0), ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
            const float icon = ImGui::GetFontSize() * 1.5f;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + icon * 1.5f, at.y + icon * 1.5f), ImGui::GetColorU32(Fade(Accent, 0.18f)), 8.0f * s);
            BoxArrow(ImVec2(at.x + icon * 0.25f, at.y + icon * 0.25f), icon, up, ImGui::GetColorU32(Accent));
            ImGui::SetCursorScreenPos(ImVec2(at.x + icon * 1.5f + 10.0f * s, at.y + (icon * 1.5f - ImGui::GetFontSize() * 1.15f) * 0.5f));
            ImGui::PushFont(nullptr, style.FontSizeBase * 1.15f);
            ImGui::TextUnformatted(title);
            ImGui::PopFont();
            ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + icon * 1.5f + 8.0f * s));
            const ImVec2 noteAt = ImGui::GetCursorScreenPos();
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + textWidth);
            ImGui::TextColored(Dim, "%s", note);
            ImGui::PopTextWrapPos();
            ImGui::SetCursorScreenPos(ImVec2(noteAt.x, noteAt.y + noteHeight + 12.0f * s));
            ImGui::BeginDisabled(blocked);
            if (primary) {
                pressed = PrimaryButton(button, ImVec2(textWidth, ImGui::GetFrameHeight() * 1.2f));
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, CardHover);
                pressed = ImGui::Button(button, ImVec2(textWidth, ImGui::GetFrameHeight() * 1.2f));
                ImGui::PopStyleColor();
            }
            ImGui::EndDisabled();
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
            return pressed;
        };
        if (tile("##backup-tile", true, T("Back up"), backupNote, T("Back up to a zip..."), true)) {
            std::string day = LocalDate(UnixNow()).substr(0, 10);
            backupPick_ = T("AnyPS5 saves ") + (backupAllProfiles_ ? std::string(T("all profiles")) : layout_.profile) + " " + day + ".zip";
            Picker().SaveFile(window_, &backupPick_, T("Zip archive"), "zip");
        }
        ImGui::SameLine(0, gap);
        if (tile("##restore-tile", false, T("Restore"), restoreNote, T("Restore from a zip..."), false)) {
            Picker().OpenFile(window_, &restorePick_, T("Zip archive"), "zip");
        }
        if (session_ != nullptr) {
            ImGui::TextColored(Dim, "%s", T("After the game closes: its saves are with it while it runs."));
        } else if (job_.Busy() && (job_.Title().rfind(T("Back up saves"), 0) == 0 || job_.Title().rfind(T("Restore saves"), 0) == 0)) {
            ImGui::TextColored(Dim, "%s", job_.Title().rfind(T("Back up saves"), 0) == 0 ? T("Backing up...") : T("Restoring..."));
        } else if (restoreReader_.Running()) {
            ImGui::TextColored(Dim, "%s", T("Reading the backup..."));
        }
    });
}

void LauncherApp::DrawRestoreDialog() {
    if (openRestore_) {
        ImGui::OpenPopup("###restore-saves");
        openRestore_ = false;
    }
    if (!restorePlan_) return;
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const float font = ImGui::GetFontSize();
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(font * 42.0f, viewport->WorkSize.x - 40.0f * s), 0));
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * s, 20.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * s);
    const bool open = ImGui::BeginPopupModal("###restore-saves", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar(2);
    if (!open) {
        restorePlan_.reset();
        return;
    }
    auto& plan = *restorePlan_;
    bool close = DialogHeader(T("Restore saves"), ToUtf8(plan.zip.filename()).c_str());
    ImGui::PushTextWrapPos(0.0f);
    int chosen = 0;
    if (!plan.error.empty()) {
        ImGui::TextColored(Red, "%s", (T("Can't restore from it: ") + plan.error).c_str());
    } else {
        std::error_code error;
        const auto written = std::filesystem::last_write_time(plan.zip, error);
        if (!error) {
            // The file's time on the system clock (GCC 12 has no clock_cast for file times).
            const auto onSystemClock = written - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now();
            const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(onSystemClock.time_since_epoch()).count();
            ImGui::TextColored(Dim, "%s", (T("Made ") + LocalDate(seconds)).c_str());
        }
        ImGui::TextColored(Dim, "%s", T("Each game you choose gets the backup's saves and trophies. What it has now is kept in its own backups first."));
        ImGui::Dummy(ImVec2(0, 4.0f * s));

        // The games, a group per profile in the zip.
        const float listHeight = std::min(font * 20.0f, static_cast<float>(plan.games.size() + plan.into.size()) * ImGui::GetFrameHeightWithSpacing() + static_cast<float>(plan.into.size()) * 6.0f * s + style.WindowPadding.y * 2);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, Card);
        BeginPadBody("##restore-games", ImVec2(0, listHeight), ImGuiChildFlags_AlwaysUseWindowPadding);
        std::string current;
        for (std::size_t index = 0; index < plan.games.size(); ++index) {
            const auto& game = plan.games[index];
            ImGui::PushID(static_cast<int>(index));
            if (game.profile != current) {
                current = game.profile;
                if (index > 0) ImGui::Dummy(ImVec2(0, 6.0f * s));
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted((T("Profile ") + game.profile).c_str());
                ImGui::SameLine();
                ImGui::TextColored(Dim, "%s", T("into"));
                ImGui::SameLine();
                // Into which profile here: an existing one, or a new one of the zip's name.
                auto& into = plan.into[game.profile];
                ImGui::SetNextItemWidth(font * 11.0f);
                const bool exists = std::find(profiles_.begin(), profiles_.end(), into) != profiles_.end();
                const std::string shown = exists ? into : into + T(" (new)");
                if (ImGui::BeginCombo("##into", shown.c_str())) {
                    for (const auto& profile : profiles_) {
                        if (ImGui::Selectable(profile.c_str(), profile == into)) into = profile;
                    }
                    if (std::find(profiles_.begin(), profiles_.end(), game.profile) == profiles_.end()) {
                        if (ImGui::Selectable((game.profile + T(" (new)")).c_str(), into == game.profile)) into = game.profile;
                    }
                    ImGui::EndCombo();
                }
                // All or none of the profile's games.
                ImGui::SameLine();
                bool every = true;
                for (std::size_t other = 0; other < plan.games.size(); ++other) {
                    if (plan.games[other].profile == game.profile && !plan.chosen[other]) every = false;
                }
                if (ImGui::TextLink(every ? T("None") : T("All"))) {
                    for (std::size_t other = 0; other < plan.games.size(); ++other) {
                        if (plan.games[other].profile == game.profile) plan.chosen[other] = !every;
                    }
                }
            }
            bool on = plan.chosen[index];
            // The game's name from the library, when it's there.
            std::string name = game.serial;
            for (const auto& entry : result_.games) {
                if (entry.metadata.titleId == game.serial && !entry.metadata.name.empty()) {
                    name = entry.metadata.name;
                    break;
                }
            }
            if (ImGui::Checkbox(("##game" + std::to_string(index)).c_str(), &on)) plan.chosen[index] = on;
            ImGui::SameLine();
            ImGui::TextUnformatted(name.c_str());
            ImGui::SameLine();
            std::string facts = name != game.serial ? game.serial + "  \xC2\xB7  " : std::string();
            facts += game.saves && game.trophies ? T("saves and trophies") : game.saves ? T("saves") : T("trophies");
            facts += "  \xC2\xB7  " + FormatBytes(game.size);
            ImGui::TextColored(Dim, "%s", facts.c_str());
            if (plan.chosen[index]) ++chosen;
            ImGui::PopID();
        }
        EndPadBody();
        ImGui::PopStyleColor();
        if (job_.Busy()) ImGui::TextColored(Amber, "%s", T("Another task is running; restore when it ends."));
        if (session_ != nullptr) ImGui::TextColored(Amber, "%s", T("After the game closes: its saves are with it while it runs."));
    }
    ImGui::PopTextWrapPos();

    ImGui::Dummy(ImVec2(0, 10.0f * s));
    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    const std::string go = chosen == 1 ? std::string(T("Restore 1 game")) : Fmt(T("Restore {0} games"), {std::to_string(chosen)});
    const float buttonWidth = std::max(font * 8.0f, ImGui::CalcTextSize(go.c_str()).x + style.FramePadding.x * 4);
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - style.WindowPadding.x - buttonWidth * 2.0f - style.ItemSpacing.x);
    if (ImGui::Button(T("Cancel"), FitLabel(T("Cancel"), ImVec2(buttonWidth, buttonHeight))) || BackPressed()) close = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(chosen == 0 || job_.Busy() || session_ != nullptr || !plan.error.empty());
    if (PrimaryButton(go.c_str(), ImVec2(buttonWidth, buttonHeight))) {
        std::vector<RestoreChoice> choices;
        for (std::size_t index = 0; index < plan.games.size(); ++index) {
            if (plan.chosen[index]) choices.push_back({plan.games[index], plan.into[plan.games[index].profile]});
        }
        StartRestore(plan.zip, std::move(choices));
        close = true;
    }
    ImGui::EndDisabled();
    if (close) {
        ImGui::CloseCurrentPopup();
        restorePlan_.reset();
    }
    ImGui::EndPopup();
}

void LauncherApp::StartRestore(std::filesystem::path zip, std::vector<RestoreChoice> choices) {
    if (job_.Busy() || session_) return;
    restoreDone_ = true;
    job_.Start(T("Restore saves"), true, [userdata = layout_.userdata, zip, choices](JobControl& control) {
        const int restored = RestoreFromBackup(userdata, zip, choices, control);
        return restored == 1 ? std::string(T("Restored the saves of 1 game; what it had is in its backups"))
                             : Fmt(T("Restored the saves of {0} games; what they had is in their backups"), {std::to_string(restored)});
    });
}

void LauncherApp::StartConvertSelf(const GameEntry& game) {
    const auto folder = game.location;
    const auto zip = OriginalsZipFor(game, layout_.library);
    const auto* title = TitleFor(game.metadata.titleId);
    auto extraFolders = title != nullptr ? ModuleDirectories(*title) : std::vector<std::string>{};
    extraFolders.insert(extraFolders.end(), game.moduleDirs.begin(), game.moduleDirs.end());
    const auto executables = title != nullptr ? title->executables : std::vector<std::string>{};
    job_.Start(T("SELF to ELF: ") + game.metadata.name, true, [folder, zip, extraFolders, executables](JobControl& control) mutable {
        // Every folder the game keeps modules in, looked for now rather than at each scan.
        FolderPackage package(folder);
        for (auto& found : FindModuleDirectories(package)) extraFolders.push_back(std::move(found));
        const auto moduleFolders = ModuleFolders(extraFolders);  // drops repeats
        const auto result = ConvertGameSelfFiles(folder, zip, moduleFolders, executables, control);
        std::vector<std::string> done;
        if (result.eboot) done.push_back("eboot.bin");
        if (result.modules > 0) done.push_back(std::to_string(result.modules) + (result.modules == 1 ? T(" module") : T(" modules")));
        std::string text;
        for (const auto& part : done) text += (text.empty() ? T("Converted ") : T(" and ")) + part;
        if (result.migrated > 0) text += (text.empty() ? T("Moved ") : T("; moved ")) + std::to_string(result.migrated) + T(" older .self backups into the zip");
        std::string refused;
        for (const auto& item : result.refused) refused += (refused.empty() ? "" : "; ") + item;
        if (text.empty()) throw std::runtime_error(refused.empty() ? T("nothing to convert") : T("nothing converted: ") + refused);
        text += T(". Originals with MD5 in ") + ToUtf8(zip);
        if (!refused.empty()) text += T(". Not converted: ") + refused;
        return text;
    });
}

void LauncherApp::StartRestoreOriginals(const GameEntry& game) {
    const auto folder = game.location;
    const auto zip = OriginalsZipFor(game, layout_.library);
    job_.Start(T("Restore originals: ") + game.metadata.name, true, [folder, zip](JobControl& control) {
        const int count = RestoreOriginals(folder, zip, control);
        return T("Restored ") + std::to_string(count) + (count == 1 ? T(" file") : T(" files")) + T(", each matching its MD5; deleted ") + ToUtf8(zip.filename());
    });
}

void LauncherApp::StartExtract(const GameEntry& game, std::filesystem::path output) {
    const auto archive = game.location;
    const auto prefix = game.innerPrefix;
    job_.Start(T(".zar to folder: ") + game.metadata.name, true, [=](JobControl& control) {
        ExtractZarToFolder(archive, prefix, output, control);
        return T("Extracted and checked: ") + ToUtf8(output);
    });
}

std::filesystem::path LauncherApp::PackageFolder(const PackageInfo& info) const {
    if (info.platform == PackagePlatform::Ps4 && !settings_.ps4GamesFolder.empty()) return FromUtf8(settings_.ps4GamesFolder);
    return FromUtf8(settings_.gamesFolder);
}

std::filesystem::path LauncherApp::PackageOutput(const PackageInfo& info, bool asZar) const {
    return PackageFolder(info) / FromUtf8(info.titleId) / (asZar ? "app0.zar" : "app0");
}

void LauncherApp::StartPackageInstall(const PackageCheck& check, bool asZar) {
    const auto path = check.path;
    const auto output = PackageOutput(check.info, asZar);
    selectAfterScan_ = ToUtf8(output);
    job_.Start(T("Install ") + check.info.title, true, [=](JobControl& control) {
        InstallPackage(path, output, asZar, control);
        return T("Installed to ") + ToUtf8(output);
    });
}

const GameEntry* LauncherApp::DlcGame(const PackageInfo& info) const {
    const auto fits = [&](const GameEntry& game) { return !game.home.empty() && game.metadata.titleId == info.titleId; };
    if (const auto* window = DlcWindowGame(); window != nullptr && fits(*window)) return window;
    if (const auto* selected = SelectedGame(); selected != nullptr && fits(*selected)) return selected;
    for (const auto& game : result_.games) {
        if (fits(game)) return &game;
    }
    return nullptr;
}

bool LauncherApp::IsKeptPackage(const PackageCheck& check) const {
    std::error_code error;
    return std::filesystem::equivalent(check.path.parent_path(), KeptDlcFolder(layout_.userdata, check.info.titleId), error) && !error;
}

void LauncherApp::StartDlcInstall(const PackageCheck& check, const GameEntry& game) {
    jobSerial_ = game.metadata.titleId;
    jobLocation_ = ToUtf8(game.location);
    const auto name = check.info.title.empty() ? DlcLabel(check.info.contentId) : check.info.title;
    job_.Start(T("Install ") + name, true, [path = check.path, home = game.home, name, gameName = game.metadata.name, userdata = layout_.userdata,
                                           keep = settings_.keepDlcPackages && !IsKeptPackage(check)](JobControl& control) {
        InstallDlc(path, home, control);
        auto text = Fmt(T("{0} is installed for {1}"), {name, gameName});
        if (!keep) return text;
        // The add-on is in place by now: a copy that fails or is cancelled doesn't undo it.
        try {
            KeepDlcPackage(path, userdata, control);
            text += T(", and its package is kept");
        } catch (const Cancelled&) {
            text += T("; its package wasn't kept");
        } catch (const std::exception& failure) {
            text += T("; its package wasn't kept") + (": " + ReadableText(failure.what()));
        }
        return text;
    });
}

void LauncherApp::DrawPackageDialog() {
    if (openPackageDialog_) {
        ImGui::OpenPopup("###install-package");
        openPackageDialog_ = false;
    }
    if (!packageCheck_) return;
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const float font = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(std::min(font * 34.0f, ImGui::GetMainViewport()->WorkSize.x - 40.0f * s), 0));
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * s, 20.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * s);
    const bool open = ImGui::BeginPopupModal("###install-package", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar(2);
    if (!open) {
        packageCheck_.reset();
        return;
    }
    const auto& check = *packageCheck_;
    const auto& info = check.info;
    bool close = DialogHeader(T("Install a package"), ToUtf8(check.path.filename()).c_str());
    std::string problem = check.error.empty() ? std::string(info.problem.empty() ? "" : T(info.problem.c_str())) : check.error;
    const auto* dlcGame = info.IsDlc() ? DlcGame(info) : nullptr;
    if (problem.empty() && info.IsDlc() && dlcGame == nullptr) problem = Fmt(T("its game ({0}) isn't installed; install the game first"), {info.titleId});
    if (problem.empty() && !info.IsDlc() && PackageFolder(info).empty()) problem = T("set a games folder in Settings first");

    if (check.error.empty()) {
        // The game: its icon, name and facts.
        const float side = font * 5.0f;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        auto* draw = ImGui::GetWindowDrawList();
        SDL_Texture* texture = info.icon.empty() ? nullptr : icons_->Get(check.path, info.icon);
        if (texture != nullptr) {
            draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), at, ImVec2(at.x + side, at.y + side), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 10.0f * s);
        } else {
            draw->AddRectFilled(at, ImVec2(at.x + side, at.y + side), ImGui::GetColorU32(Placeholder), 10.0f * s);
        }
        ImGui::Dummy(ImVec2(side, side));
        ImGui::SameLine(0, 16.0f * s);
        ImGui::BeginGroup();
        ImGui::PushFont(nullptr, style.FontSizeBase * 1.2f);
        const auto label = info.IsDlc() ? DlcLabel(info.contentId) : std::string();
        ImGui::TextUnformatted(!info.title.empty() ? info.title.c_str() : !label.empty() ? label.c_str() : T("Unknown game"));
        ImGui::PopFont();
        std::string facts = info.platform == PackagePlatform::Ps4 ? "PS4" : info.platform == PackagePlatform::Ps5 ? "PS5" : T("Unknown");
        if (!info.titleId.empty()) facts += "  \xC2\xB7  " + info.titleId;
        if (!info.version.empty()) facts += "  \xC2\xB7  v" + info.version;
        if (info.IsDlc()) facts += std::string("  \xC2\xB7  ") + T("Add-on (DLC)");
        ImGui::TextColored(Dim, "%s", facts.c_str());
        if (info.installSize > 0) ImGui::TextColored(Dim, "%s", Fmt(T("{0} in {1} files"), {FormatBytes(info.installSize), std::to_string(info.fileCount)}).c_str());
        if (info.platform != PackagePlatform::Unknown) {
            ImGui::TextColored(info.fake ? Green : Amber, "%s", info.fake ? T("Fake (homebrew) package") : T("Retail package"));
        }
        ImGui::EndGroup();
        ImGui::Dummy(ImVec2(0, 8.0f * s));
    }

    ImGui::PushTextWrapPos(0.0f);
    bool canInstall = problem.empty();
    if (!problem.empty()) {
        ImGui::TextColored(Red, "%s", (T("Can't install: ") + problem).c_str());
    } else if (dlcGame != nullptr) {
        // An add-on goes beside its game's files; there is nothing to choose.
        ImGui::TextUnformatted(Fmt(T("For {0}"), {dlcGame->metadata.name}).c_str());
        ImGui::TextColored(Dim, "%s", (T("Installs to ") + ToUtf8(dlcGame->home)).c_str());
        if (check.dlcHome != dlcGame->home) {
            packageCheck_->dlcHome = dlcGame->home;
            packageCheck_->replaces = false;
            try {
                for (const auto& dlc : ReadDlc(dlcGame->home)) packageCheck_->replaces |= dlc.label == DlcLabel(info.contentId);
            } catch (const std::exception&) {  // Install says what is wrong with the list
            }
        }
        if (check.replaces) ImGui::TextColored(Amber, "%s", T("This add-on is installed already: it is replaced."));
        if (!IsKeptPackage(check)) {
            std::error_code error;
            const auto size = std::filesystem::file_size(check.path, error);
            const auto label = error ? std::string(T("Keep a copy of the package")) : Fmt(T("Keep a copy of the package ({0})"), {FormatBytes(size)});
            if (ImGui::Checkbox((label + "###keep-package").c_str(), &settings_.keepDlcPackages)) {
                try {
                    SaveSettings(settingsFile_, settings_);
                } catch (const std::exception&) {  // it still counts for this install
                }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Fmt(T("In {0}. You can then install it again from the DLC window, after removing it or losing the game's folder."), {ToUtf8(KeptDlcFolder(layout_.userdata, info.titleId))}).c_str());
        }
        if (job_.Busy() || session_ != nullptr) {
            ImGui::TextColored(Amber, "%s", job_.Busy() ? T("Another task is running; install when it ends.") : T("Stop the game first"));
            canInstall = false;
        }
    } else {
        // How to install it.
        ImGui::TextUnformatted(T("Install as"));
        const float half = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) * 0.5f;
        const auto choice = [&](const char* id, const char* title, const char* note, bool chosen) {
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float height = font * 3.4f;
            const bool pressed = ImGui::InvisibleButton(id, ImVec2(half, height), ImGuiButtonFlags_EnableNav);
            const bool hovered = ImGui::IsItemHovered();
            auto* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(start, ImVec2(start.x + half, start.y + height), ImGui::GetColorU32(hovered ? CardHover : Card), 10.0f * s);
            draw->AddRect(start, ImVec2(start.x + half, start.y + height), ImGui::GetColorU32(chosen ? Accent : ImGui::GetStyle().Colors[ImGuiCol_Border]), 10.0f * s, 0, chosen ? 2.0f * s : 1.0f);
            // A radio dot.
            const ImVec2 dot(start.x + font * 1.0f, start.y + font * 1.05f);
            draw->AddCircle(dot, font * 0.38f, ImGui::GetColorU32(chosen ? Accent : Dim), 0, 1.5f * s);
            if (chosen) draw->AddCircleFilled(dot, font * 0.2f, ImGui::GetColorU32(Accent));
            draw->AddText(ImVec2(start.x + font * 1.8f, start.y + font * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), title);
            draw->AddText(ImVec2(start.x + font * 1.8f, start.y + font * 1.75f), ImGui::GetColorU32(Dim), Elide(note, half - font * 2.2f).c_str());
            return pressed;
        };
        if (choice("##as-zar", T(".zar archive"), T("One compressed file"), packageAsZar_)) packageAsZar_ = true;
        ImGui::SameLine();
        if (choice("##as-folder", T("Folder"), T("The game's files as they are"), !packageAsZar_)) packageAsZar_ = false;
        ImGui::Dummy(ImVec2(0, 4.0f * s));
        const auto output = PackageOutput(info, packageAsZar_);
        ImGui::TextColored(Dim, "%s", (T("Installs to ") + ToUtf8(output)).c_str());
        // The <serial> folder may be there already (an empty one, say): only a game in it,
        // as app0 or app0.zar, or a file of that name is in the way.
        std::error_code error;
        const auto folder = output.parent_path();
        const auto present = [&](const std::filesystem::path& path) { return std::filesystem::exists(std::filesystem::symlink_status(path, error)); };
        std::filesystem::path taken;
        if (present(folder) && !std::filesystem::is_directory(std::filesystem::symlink_status(folder, error))) taken = folder;
        else if (present(folder / "app0")) taken = folder / "app0";
        else if (present(folder / "app0.zar")) taken = folder / "app0.zar";
        if (!taken.empty()) {
            ImGui::TextColored(Red, "%s", Fmt(T("{0} exists already: move or rename it first."), {ToUtf8(taken)}).c_str());
            canInstall = false;
        } else {
            for (const auto& game : result_.games) {
                if (game.metadata.titleId != info.titleId) continue;
                ImGui::TextColored(Amber, "%s", Fmt(T("{0} is in your library already ({1})."), {info.titleId, ToUtf8(game.location)}).c_str());
                break;
            }
        }
        if (job_.Busy()) {
            ImGui::TextColored(Amber, "%s", T("Another task is running; install when it ends."));
            canInstall = false;
        }
    }
    ImGui::PopTextWrapPos();

    ImGui::Dummy(ImVec2(0, 10.0f * s));
    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    const float buttonWidth = font * 8.0f;
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - style.WindowPadding.x - buttonWidth * 2.0f - style.ItemSpacing.x);
    if (ImGui::Button(T("Cancel"), FitLabel(T("Cancel"), ImVec2(buttonWidth, buttonHeight))) || BackPressed()) close = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(!canInstall);
    if (PrimaryButton(T("Install"), ImVec2(buttonWidth, buttonHeight))) {
        if (dlcGame != nullptr) StartDlcInstall(check, *dlcGame);
        else StartPackageInstall(check, packageAsZar_);
        close = true;
    }
    ImGui::EndDisabled();
    if (close) {
        ImGui::CloseCurrentPopup();
        packageCheck_.reset();
    }
    ImGui::EndPopup();
}

void LauncherApp::StartCheckFiles(const GameEntry& game, bool fingerprintZar) {
    const std::string title = game.metadata.name;
    checkResult_ = std::make_shared<std::optional<FilesCheck>>();
    jobLocation_ = ToUtf8(game.location);
    job_.Start((fingerprintZar ? T("Fingerprint: ") : T("Check files: ")) + title, true,
               [game, title, fingerprintZar, library = layout_.library, result = checkResult_](JobControl& control) {
        // The files inside a .zar, read only when asked after its check.
        FilesCheck check{title, game,
                         fingerprintZar ? FingerprintZar(game.location, game.innerPrefix, FingerprintFolderFor(game, library),
                                                         {game.metadata.titleId, game.metadata.contentVersion}, control)
                                        : CheckGameFiles(game, library, control)};
        const auto& report = check.report;
        std::string message;
        if (report.problems.size() == 1) message = T("1 problem found");
        else if (!report.problems.empty()) message = Fmt(T("{0} problems found"), {std::to_string(report.problems.size())});
        else if (report.changes.size() == 1) message = T("Nothing damaged; 1 file changed since the last check");
        else if (!report.changes.empty()) message = Fmt(T("Nothing damaged; {0} files changed since the last check"), {std::to_string(report.changes.size())});
        else message = T("Nothing damaged");
        *result = std::move(check);
        return message;
    });
}

void LauncherApp::DrawFilesCheck() {
    if (openFilesCheck_) {
        ImGui::OpenPopup("###files-check");
        openFilesCheck_ = false;
    }
    if (!filesCheck_) return;
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const float font = ImGui::GetFontSize();
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(font * 40.0f, viewport->WorkSize.x - 40.0f * s), 0));
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * s, 20.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * s);
    const bool open = ImGui::BeginPopupModal("###files-check", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar(2);
    if (!open) {
        filesCheck_.reset();
        return;
    }
    const auto& check = *filesCheck_;
    const auto& report = check.report;
    bool close = DialogHeader(T("Check files"), check.title.c_str());
    ImGui::PushTextWrapPos(0.0f);

    // The verdict first.
    std::string read = report.archive ? Fmt(T("Read {0}: the whole .zar."), {FormatBytes(report.bytes)})
                                      : Fmt(T("Read {0} in {1} files."), {FormatBytes(report.bytes), std::to_string(report.files)});
    if (report.problems.empty()) {
        ImGui::TextColored(Green, "%s", report.archive ? T("The .zar matches the SHA-256 stored in it: nothing is damaged or changed.")
                                        : report.zarContents ? T("Every file in the .zar reads to the end, and eboot.bin, sce_sys and the modules look right.")
                                                             : T("Every file reads to the end, and eboot.bin, sce_sys and the modules look right."));
    } else {
        ImGui::TextColored(Red, "%s", report.problems.size() == 1 ? T("1 problem found.") : Fmt(T("{0} problems found."), {std::to_string(report.problems.size())}).c_str());
    }
    ImGui::TextColored(Dim, "%s", read.c_str());
    if (!report.archive) {
        if (report.firstCheck) {
            ImGui::TextColored(Dim, "%s", T("No fingerprint of these files before: it is saved now, so the next check lists what changed."));
        } else if (report.changes.empty()) {
            ImGui::TextColored(Dim, "%s", (T("No file changed since the last check") + (report.lastCheck ? " (" + LocalDate(*report.lastCheck) + ")." : std::string("."))).c_str());
        }
        if (!report.fingerprintSaved) ImGui::TextColored(Amber, "%s", T("A file couldn't be read, so the fingerprint from the last check was kept."));
        if (!report.fingerprint.empty()) ImGui::TextColored(Dim, "%s", (T("Fingerprint: ") + ToUtf8(report.fingerprint)).c_str());
    }

    // Then each finding.
    const auto text = [](const FileFinding& finding) -> std::string {
        const std::string where = finding.path.empty() ? std::string() : finding.path + ": ";
        const std::string detail = finding.detail.empty() ? std::string() : " (" + finding.detail + ")";
        switch (finding.kind) {
        case FileFinding::Kind::ArchiveDamaged: return T("The .zar is damaged") + detail;
        case FileFinding::Kind::ArchiveChanged: return T("The .zar doesn't match its SHA-256: some of it is damaged or was changed");
        case FileFinding::Kind::Unreadable: return where + T("can't be read") + detail;
        case FileFinding::Kind::NoEboot: return T("eboot.bin is missing");
        case FileFinding::Kind::NotExecutable: return where + T("isn't an ELF or SELF file");
        case FileFinding::Kind::StillEncrypted: return where + T("its code is still encrypted") + detail;
        case FileFinding::Kind::NoParam: return T("sce_sys has no param.json or param.sfo");
        case FileFinding::Kind::Missing: return where + T("gone");
        case FileFinding::Kind::Changed: return where + T("changed");
        case FileFinding::Kind::Added: return where + T("new");
        }
        return where;
    };
    const bool any = !report.problems.empty() || !report.changes.empty();
    if (any) {
        ImGui::Dummy(ImVec2(0, 6.0f * s));
        const float lines = static_cast<float>(report.problems.size() + report.changes.size() + (report.changes.empty() ? 0 : 1));
        const float height = std::min(lines * ImGui::GetTextLineHeightWithSpacing() + style.WindowPadding.y * 2.0f, font * 16.0f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, Card);
        ImGui::BeginChild("##findings", ImVec2(0, height), ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PushTextWrapPos(0.0f);
        for (const auto& finding : report.problems) ImGui::TextColored(Red, "%s", text(finding).c_str());
        if (!report.changes.empty()) {
            ImGui::TextColored(Amber, "%s", (Fmt(T("Changed since the last check{0}:"), {report.lastCheck ? " (" + LocalDate(*report.lastCheck) + ")" : std::string()})).c_str());
            for (const auto& finding : report.changes) ImGui::TextUnformatted(("  " + text(finding)).c_str());
        }
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        ImGui::PopStyleColor();
        if (!report.changes.empty()) {
            ImGui::TextColored(Dim, "%s", T("Converting SELF to ELF, installing or patching a game changes its files too. These are now the files the next check compares with."));
        }
    }
    ImGui::PopTextWrapPos();

    // A sound .zar: its files can get a fingerprint too, if wanted.
    const bool offerFingerprint = report.archive && report.problems.empty();
    if (offerFingerprint) {
        ImGui::Dummy(ImVec2(0, 6.0f * s));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(T("Save a fingerprint of the files inside it?"));
        ImGui::TextColored(Dim, "%s", (T("Reads every file in the .zar once more and saves their SHA-256, with ELF or SELF for each executable, in ") +
                                       ToUtf8(FingerprintFolderFor(check.game, layout_.library)) +
                                       T(". A folder made from this .zar, or packed into it, is then checked against it."))
                                          .c_str());
        ImGui::PopTextWrapPos();
    }

    ImGui::Dummy(ImVec2(0, 10.0f * s));
    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    const float buttonWidth = font * 9.0f;
    if (offerFingerprint) {
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - style.WindowPadding.x - buttonWidth * 2.0f - style.ItemSpacing.x);
        if (ImGui::Button(T("Not now"), FitLabel(T("Not now"), ImVec2(buttonWidth, buttonHeight))) || BackPressed()) close = true;
        ImGui::SameLine();
        ImGui::BeginDisabled(job_.Busy());
        if (PrimaryButton(T("Save fingerprint"), ImVec2(buttonWidth, buttonHeight))) {
            const auto game = check.game;
            close = true;
            StartCheckFiles(game, true);
        }
        ImGui::EndDisabled();
    } else {
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - style.WindowPadding.x - buttonWidth);
        if (PrimaryButton(T("Close"), ImVec2(buttonWidth, buttonHeight)) || BackPressed()) close = true;
    }
    if (close) {
        ImGui::CloseCurrentPopup();
        filesCheck_.reset();
    }
    ImGui::EndPopup();
}

void LauncherApp::StartPack(const GameEntry& game, std::filesystem::path output) {
    const auto folder = game.location;
    job_.Start(T("Folder to .zar: ") + game.metadata.name, true, [=](JobControl& control) {
        PackFolderToZar(folder, output, control);
        return T("Packed and checked: ") + ToUtf8(output);
    });
}

void LauncherApp::DrawSearchField(float width, float height) {
    SearchField("##search", search_, T("Search games by name or serial"), width, height);
}

void LauncherApp::SearchField(const char* id, std::string& text, const char* hint, float width, float height) {
    ImGui::PushID(id);
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const float glyph = ImGui::GetFontSize() * 0.9f;
    const float padX = height * 0.42f + glyph + 6.0f * s;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, height * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padX, (height - ImGui::GetFontSize()) * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, style.Colors[ImGuiCol_Button]);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, style.Colors[ImGuiCol_ButtonHovered]);
    ImGui::SetNextItemWidth(width);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::SetNextItemAllowOverlap();
    ImGui::InputTextWithHint("##field", hint, &text);
    const bool focused = ImGui::IsItemActive();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    auto* draw = ImGui::GetWindowDrawList();
    if (focused) draw->AddRect(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(Fade(Accent, 0.8f)), height * 0.5f, 0, 1.5f * s);
    // The magnifier: a ring and a handle.
    const ImU32 ink = ImGui::GetColorU32(focused ? Accent : Dim);
    const float r = glyph * 0.34f;
    const ImVec2 c(at.x + height * 0.42f + r, at.y + height * 0.5f - r * 0.25f);
    draw->AddCircle(c, r, ink, 0, 1.6f * s);
    draw->AddLine(ImVec2(c.x + r * 0.72f, c.y + r * 0.72f), ImVec2(c.x + r * 1.65f, c.y + r * 1.65f), ink, 1.8f * s);
    if (!text.empty()) {
        // A round x that empties the field.
        const float size = height * 0.62f;
        ImGui::SetCursorScreenPos(ImVec2(at.x + width - size - (height - size) * 0.5f, at.y + (height - size) * 0.5f));
        if (ImGui::InvisibleButton("##clear-search", ImVec2(size, size))) text.clear();
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) ImGui::SetTooltip("%s", T("Clear"));
        const ImVec2 b = ImGui::GetItemRectMin();
        const ImVec2 m(b.x + size * 0.5f, b.y + size * 0.5f);
        if (hovered) draw->AddCircleFilled(m, size * 0.5f, ImGui::GetColorU32(ImGuiCol_ButtonHovered));
        const float k = size * 0.2f;
        const ImU32 x = ImGui::GetColorU32(hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled);
        draw->AddLine(ImVec2(m.x - k, m.y - k), ImVec2(m.x + k, m.y + k), x, 1.6f * s);
        draw->AddLine(ImVec2(m.x + k, m.y - k), ImVec2(m.x - k, m.y + k), x, 1.6f * s);
        // The field is the last item again, so SameLine() lines up with it, not with the x.
        ImGui::SetCursorScreenPos(at);
        ImGui::Dummy(ImVec2(width, height));
    }
    ImGui::PopID();
}

float LauncherApp::ProfileSelectorWidth() const {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float avatar = ImGui::GetFrameHeight() * 1.2f - 8.0f * scale;
    const float nameWidth = std::min(ImGui::CalcTextSize(layout_.profile.c_str()).x, ImGui::GetFontSize() * 9);
    return 4.0f * scale + avatar + 8.0f * scale + nameWidth + 10.0f * scale + ImGui::GetFontSize() * 0.6f + 12.0f * scale;
}

void LauncherApp::DrawProfileSelector() {
    const auto& style = ImGui::GetStyle();
    const float scale = style.FontScaleDpi;
    const float height = ImGui::GetFrameHeight() * 1.2f;
    const float avatar = height - 8.0f * scale;
    const float nameWidth = std::min(ImGui::CalcTextSize(layout_.profile.c_str()).x, ImGui::GetFontSize() * 9);
    const float width = ProfileSelectorWidth();
    const bool locked = session_ != nullptr;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(locked);
    const bool pressed = ImGui::InvisibleButton("profile", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    ImGui::EndDisabled();
    if (tvOn_) HomeSpotHere(HomeRow::Tabs);
    const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    if (hovered) ImGui::SetTooltip("%s", locked ? T("The profile can't change while a game runs") : T("Profile: saves, trophies, controls and language"));
    if ((pressed || std::exchange(openProfileMenu_, false)) && !locked) ImGui::OpenPopup("profile-menu");
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end(at.x + width, at.y + height);
    const bool open = ImGui::IsPopupOpen("profile-menu");
    draw->AddRectFilled(at, end, ImGui::GetColorU32(open ? style.Colors[ImGuiCol_ButtonActive] : hovered && !locked ? style.Colors[ImGuiCol_ButtonHovered] : style.Colors[ImGuiCol_Button]),
                       height * 0.5f);
    if (focused) draw->AddRect(ImVec2(at.x - 2.0f * scale, at.y - 2.0f * scale), ImVec2(end.x + 2.0f * scale, end.y + 2.0f * scale), ImGui::GetColorU32(Accent), height * 0.5f + 2.0f * scale, 0, 2.0f * scale);
    DrawProfileAvatar(layout_.profile, ImVec2(at.x + 4.0f * scale, at.y + 4.0f * scale), avatar);
    const ImU32 ink = ImGui::GetColorU32(locked ? style.Colors[ImGuiCol_TextDisabled] : style.Colors[ImGuiCol_Text]);
    const float textX = at.x + 4.0f * scale + avatar + 8.0f * scale;
    draw->AddText(ImVec2(textX, at.y + (height - ImGui::GetFontSize()) * 0.5f), ink, Elide(layout_.profile, nameWidth).c_str());
    Chevron(ImVec2(end.x - 12.0f * scale - ImGui::GetFontSize() * 0.3f, at.y + height * 0.5f), ImGui::GetFontSize() * 0.28f, ImGui::GetColorU32(Dim));
    // The menu opens under it, its right edge on the button's (it sits at the window's right).
    ImGui::SetNextWindowPos(ImVec2(end.x, end.y + 4.0f * scale), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, 8.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 12.0f * scale);
    if (ImGui::BeginPopup("profile-menu")) {
        ImGui::TextColored(Dim, "%s", T("Profiles"));
        const float row = ImGui::GetFrameHeight() * 1.25f;
        const float menuWidth = std::max(ImGui::GetFontSize() * 14, width);
        auto names = profiles_;
        if (std::find(names.begin(), names.end(), layout_.profile) == names.end()) names.insert(names.begin(), layout_.profile);
        std::string chosen;
        bool create = false;
        // kind: 0 a profile, 1 "new" (plus), 2 "edit" (pencil).
        const auto item = [&](const std::string& id, const std::string& label, bool current, int kind) {
            const ImVec2 rowAt = ImGui::GetCursorScreenPos();
            const bool clicked = ImGui::Selectable(("##" + id).c_str(), false, ImGuiSelectableFlags_None, ImVec2(menuWidth, row));
            const float size = row - 8.0f * scale;
            if (kind != 0) {
                auto* menuDraw = ImGui::GetWindowDrawList();
                const ImVec2 c(rowAt.x + 4.0f * scale + size * 0.5f, rowAt.y + row * 0.5f);
                const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
                menuDraw->AddCircle(c, size * 0.5f - 1.0f, ImGui::GetColorU32(Dim), 0, 1.2f * scale);
                if (kind == 1) {
                    menuDraw->AddLine(ImVec2(c.x - size * 0.22f, c.y), ImVec2(c.x + size * 0.22f, c.y), ink, 1.6f * scale);
                    menuDraw->AddLine(ImVec2(c.x, c.y - size * 0.22f), ImVec2(c.x, c.y + size * 0.22f), ink, 1.6f * scale);
                } else {
                    // A pencil, tip at the bottom left.
                    const float k = size * 0.2f;
                    menuDraw->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k * 0.9f, c.y - k * 0.9f), ink, 3.2f * scale);
                    menuDraw->AddTriangleFilled(ImVec2(c.x - k * 1.25f, c.y + k * 1.25f), ImVec2(c.x - k * 1.15f, c.y + k * 0.55f), ImVec2(c.x - k * 0.55f, c.y + k * 1.15f), ink);
                }
            } else {
                DrawProfileAvatar(label, ImVec2(rowAt.x + 4.0f * scale, rowAt.y + 4.0f * scale), size);
            }
            auto* menuDraw = ImGui::GetWindowDrawList();
            menuDraw->AddText(ImVec2(rowAt.x + 4.0f * scale + size + 10.0f * scale, rowAt.y + (row - ImGui::GetFontSize()) * 0.5f),
                              ImGui::GetColorU32(current ? Accent : style.Colors[ImGuiCol_Text]), label.c_str());
            if (current) {
                // A check mark at the right.
                const float x = rowAt.x + menuWidth - 14.0f * scale;
                const float y = rowAt.y + row * 0.5f;
                const float k = ImGui::GetFontSize() * 0.3f;
                const ImVec2 check[3] = {ImVec2(x - k * 1.4f, y), ImVec2(x - k * 0.5f, y + k * 0.9f), ImVec2(x + k * 0.9f, y - k * 0.8f)};
                menuDraw->AddPolyline(check, 3, ImGui::GetColorU32(Accent), ImDrawFlags_None, 2.0f * scale);
            }
            return clicked;
        };
        bool edit = false;
        for (const auto& name : names) {
            if (item(name, name, name == layout_.profile, 0) && name != layout_.profile) chosen = name;
        }
        ImGui::Separator();
        if (item("edit", T("Edit ") + layout_.profile + "...", false, 2)) edit = true;
        if (item("new", T("New profile..."), false, 1)) create = true;
        ImGui::EndPopup();
        if (edit) OpenEditProfile();
        if (!chosen.empty()) SwitchProfile(chosen);
        if (create) {
            newProfileName_.clear();
            newProfileError_.clear();
            openNewProfile_ = true;
        }
    }
    ImGui::PopStyleVar(2);
}

void LauncherApp::DrawTopBar() {
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const float height = ImGui::GetFrameHeight() * 1.2f;
    const float top = ImGui::GetCursorPosY();
    const float right = ImGui::GetContentRegionMax().x;

    // Left: the page's name.
    ImGui::SetCursorPosY(top + (height - ImGui::GetFontSize() * 1.45f) * 0.5f);
    ImGui::PushFont(nullptr, style.FontSizeBase * 1.45f);
    ImGui::TextUnformatted(T("Library"));
    ImGui::PopFont();
    ImGui::SameLine(0, 24.0f * s);
    const float searchLeft = ImGui::GetCursorPosX();

    // Right: the tools in one rounded group, then the profile.
    const float icon = height;
    const float groupPad = 4.0f * s;
    // Two groups: the library's own actions, then the launcher's.
    const float groupGap = 8.0f * s;
    const float libraryTools = icon * 4.0f + groupPad * 2.0f;
    const float appTools = icon + groupPad * 2.0f;
    const float tools = libraryTools + groupGap + appTools;
    const float profile = ProfileSelectorWidth();
    const float profileLeft = right - profile;
    const float toolsLeft = profileLeft - 12.0f * s - tools;
    {
        ImGui::SetCursorPos(ImVec2(toolsLeft, top));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec4 surface = style.Colors[ImGuiCol_Button];
        const float appLeft = toolsLeft + libraryTools + groupGap;
        draw->AddRectFilled(at, ImVec2(at.x + libraryTools, at.y + height), ImGui::GetColorU32(surface), height * 0.5f);
        draw->AddRectFilled(ImVec2(at.x + libraryTools + groupGap, at.y), ImVec2(at.x + tools, at.y + height), ImGui::GetColorU32(surface), height * 0.5f);
        // Each placed by hand: SameLine would line them up with the title's text.
        int slot = 0;
        float groupLeft = toolsLeft;
        const auto place = [&] { ImGui::SetCursorPos(ImVec2(groupLeft + groupPad + icon * static_cast<float>(slot++), top)); };

        // The library: add a game, look for games again, how they're shown, TV mode.
        place();
        const bool packageBusy = session_ != nullptr || job_.Busy() || packageReader_.Running() || Picker().IsOpen();
        if (IconButton("package", TopIcon::Package, packageReader_.Running() ? T("Reading the package...") : T("Install a game or an add-on (DLC) from a package (.pkg)"), packageBusy,
                       packageReader_.Running(), &surface)) {
            Picker().OpenFile(window_, &packagePick_, T("PS4 or PS5 package"), "pkg");
        }
        place();
        const bool noFolder = GameFolders(settings_).empty();
        const char* rescanTip = scan_.Running() ? T("Scanning...") : noFolder ? T("Rescan (set a games folder in Settings first)") : T("Rescan the games folders");
        if (IconButton("rescan", TopIcon::Rescan, rescanTip, scan_.Running() || job_.Busy() || noFolder, scan_.Running(), &surface)) StartScan();
        place();
        const bool home = settings_.view == "home";
        if (IconButton("view", home ? TopIcon::Grid : TopIcon::Home, home ? T("Show the games as a grid") : T("Show the games as a row, the selected one large"), false, false, &surface)) {
            settings_.view = home ? "grid" : "home";
            try {
                SaveSettings(settingsFile_, settings_);
            } catch (const std::exception&) {
            }
        }
        place();
        if (IconButton("tv", TopIcon::Tv, T("TV mode: full screen and larger, for a controller (F11)"), false, false, &surface)) SetTvMode(true);

        // The launcher: settings. (AnyPS5's versions are in the status line's AnyPS5 menu.)
        slot = 0;
        groupLeft = appLeft;
        place();
        if (IconButton("settings", TopIcon::Settings, session_ != nullptr ? T("Settings (not while a game runs)") : T("Settings"), session_ != nullptr || job_.Busy(), false, &surface)) OpenSettings();
    }
    ImGui::SetCursorPos(ImVec2(profileLeft, top));
    DrawProfileSelector();

    // Middle: a rounded search field with a magnifier, as wide as fits.
    const float room = toolsLeft - 16.0f * s - searchLeft;
    const bool searchInline = room >= ImGui::GetFontSize() * 9.0f;
    const float searchWidth = searchInline ? std::min(room, ImGui::GetFontSize() * 26.0f) : right - ImGui::GetCursorStartPos().x;
    if (searchInline) ImGui::SetCursorPos(ImVec2(searchLeft, top));
    else ImGui::SetCursorPosY(top + height + style.ItemSpacing.y);
    DrawSearchField(searchWidth, height);
    ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), top + height + style.ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 2.0f * s));

    // Status line: one rounded strip of segments (the counts, AnyPS5, what needs doing, the
    // games folders), and the launcher's own update on the right.
    enum class StatusGlyph { None, Pad, Layers, Folder, Warning, Reinstall, Download };
    enum class StatusAction { None, Versions, Problems, Reinstall, Folders, Settings };
    struct Segment {
        std::vector<std::pair<std::string, ImVec4>> parts;  // text runs and their colours
        StatusGlyph glyph = StatusGlyph::None;
        ImVec4 tint;  // the icon's colour
        bool chevron = false;
        StatusAction action = StatusAction::None;
        std::string tip;
    };
    const ImVec4 ink = style.Colors[ImGuiCol_Text];
    std::vector<Segment> segments;
    if (scan_.Running()) {
        segments.push_back({{{T("Scanning..."), Dim}}, StatusGlyph::Pad, Dim});
    } else if (scanned_) {
        segments.push_back({{{std::to_string(result_.games.size()), ink},
                             {result_.games.size() == 1 ? T(" game") : T(" games"), Dim},
                             {"   ", Dim},
                             {std::to_string(installs_.size()), ink},
                             {T(" installed"), Dim}},
                            StatusGlyph::Pad,
                            Dim});
    }
    if (anyps5Loader_.Running() || anyps5Pending_) {
        segments.push_back({{{T("Checking AnyPS5..."), Dim}}, StatusGlyph::Layers, Dim});
    } else if (!anyps5_.probe.runtime) {
        segments.push_back({{{T("AnyPS5 not set up"), Amber}}, StatusGlyph::Warning, Amber, true, StatusAction::Versions, anyps5_.probe.problem});
    } else {
        segments.push_back({{{T("AnyPS5 ") + CurrentVersionLabel(), Accent}}, StatusGlyph::Layers, Accent, true, StatusAction::Versions,
                            anyps5_.version.empty() ? std::string() : T("relinker ") + anyps5_.version});
    }
    if (!result_.problems.empty()) {
        const std::string label = std::to_string(result_.problems.size()) + (result_.problems.size() == 1 ? T(" problem") : T(" problems"));
        segments.push_back({{{label, Red}}, StatusGlyph::Warning, Red, true, StatusAction::Problems, T("Click to see them")});
    }
    if (const auto outdated = GamesToReinstall(); !outdated.empty()) {
        const std::string label = std::to_string(outdated.size()) + (outdated.size() == 1 ? T(" game to reinstall") : T(" games to reinstall"));
        segments.push_back({{{label, Amber}}, StatusGlyph::Reinstall, Amber, false,
                            !job_.Busy() && !session_ && reinstallQueue_.empty() ? StatusAction::Reinstall : StatusAction::None,
                            T("Converted with another AnyPS5 than the one they use now. Click to reinstall them one after another.")});
    }
    if (!reinstallQueue_.empty()) {
        segments.push_back({{{std::to_string(reinstallQueue_.size()) + T(" more to reinstall"), Dim}}, StatusGlyph::Reinstall, Dim});
    }
    if (!settings_.gamesFolder.empty() || !settings_.ps4GamesFolder.empty()) {
        std::string which;
        if (!settings_.gamesFolder.empty()) which = "PS5";
        if (!settings_.ps4GamesFolder.empty()) which += which.empty() ? "PS4" : " \xC2\xB7 PS4";
        segments.push_back({{{T("Folders"), ink}, {"  " + which, Dim}}, StatusGlyph::Folder, Dim, true, StatusAction::Folders, T("The games folders: click one to open it")});
    } else {
        segments.push_back({{{T("No games folder set"), Amber}}, StatusGlyph::Warning, Amber, false, !session_ && !job_.Busy() ? StatusAction::Settings : StatusAction::None});
    }

    // An icon in a segment or the update chip, u half its size.
    const auto drawGlyph = [&](ImDrawList* draw, StatusGlyph glyph, ImVec2 c, float u, ImU32 color) {
        const float line = std::max(1.3f * s, u * 0.16f);
        switch (glyph) {
        case StatusGlyph::Pad: DrawDetailGlyph(draw, DetailGlyph::Pad, c, u, color); break;
        case StatusGlyph::Layers:
            // Three sheets, one over another.
            draw->AddQuad(ImVec2(c.x, c.y - u * 0.85f), ImVec2(c.x + u * 0.9f, c.y - u * 0.4f), ImVec2(c.x, c.y + u * 0.05f), ImVec2(c.x - u * 0.9f, c.y - u * 0.4f), color, line);
            for (const float y : {0.05f, 0.5f}) {
                draw->AddLine(ImVec2(c.x - u * 0.9f, c.y + u * y), ImVec2(c.x, c.y + u * (y + 0.45f)), color, line);
                draw->AddLine(ImVec2(c.x, c.y + u * (y + 0.45f)), ImVec2(c.x + u * 0.9f, c.y + u * y), color, line);
            }
            break;
        case StatusGlyph::Folder: DrawMenuGlyph(draw, MenuGlyph::Folder, c, u, color); break;
        case StatusGlyph::Reinstall: DrawMenuGlyph(draw, MenuGlyph::Restore, c, u * 0.95f, color); break;
        case StatusGlyph::Warning:
            draw->AddTriangle(ImVec2(c.x, c.y - u * 0.9f), ImVec2(c.x + u * 0.95f, c.y + u * 0.75f), ImVec2(c.x - u * 0.95f, c.y + u * 0.75f), color, line);
            draw->AddLine(ImVec2(c.x, c.y - u * 0.3f), ImVec2(c.x, c.y + u * 0.2f), color, line);
            draw->AddCircleFilled(ImVec2(c.x, c.y + u * 0.47f), line * 0.6f, color);
            break;
        case StatusGlyph::Download:
            draw->AddLine(ImVec2(c.x, c.y - u * 0.85f), ImVec2(c.x, c.y + u * 0.35f), color, line);
            draw->AddLine(ImVec2(c.x - u * 0.5f, c.y - u * 0.1f), ImVec2(c.x, c.y + u * 0.4f), color, line);
            draw->AddLine(ImVec2(c.x + u * 0.5f, c.y - u * 0.1f), ImVec2(c.x, c.y + u * 0.4f), color, line);
            draw->AddLine(ImVec2(c.x - u * 0.8f, c.y + u * 0.85f), ImVec2(c.x + u * 0.8f, c.y + u * 0.85f), color, line);
            break;
        case StatusGlyph::None: break;
        }
    };

    const float font = ImGui::GetFontSize();
    const float stripHeight = std::round(font * 1.9f);
    const float rounding = stripHeight * 0.5f;
    const float padX = 13.0f * s;
    const float iconGap = 7.0f * s;
    const float glyphSize = font * 0.95f;
    const float chevronWidth = font * 0.55f;
    const auto segmentWidth = [&](const Segment& segment) {
        float width = padX * 2.0f;
        if (segment.glyph != StatusGlyph::None) width += glyphSize + iconGap;
        for (const auto& part : segment.parts) width += ImGui::CalcTextSize(part.first.c_str()).x;
        if (segment.chevron) width += iconGap + chevronWidth;
        return std::round(width);
    };
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float lineEnd = start.x + ImGui::GetContentRegionAvail().x;
    float stripWidth = 0.0f;
    for (const auto& segment : segments) stripWidth += segmentWidth(segment);
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 edge = ImGui::GetColorU32(Fade(ink, 0.09f));
    draw->AddRectFilled(start, ImVec2(start.x + stripWidth, start.y + stripHeight), ImGui::GetColorU32(Card), rounding);
    float x = start.x;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const auto& segment = segments[i];
        const float width = segmentWidth(segment);
        ImGui::SetCursorScreenPos(ImVec2(x, start.y));
        ImGui::PushID(static_cast<int>(i));
        const bool clicked = ImGui::InvisibleButton("##status", ImVec2(width, stripHeight)) && segment.action != StatusAction::None;
        const bool hovered = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
        ImGui::PopID();
        if (hovered && segment.action != StatusAction::None) {
            // A lighter segment, rounded where the strip is.
            ImDrawFlags corners = ImDrawFlags_RoundCornersNone;
            if (i == 0) corners |= ImDrawFlags_RoundCornersLeft;
            if (i + 1 == segments.size()) corners |= ImDrawFlags_RoundCornersRight;
            draw->AddRectFilled(ImVec2(x, start.y), ImVec2(x + width, start.y + stripHeight), ImGui::GetColorU32(Fade(ink, 0.07f)), rounding, corners);
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        if (ImGui::IsItemHovered() && !segment.tip.empty()) ImGui::SetTooltip("%s", segment.tip.c_str());
        if (i > 0) draw->AddLine(ImVec2(x, start.y + 1.0f), ImVec2(x, start.y + stripHeight - 1.0f), edge, 1.0f);
        float cx = x + padX;
        const float midY = start.y + stripHeight * 0.5f;
        if (segment.glyph != StatusGlyph::None) {
            drawGlyph(draw, segment.glyph, ImVec2(cx + glyphSize * 0.5f, midY), glyphSize * 0.5f, ImGui::GetColorU32(segment.tint));
            cx += glyphSize + iconGap;
        }
        for (const auto& [text, color] : segment.parts) {
            draw->AddText(ImVec2(cx, midY - font * 0.5f), ImGui::GetColorU32(color), text.c_str());
            cx += ImGui::CalcTextSize(text.c_str()).x;
        }
        if (segment.chevron) Chevron(ImVec2(cx + iconGap + chevronWidth * 0.5f, midY), chevronWidth * 0.5f, ImGui::GetColorU32(Fade(segment.tint, 0.9f)));
        if (clicked) {
            switch (segment.action) {
            case StatusAction::Versions:
                ImGui::OpenPopup("anyps5-menu");
                menuAt_ = ImVec2(x, start.y + stripHeight + 6.0f * s);
                break;
            case StatusAction::Problems: ImGui::OpenPopup("problems"); break;
            case StatusAction::Reinstall: ReinstallAll(); break;
            case StatusAction::Folders:
                ImGui::OpenPopup("folders");
                menuAt_ = ImVec2(x, start.y + stripHeight + 6.0f * s);
                break;
            case StatusAction::Settings: OpenSettings(); break;
            case StatusAction::None: break;
            }
        }
        x += width;
    }
    draw->AddRect(start, ImVec2(start.x + stripWidth, start.y + stripHeight), edge, rounding, 0, 1.0f);

    // Updates, on the right: light chips in their colour, as the other chips but on their own. A new
    // AnyPS5 comes first, then the launcher's own update.
    struct Chip {
        const char* id;
        std::string label;
        ImVec4 color;
        std::string tip;
        bool clickable = true;
    };
    std::vector<Chip> chips;
    if (const auto news = AnyPS5Update()) {
        Chip chip{"##anyps5-update", Fmt(T("AnyPS5 {0} is out"), {news->tag}), Green, {}};
        if (job_.Busy() && job_.Title().rfind(T("Download AnyPS5 ") + news->tag, 0) == 0) {
            chip.label = "AnyPS5 " + news->tag;
            chip.color = Dim;
            chip.tip = T("Downloading the new AnyPS5. It's used as soon as it's ready.");
            chip.clickable = false;
        } else if (session_ || job_.Busy()) {
            chip.tip = Fmt(T("AnyPS5 {0} is out, you use {1}.\n{2}"), {news->tag, CurrentVersionLabel(), session_ ? T("Not while a game runs") : T("Another task is running")});
            chip.clickable = false;
        } else {
            chip.tip = Fmt(T("AnyPS5 {0} is out, you use {1}. Click to download it and use it.\nInstalled games converted with another version show \"Reinstall\"."),
                           {news->tag, CurrentVersionLabel()});
        }
        chips.push_back(std::move(chip));
    }
    if (launcherUpdate_) {
        const auto& tag = launcherUpdate_->release.tag;
        Chip chip{"##launcher-update", {}, Green, {}};
        if (LauncherUpdateReady()) {
            chip.label = std::string(T("Update ready")) + "  \xC2\xB7  " + tag;
            chip.tip = T("Downloaded. Click to see what's new and restart, or keep going: it's put in place when you close the launcher.");
        } else if (launcherStager_.Running()) {
            chip.label = T("Launcher ") + tag + "  " + std::to_string(StagePercent()) + "%";
            chip.color = Dim;
            chip.tip = T("Downloading the new launcher in the background.");
        } else if (stagedLauncher_ && !stagedLauncher_->error.empty()) {
            chip.label = T("Launcher ") + tag;
            chip.color = Amber;
            char text[512];
            std::snprintf(text, sizeof(text), T("The download failed: %s\nClick to see the update and try again."), stagedLauncher_->error.c_str());
            chip.tip = text;
        } else {
            chip.label = T("Launcher ") + tag;
            chip.tip = T("A newer launcher is out. Click to see what's new.");
        }
        chips.push_back(std::move(chip));
    }
    if (!chips.empty()) {
        const float chipGap = 8.0f * s;
        std::vector<float> widths;
        float total = 0.0f;
        for (const auto& chip : chips) {
            widths.push_back(std::round(padX * 2.0f + glyphSize + iconGap + ImGui::CalcTextSize(chip.label.c_str()).x));
            total += widths.back() + (widths.size() > 1 ? chipGap : 0.0f);
        }
        ImVec2 at(lineEnd - total, start.y);
        if (at.x < start.x + stripWidth + 12.0f * s) at = ImVec2(start.x, start.y + stripHeight + style.ItemSpacing.y);  // no room beside it: under it
        for (std::size_t i = 0; i < chips.size(); ++i) {
            const auto& chip = chips[i];
            ImGui::SetCursorScreenPos(at);
            const bool clicked = ImGui::InvisibleButton(chip.id, ImVec2(widths[i], stripHeight));
            const bool hovered = chip.clickable && (ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible));
            if (ImGui::IsItemHovered()) {
                if (chip.clickable) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImGui::SetTooltip("%s", chip.tip.c_str());
            }
            if (clicked && chip.clickable) {
                if (std::string_view(chip.id) == "##launcher-update") StartLauncherUpdate();
                else if (const auto news = AnyPS5Update()) StartDownload(anyps5Latest_->repository, *news);
            }
            const ImVec2 end(at.x + widths[i], at.y + stripHeight);
            draw->AddRectFilled(at, end, ImGui::GetColorU32(Fade(chip.color, hovered ? 0.2f : 0.1f)), rounding);
            draw->AddRect(at, end, ImGui::GetColorU32(Fade(chip.color, hovered ? 0.7f : 0.4f)), rounding, 0, 1.0f);
            drawGlyph(draw, StatusGlyph::Download, ImVec2(at.x + padX + glyphSize * 0.5f, at.y + stripHeight * 0.5f), glyphSize * 0.5f, ImGui::GetColorU32(chip.color));
            draw->AddText(ImVec2(at.x + padX + glyphSize + iconGap, at.y + (stripHeight - font) * 0.5f), ImGui::GetColorU32(chip.color), chip.label.c_str());
            at.x += widths[i] + chipGap;
        }
        ImGui::SetCursorScreenPos(ImVec2(start.x, std::max(start.y, at.y)));
    } else {
        ImGui::SetCursorScreenPos(start);
    }
    ImGui::Dummy(ImVec2(0, stripHeight));

    if (ImGui::BeginPopup("problems")) {
        for (const auto& problem : result_.problems) {
            ImGui::TextColored(Red, "%s", ToUtf8(problem.location).c_str());
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40);
            ImGui::TextUnformatted(problem.message.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
        }
        ImGui::EndPopup();
    }
    // AnyPS5: the versions installed, the one in use ticked; choosing another uses it, as
    // Use in AnyPS5 versions does. The last row opens that dialog.
    if (ImGui::IsPopupOpen("anyps5-menu")) ImGui::SetNextWindowPos(menuAt_, ImGuiCond_Appearing);
    if (BeginGameMenu("anyps5-menu")) {
        std::optional<Release> newest;
        if (releases_) newest = NewestRelease(releases_->releases);
        const auto labelOf = [](const VersionEntry& entry) { return entry.Local() ? entry.Label() + "  (" + ToUtf8(entry.folder) + ")" : entry.Label(); };
        // As wide as the longest name with room for "In use" after it.
        float widest = 0.0f;
        for (const auto& entry : versions_.versions) widest = std::max(widest, ImGui::CalcTextSize(labelOf(entry).c_str()).x);
        ImGui::Dummy(ImVec2(widest + ImGui::CalcTextSize(T("In use")).x + ImGui::GetFontSize() * 2.1f + 40.0f * s, 0.0f));
        for (const auto& entry : versions_.versions) {
            const bool inUse = entry.id == settings_.anyps5Version;
            std::string blocker;
            if (!inUse && session_) blocker = T("Not while a game runs");
            else if (!inUse && job_.Busy()) blocker = T("Another task is running");
            else if (!inUse && !ProbeFor(entry).runtime) blocker = ProbeFor(entry).problem;
            const std::string label = labelOf(entry);
            ImGui::PushID(entry.id.c_str());
            if (MenuRow(label.c_str(), inUse ? MenuGlyph::Check : MenuGlyph::None, blocker) && !inUse) SelectVersion(entry.id);
            ImGui::PopID();
            // "In use" or "Latest" at the row's right end.
            const char* note = inUse ? T("In use") : newest && !entry.Local() && entry.tag == newest->tag ? T("Latest") : nullptr;
            if (note != nullptr) {
                const ImVec2 end = ImGui::GetItemRectMax();
                const ImVec2 size = ImGui::CalcTextSize(note);
                const bool lit = ImGui::IsItemHovered();
                ImGui::GetWindowDrawList()->AddText(ImVec2(end.x - size.x - 12.0f * s, end.y - (ImGui::GetItemRectSize().y + size.y) * 0.5f),
                                                    ImGui::GetColorU32(lit ? ImVec4(0.1f, 0.1f, 0.12f, 1.0f) : inUse ? Accent : Green), note);
            }
        }
        if (versions_.versions.empty()) ImGui::TextColored(Dim, "  %s", T("No AnyPS5 version installed yet."));
        ImGui::Separator();
        if (MenuRow(T("Manage versions..."), MenuGlyph::Install, session_ ? T("Not while a game runs") : "")) OpenVersions();
        ImGui::EndPopup();
    }
    // The folders: each opens in Explorer; the last row changes them.
    if (ImGui::IsPopupOpen("folders")) ImGui::SetNextWindowPos(menuAt_, ImGuiCond_Appearing);
    if (BeginGameMenu("folders")) {
        if (!settings_.gamesFolder.empty() && MenuRow(("PS5   " + settings_.gamesFolder).c_str(), MenuGlyph::Folder, "", T("Open it"))) OpenFolder(FromUtf8(settings_.gamesFolder));
        if (!settings_.ps4GamesFolder.empty() && MenuRow(("PS4   " + settings_.ps4GamesFolder).c_str(), MenuGlyph::Folder, "", T("Open it"))) OpenFolder(FromUtf8(settings_.ps4GamesFolder));
        ImGui::Separator();
        if (MenuRow(T("Change folders in Settings..."), MenuGlyph::Sliders, session_ || job_.Busy() ? T("Not while a game runs or a task is busy") : "")) OpenSettings();
        ImGui::EndPopup();
    }
    if (!settingsError_.empty()) ImGui::TextColored(Red, T("Settings: %s"), settingsError_.c_str());
    if (!profileError_.empty()) ImGui::TextColored(Red, T("Profile: %s"), profileError_.c_str());
    ImGui::Spacing();
}

int LauncherApp::FooterLines() const {
    // TV mode has no line of tips: the pad's buttons are named along the bottom instead.
    const int lines = (job_.Busy() ? 1 : 0) + (session_ ? 1 : 0) + (!job_.Busy() && !session_ && message_ ? 1 : 0);
    return tvOn_ ? lines : std::max(1, lines);
}

float LauncherApp::FooterHeight() const {
    // The first line is always as tall as the task's row, so the footer keeps its height when a
    // task, a message or the tips take it.
    const float extra = FooterLines() > 0 ? JobRowHeight() - ImGui::GetFrameHeight() : 0.0f;
    const float lines = ImGui::GetFrameHeightWithSpacing() * static_cast<float>(FooterLines()) + ImGui::GetStyle().ItemSpacing.y + extra;
    return tvOn_ ? lines + TvHintHeight() : lines;
}

float LauncherApp::JobRowHeight() const { return ImGui::GetFrameHeight() * 1.25f; }

void LauncherApp::DrawPlatformTag(ImDrawList* draw, const GameEntry& game, ImVec2 topRight, float height) const {
    const auto platform = PlatformOf(game.metadata.titleId);
    if (platform.empty()) return;
    ImFont* font = PlatformFont != nullptr ? PlatformFont : ImGui::GetFont();
    const float size = height * (PlatformFont != nullptr ? 0.78f : 0.62f);
    const ImVec2 text = font->CalcTextSizeA(size, FLT_MAX, 0.0f, platform.c_str());
    const float padX = height * 0.36f;
    const ImVec2 start(topRight.x - text.x - padX * 2, topRight.y);
    const ImVec2 end(topRight.x, topRight.y + height);
    draw->AddRectFilled(start, end, IM_COL32(12, 14, 18, 215), height * 0.28f);
    const ImVec2 at(start.x + padX, start.y + (height - text.y) * 0.5f);
    draw->AddText(font, size, at, IM_COL32(255, 255, 255, 240), platform.c_str());
    if (PlatformFont == nullptr) draw->AddText(font, size, ImVec2(at.x + 0.6f * scale_, at.y), IM_COL32(255, 255, 255, 240), platform.c_str());  // bolder
}

LauncherApp::Badge LauncherApp::BadgeFor(const GameEntry& game) const {
    if (IsRunning(game)) return {T("Running"), Accent};
    if (JobOn(game)) return {T("Working..."), Amber};
    if (const auto* manifest = InstallFor(game)) {
        if (!ReinstallReason(game, *manifest, StateFor(game.metadata.titleId).version).empty()) return {T("Reinstall"), Amber};
        return {T("Installed"), Green};
    }
    if (game.executable.kind == ExecutableKind::ElfEncrypted) return {T("Encrypted"), Red};
    if (game.executable.kind == ExecutableKind::Missing || game.executable.kind == ExecutableKind::Unknown) return {T("No eboot"), Red};
    if (game.format == PackageFormat::Folder && (game.executable.kind == ExecutableKind::Self || game.modules.self > 0)) return {"SELF", Amber};
    return {};
}

const GameEntry* LauncherApp::SelectedGame() const {
    for (const auto& game : result_.games) {
        if (ToUtf8(game.location) == selected_) return &game;
    }
    return nullptr;
}

void LauncherApp::ActivateGame(const GameEntry& game) {
    if (PlayBlocker(game).empty()) Play(game);
    else if (InstallFor(game) == nullptr && NeedsSelfConversion(game)) {
        if (!job_.Busy() && !IsRunning(game)) StartConvertSelf(game);
    }
    else if (InstallFor(game) == nullptr && InstallBlocker(game).empty()) StartInstall(game);
}

void LauncherApp::DrawLibrary() {
    const auto& style = ImGui::GetStyle();
    const float panelWidth = std::min(ImGui::GetContentRegionAvail().x * 0.38f, 380.0f * scale_);
    const float height = -FooterHeight() - ConsolePanelHeight();
    if (SelectedGame() == nullptr && !result_.games.empty()) selected_ = ToUtf8(result_.games.front().location);

    ImGui::BeginChild("grid", ImVec2(-panelWidth - style.ItemSpacing.x, height), ImGuiChildFlags_NavFlattened);
    DrawGrid();
    ImGui::EndChild();
    ImGui::SameLine();
    // The card and the game's artwork go behind the panel, in this window's draw
    // list: the panel's own scroll bar is then drawn on top of them.
    {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const ImVec2 size(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y + height);
        ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), ImGui::GetColorU32(Card), style.ChildRounding);
        if (const auto* game = SelectedGame()) DrawArtwork(*game, at, size);
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * scale_, 16.0f * scale_));
    ImGui::BeginChild("details", ImVec2(0, height), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened);
    if (const auto* game = SelectedGame()) DrawDetails(*game);
    else DrawEmptyDetails();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void LauncherApp::DrawEmptyDetails() {
    ImGui::Spacing();
    ImGui::TextColored(Dim, "%s", scan_.Running() ? T("Looking for games...") : GameFolders(settings_).empty() ? T("Set your games folder in Settings.") : T("No games found."));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(Dim, "%s", T("Game folders (with eboot.bin and sce_sys) and .zar archives in the games folder show up here."));
    ImGui::PopTextWrapPos();
}

void LauncherApp::DrawGrid() {
    // Covers keep the size the user chose (Ctrl + mouse wheel, or Settings > Appearance):
    // a wider window fits more of them in a row, it doesn't enlarge them.
    if (ImGui::IsWindowHovered() && ImGui::GetIO().KeyCtrl && ImGui::GetIO().MouseWheel != 0.0f) {
        const int size = std::clamp(settings_.coverSize + (ImGui::GetIO().MouseWheel > 0 ? 10 : -10), MinCoverSize, MaxCoverSize);
        if (size != settings_.coverSize) coverSizeUnsaved_ = true;
        settings_.coverSize = size;
    }
    if (coverSizeUnsaved_ && !ImGui::GetIO().KeyCtrl) {
        coverSizeUnsaved_ = false;
        try {
            SaveSettings(settingsFile_, settings_);
        } catch (const std::exception&) {
        }
    }
    const float gap = 16.0f * scale_;
    const float textBlock = ImGui::GetTextLineHeightWithSpacing() * 2 + 10.0f * scale_;
    const float avail = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize;
    const float wanted = std::round(2.0f * scale_ * static_cast<float>(std::exchange(coverPreview_, std::nullopt).value_or(settings_.coverSize)));
    const float tile = std::max(48.0f * scale_, std::min(wanted, avail));  // 200 points at 100%
    const int columns = std::max(1, static_cast<int>((avail + gap) / (tile + gap)));
    const float rounding = 10.0f * scale_;
    int shown = 0;
    for (const auto& game : result_.games) {
        if (!ContainsFolded(game.metadata.name, search_) && !ContainsFolded(game.metadata.titleId, search_)) continue;
        if (shown % columns != 0) ImGui::SameLine(0, gap);
        ++shown;
        const auto key = ToUtf8(game.location);
        ImGui::PushID(key.c_str());
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("tile", ImVec2(tile, tile + textBlock), ImGuiButtonFlags_EnableNav);
        const bool visible = ImGui::IsItemVisible();
        const bool hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) selected_ = key;
        // With a controller or the arrow keys: moving onto a tile selects it, ✕ (or Enter) plays it, △ opens its actions.
        if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
            if (selected_ != key) selected_ = key;
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false) || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) ActivateGame(game);
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false) || ImGui::IsKeyPressed(ImGuiKey_Menu, false)) ImGui::OpenPopup("actions");
        }
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) ActivateGame(game);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip(T("%s\nDouble-click to play, right-click for all actions"), key.c_str());
        if (BeginGameMenu("actions", true)) {
            DrawActionItems(game);
            ImGui::EndPopup();
        }
        // Scrolled out of view: nothing to draw (a big library has most of its tiles there).
        if (!visible) {
            ImGui::PopID();
            continue;
        }
        const bool selected = selected_ == key;

        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 imageEnd(at.x + tile, at.y + tile);
        draw->AddRectFilled(at, ImVec2(at.x + tile, at.y + tile + textBlock), ImGui::GetColorU32(hovered || selected ? CardHover : Card), rounding);
        if (auto* texture = icons_->Get(game.location, game.icon)) {
            draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), at, imageEnd, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rounding,
                                  ImDrawFlags_RoundCornersTop);
        } else {
            draw->AddRectFilled(at, imageEnd, ImGui::GetColorU32(Placeholder), rounding, ImDrawFlags_RoundCornersTop);
            const std::string initial = game.metadata.name.empty() ? "?" : game.metadata.name.substr(0, 1);
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 3.0f);
            const ImVec2 size = ImGui::CalcTextSize(initial.c_str());
            draw->AddText(ImVec2(at.x + (tile - size.x) * 0.5f, at.y + (tile - size.y) * 0.5f), ImGui::GetColorU32(Dim), initial.c_str());
            ImGui::PopFont();
        }
        if (const auto badge = BadgeFor(game); badge.text != nullptr) {
            const ImVec2 size = ImGui::CalcTextSize(badge.text);
            const ImVec2 pad(8.0f * scale_, 3.0f * scale_);
            const ImVec2 start(at.x + 8.0f * scale_, at.y + 8.0f * scale_);
            const float dot = 10.0f * scale_;
            // A small cover has no room for the words beside the PS5 / PS4 tag: only the dot then.
            const bool words = start.x + dot + size.x + pad.x * 2 <= at.x + tile - 54.0f * scale_;
            const ImVec2 end(start.x + pad.x * 2 + (words ? dot + size.x : 7.0f * scale_), start.y + size.y + pad.y * 2);
            draw->AddRectFilled(start, end, ImGui::GetColorU32(ImVec4(0.06f, 0.07f, 0.08f, 0.85f)), (end.y - start.y) * 0.5f);
            draw->AddCircleFilled(ImVec2(start.x + pad.x + 3.0f * scale_, (start.y + end.y) * 0.5f), 3.5f * scale_, ImGui::GetColorU32(badge.color));
            if (words) draw->AddText(ImVec2(start.x + pad.x + 10.0f * scale_, start.y + pad.y), ImGui::GetColorU32(ImVec4(1, 1, 1, 0.92f)), badge.text);
        }
        DrawPlatformTag(draw, game, ImVec2(at.x + tile - 8.0f * scale_, at.y + 8.0f * scale_), ImGui::GetTextLineHeight() + 6.0f * scale_);
        if (selected || hovered) {
            draw->AddRect(at, ImVec2(at.x + tile, at.y + tile + textBlock), ImGui::GetColorU32(selected ? Accent : Fade(Accent, 0.45f)), rounding, 0, 2.0f * scale_);
        }
        const float textX = at.x + 10.0f * scale_;
        const float textWidth = tile - 20.0f * scale_;
        draw->AddText(ImVec2(textX, imageEnd.y + 6.0f * scale_), ImGui::GetColorU32(ImGuiCol_Text), Elide(game.metadata.name, textWidth).c_str());
        const std::string sub = game.metadata.titleId + "  \xC2\xB7  " + std::string(ToString(game.format));
        draw->AddText(ImVec2(textX, imageEnd.y + 6.0f * scale_ + ImGui::GetTextLineHeightWithSpacing()), ImGui::GetColorU32(Dim), Elide(sub, textWidth).c_str());
        ImGui::PopID();
    }
    if (shown == 0) {
        ImGui::Spacing();
        ImGui::TextColored(Dim, "%s", result_.games.empty() ? (scan_.Running() ? T("Scanning...") : T("No games yet.")) : T("Nothing matches the search."));
    }
}

std::filesystem::path LauncherApp::OnlineCacheFolder() const {
    return layout_.library / "cache" / "prosperopatches";
}

void LauncherApp::StartOnlineLookup() {
    if (!settings_.onlineInfo || selected_.empty() || onlineLoader_.Running()) return;
    const auto* game = SelectedGame();
    if (game == nullptr) return;
    const auto titleId = game->metadata.titleId;
    const bool refresh = onlineRefresh_ == titleId;
    if (!refresh && onlineAsked_.count(titleId) != 0) return;
    onlineAsked_.insert(titleId);
    onlineRefresh_.clear();
    const auto folder = OnlineCacheFolder();
    onlineLoader_.Start([titleId, folder, refresh] {
        OnlineLookup lookup{titleId, std::nullopt, {}};
        const auto now = UnixNow();
        if (!refresh) {
            if (auto cached = LoadCachedTitle(folder, titleId, now, OnlineCacheAge)) {
                lookup.info = std::move(cached);
                return lookup;
            }
        }
        try {
            auto info = FetchTitleOnline(titleId, HttpGetText, HttpPostText, now);
            try {
                SaveCachedTitle(folder, info);
            } catch (const std::exception&) {
                // Not being able to cache only means asking again next time.
            }
            lookup.info = std::move(info);
        } catch (const std::exception& failure) {
            lookup.error = ReadableText(failure.what());
        }
        return lookup;
    });
}

bool LauncherApp::PatchNotesCut(const PatchRelease& patch) {
    return patch.notesLength > static_cast<int>(patch.notes.size()) + 3;
}

void LauncherApp::DrawStore(const GameEntry& game) {
    const auto& titleId = game.metadata.titleId;
    const auto found = online_.find(titleId);
    const TitleOnlineInfo* info = found == online_.end() ? nullptr : &found->second;
    const auto& contentId = !game.metadata.contentId.empty() ? game.metadata.contentId : (info != nullptr ? info->contentId : std::string());
    auto region = std::string(T(RegionOf(contentId).c_str()));
    if (region.empty() && info != nullptr) region = info->region;
    const auto row = [](const char* label, const std::string& value) {
        if (value.empty()) return;
        ImGui::TextColored(Dim, "%s", label);
        ImGui::SameLine(ImGui::GetFontSize() * 6.0f);
        ImGui::TextUnformatted(value.c_str());
    };
    row(T("Region"), region);
    if (info != nullptr) row(T("Publisher"), info->publisher);

    if (!settings_.onlineInfo) {
        ImGui::TextColored(Dim, "%s", T("Online lookups are off (Settings)."));
    } else if (info == nullptr) {
        if (const auto error = onlineErrors_.find(titleId); error != onlineErrors_.end()) {
            ImGui::TextColored(Dim, T("Can't look up updates: %s"), error->second.c_str());
        } else {
            ImGui::TextColored(Dim, "%s", T("Looking up updates..."));
        }
    } else if (!info->found) {
        ImGui::TextColored(Dim, T("%s doesn't list this title."), PatchSiteName(titleId).c_str());
    } else if (const auto* newest = NewestPatch(*info)) {
        const int order = CompareVersions(game.metadata.contentVersion, newest->contentVersion);
        if (order < 0) {
            ImGui::TextColored(Amber, T("Update available: %s"), newest->contentVersion.c_str());
        } else if (order == 0) {
            ImGui::TextColored(Green, T("Up to date (newest is %s)"), newest->contentVersion.c_str());
        } else {
            ImGui::TextColored(Dim, T("Newer than the newest listed update (%s)"), newest->contentVersion.c_str());
        }
        // ORBISPatches gives each update's notes: the newest one's, under its version.
        if (!newest->notes.empty()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(Dim, "%s%s", newest->notes.c_str(), PatchNotesCut(*newest) ? "..." : "");
            ImGui::PopTextWrapPos();
        }
        const std::string header = T("All updates (") + std::to_string(info->patches.size()) + T(")###updates");
        if (ImGui::CollapsingHeader(header.c_str())) {
            ImGui::PushTextWrapPos(-1.0f);  // one line per update, even in a narrow panel
            const bool withNotes = std::any_of(info->patches.begin(), info->patches.end(), [](const PatchRelease& patch) { return !patch.notes.empty(); });
            // With notes the first four columns keep their width and Notes takes the rest.
            if (ImGui::BeginTable("updates", withNotes ? 5 : 4, ImGuiTableFlags_RowBg | (withNotes ? ImGuiTableFlags_SizingFixedFit : ImGuiTableFlags_SizingStretchProp))) {
                ImGui::TableSetupColumn(T("Version"));
                ImGui::TableSetupColumn(T("Size"));
                ImGui::TableSetupColumn(T("Firmware"));
                ImGui::TableSetupColumn(PlatformOf(titleId) == "PS4" ? T("Made") : T("Added"));
                if (withNotes) ImGui::TableSetupColumn(T("Notes"), ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableHeadersRow();
                for (const auto& patch : info->patches) {
                    ImGui::TableNextRow();
                    // The game's own version: the whole row in the accent colour.
                    const bool current = CompareVersions(patch.contentVersion, game.metadata.contentVersion) == 0;
                    if (current) {
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(Fade(Accent, 0.22f)));
                        ImGui::PushStyleColor(ImGuiCol_Text, Accent);
                    }
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(patch.contentVersion.c_str());
                    if (current && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Your version"));
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(patch.size.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(patch.requiredFirmware.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(patch.importDate.substr(0, 10).c_str());
                    if (withNotes) {
                        // The whole note, wrapped inside its column: the row grows to fit it.
                        ImGui::TableNextColumn();
                        ImGui::PushTextWrapPos(0.0f);
                        ImGui::TextUnformatted(patch.notes.c_str());
                        if (PatchNotesCut(patch)) ImGui::TextColored(Dim, "%s", T("... the rest is on ORBISPatches"));
                        ImGui::PopTextWrapPos();
                    }
                    if (current) ImGui::PopStyleColor();
                }
                ImGui::EndTable();
            }
            ImGui::PopTextWrapPos();
        }
    } else {
        ImGui::TextColored(Dim, "%s", T("No updates are listed for this title."));
    }
    const std::string view = T("View on ") + PatchSiteName(titleId);
    if (ImGui::Button(view.c_str())) SDL_OpenURL(PatchPageUrl(titleId).c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Whole changelogs, update downloads and add-ons, in your browser"));
    if (settings_.onlineInfo) {
        ImGui::SameLine();
        ImGui::BeginDisabled(onlineLoader_.Running());
        if (ImGui::Button(T("Refresh"))) {
            onlineErrors_.erase(titleId);
            online_.erase(titleId);
            onlineRefresh_ = titleId;
        }
        ImGui::EndDisabled();
    }
}

void LauncherApp::DrawChanges(const GameEntry& game) {
    if (game.changes.empty()) return;
    const auto* current = ChangeNoteFor(game.changes, game.metadata.contentVersion);
    const auto& shown = current != nullptr ? *current : game.changes.front();
    ImGui::TextColored(Dim, "%s %s", current != nullptr ? T("This version,") : T("Newest notes,"), shown.version.c_str());
    ImGui::TextUnformatted(shown.text.c_str());
    if (game.changes.size() > 1 && ImGui::CollapsingHeader(T("Earlier notes"))) {
        for (const auto& note : game.changes) {
            if (&note == &shown) continue;
            ImGui::TextColored(Dim, "%s", note.version.c_str());
            ImGui::TextUnformatted(note.text.c_str());
            ImGui::Spacing();
        }
    }
}

void LauncherApp::DrawHome() {
    const auto& style = ImGui::GetStyle();
    const float height = -FooterHeight() - ConsolePanelHeight();
    // The view never scrolls: the wheel and the pad move along the row instead.
    ImGui::BeginChild("home", ImVec2(0, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const ImVec2 origin = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    auto* draw = ImGui::GetWindowDrawList();
    const auto* selected = SelectedGame();
    if (selected == nullptr && !result_.games.empty()) {
        selected_ = ToUtf8(result_.games.front().location);
        selected = SelectedGame();
    }
    // The selected game's artwork fills the view, fading into the window colour.
    if (selected != nullptr) {
        if (auto* texture = ArtworkOf(*selected)) {
            float w = 0;
            float h = 0;
            SDL_GetTextureSize(texture, &w, &h);
            const float aspect = size.x / size.y;
            ImVec2 uv0(0, 0);
            ImVec2 uv1(1, 1);
            if (w / h > aspect) {
                const float cut = (1.0f - aspect * h / w) * 0.5f;
                uv0.x = cut;
                uv1.x = 1.0f - cut;
            } else {
                const float cut = (1.0f - w / (aspect * h)) * 0.5f;
                uv0.y = cut;
                uv1.y = 1.0f - cut;
            }
            const bool dark = WantDark(settings_.theme);
            draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), origin, ImVec2(origin.x + size.x, origin.y + size.y), uv0, uv1,
                                  ImGui::GetColorU32(ImVec4(1, 1, 1, dark ? 0.55f : 0.45f)), 12.0f * scale_);
            // Darker to the left and toward the bottom, where the text is; no hard edges.
            const ImU32 clear = ImGui::GetColorU32(Fade(WindowColor, 0.0f));
            const ImU32 half = ImGui::GetColorU32(Fade(WindowColor, 0.55f));
            const ImU32 solid = ImGui::GetColorU32(Fade(WindowColor, 0.92f));
            const ImVec2 end(origin.x + size.x, origin.y + size.y);
            draw->AddRectFilledMultiColor(origin, end, solid, clear, clear, solid);
            draw->AddRectFilledMultiColor(origin, end, clear, clear, half, half);
        }
    }

    // The row: small tiles, the selected one larger with its name under it.
    const float small = std::clamp(size.y * 0.16f, 64.0f * scale_, 120.0f * scale_);
    const float large = small * 1.55f;
    const float gap = 14.0f * scale_;
    const float halo = 14.0f * scale_;  // room for the selected game's glow, so the row does not cut it off
    // The mouse wheel anywhere on the view moves the selection along the row (down or
    // right is the next game), and the row follows it: no scroll bar needed.
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
        const auto& io = ImGui::GetIO();
        homeWheel_ += -io.MouseWheel - io.MouseWheelH;
        const int steps = static_cast<int>(homeWheel_);
        if (steps != 0) {
            homeWheel_ -= static_cast<float>(steps);
            std::vector<std::string> keys;
            for (const auto& game : result_.games) {
                if (ContainsFolded(game.metadata.name, search_) || ContainsFolded(game.metadata.titleId, search_)) keys.push_back(ToUtf8(game.location));
            }
            if (!keys.empty()) {
                const auto at = std::find(keys.begin(), keys.end(), selected_);
                const int current = at == keys.end() ? 0 : static_cast<int>(at - keys.begin());
                const int next = std::clamp(current + steps, 0, static_cast<int>(keys.size()) - 1);
                if (keys[static_cast<std::size_t>(next)] != selected_) {
                    selected_ = keys[static_cast<std::size_t>(next)];
                    selected = SelectedGame();
                    // The pad's or keys' focus follows, or the game it was on would take the selection back.
                    if (ImGui::GetIO().NavVisible) focusTile_ = true;
                }
            }
        }
    } else {
        homeWheel_ = 0.0f;
    }
    ImGui::SetCursorPos(ImVec2(style.WindowPadding.x + 8.0f * scale_ - halo, 16.0f * scale_ - halo));
    ImGui::BeginChild("home-row", ImVec2(0, large + halo * 2.0f), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetCursorPos(ImVec2(halo, halo));
    int index = 0;
    int rowStep = 0;  // left or right pressed on the selected game
    std::vector<std::string> shown;
    for (const auto& game : result_.games) {
        if (ContainsFolded(game.metadata.name, search_) || ContainsFolded(game.metadata.titleId, search_)) shown.push_back(ToUtf8(game.location));
    }
    for (const auto& game : result_.games) {
        if (!ContainsFolded(game.metadata.name, search_) && !ContainsFolded(game.metadata.titleId, search_)) continue;
        const auto key = ToUtf8(game.location);
        const bool isSelected = key == selected_;
        const float tile = isSelected ? large : small;
        if (index++ > 0) ImGui::SameLine(0, gap);
        ImGui::PushID(key.c_str());
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float localX = ImGui::GetCursorPosX();
        ImGui::InvisibleButton("tile", ImVec2(tile, large));
        if (isSelected && focusTile_) {
            // Left or right moved along the row, or TV mode needs the pad somewhere (it just began, the
            // search closed, nothing had it): it goes on the selected game.
            focusTile_ = false;
            FocusLastItem();
        }
        if (isSelected) HomeSpotHere(HomeRow::Games);
        if (ImGui::IsItemClicked()) selected_ = key;
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) ActivateGame(game);
        if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
            if (selected_ != key && !focusTile_) selected_ = key;  // (not while the keys are on their way to another game)
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false) || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) ActivateGame(game);
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false) || ImGui::IsKeyPressed(ImGuiKey_Menu, false)) ImGui::OpenPopup("actions");
            // Left and right move along the row here: ImGui's own moves find nothing in a row that slides.
            const bool right = ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight);
            const bool left = ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft);
            if (right != left) rowStep = right ? 1 : -1;
        }
        if (isSelected) {
            // As on the console, the selected game is always the first one on the left: the
            // row slides there (at once when the view opens), the games before it off the edge.
            // (Two pixels more, so not even the edge of the game before it shows.)
            // ImGui rounds the scroll to whole pixels, so each step moves at least one pixel:
            // a smaller one (on a fast screen, near the end) was rounded away and the row
            // stopped a few pixels short, showing the edge of the game before.
            const float target = std::round(localX - halo + 2.0f * scale_);
            const float now = ImGui::GetScrollX();
            const float step = ImGui::IsWindowAppearing() ? 1.0f : std::min(1.0f, ImGui::GetIO().DeltaTime * 14.0f);
            if (target != now) {
                float move = (target - now) * step;
                if (std::abs(move) < 1.0f) move = std::clamp(target - now, -1.0f, 1.0f);
                ImGui::SetScrollX(now + move);
            }
        }
        // No right-click menu here: the "..." button beside Play has every action (and so does triangle on a pad).
        if (BeginGameMenu("actions")) {
            DrawActionItems(game);
            ImGui::EndPopup();
        }
        auto* rowDraw = ImGui::GetWindowDrawList();
        const ImVec2 top(at.x, at.y + (large - tile) * 0.5f);  // small tiles centred on the large one, as on the console
        const float rounding = (isSelected ? 14.0f : 10.0f) * scale_;
        if (isSelected) {
            // A soft glow marks the selected game instead of a ring, which read as a stray line around the icon.
            // It fades while the pad is on a button or a card, so only one thing looks chosen.
            const float glow = tvOn_ && homeRow_ != HomeRow::Games && homeRow_ != HomeRow::None ? 0.02f : 0.07f;
            for (int ring = 6; ring >= 1; --ring) {
                const float grow = static_cast<float>(ring) * 2.0f * scale_;
                rowDraw->AddRectFilled(ImVec2(top.x - grow, top.y - grow), ImVec2(top.x + tile + grow, top.y + tile + grow), ImGui::GetColorU32(Fade(Accent, glow)), rounding + grow);
            }
        }
        if (auto* texture = icons_->Get(game.location, game.icon)) {
            rowDraw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), top, ImVec2(top.x + tile, top.y + tile), ImVec2(0, 0), ImVec2(1, 1),
                                     IM_COL32_WHITE, rounding);
        } else {
            rowDraw->AddRectFilled(top, ImVec2(top.x + tile, top.y + tile), ImGui::GetColorU32(Placeholder), rounding);
        }
        if (isSelected) DrawPlatformTag(rowDraw, game, ImVec2(top.x + tile - 8.0f * scale_, top.y + 8.0f * scale_), ImGui::GetTextLineHeight() + 6.0f * scale_);
        const auto badge = BadgeFor(game);
        if (badge.text != nullptr && !isSelected) rowDraw->AddCircleFilled(ImVec2(top.x + tile - 9 * scale_, top.y + 9 * scale_), 5 * scale_, ImGui::GetColorU32(badge.color));
        ImGui::PopID();
    }
    // L2 / R2 go six games at a time.
    if (tvOn_ && homeRow_ == HomeRow::Games && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR2)) rowStep = 6;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL2)) rowStep = -6;
    }
    if (rowStep != 0 && !shown.empty()) {
        const auto at = std::find(shown.begin(), shown.end(), selected_);
        const int current = at == shown.end() ? 0 : static_cast<int>(at - shown.begin());
        const int next = std::clamp(current + rowStep, 0, static_cast<int>(shown.size()) - 1);
        if (next != current) {
            selected_ = shown[static_cast<std::size_t>(next)];
            selected = SelectedGame();
            focusTile_ = true;  // the keys follow it in the next frame
        }
    }
    if (index == 0) ImGui::TextColored(Dim, "%s", scanned_ ? T("No games found. Choose the games folder in Settings.") : T("Looking for games..."));
    // Room after the last game, so even it can slide to the left edge.
    ImGui::SameLine(0, 0);
    ImGui::Dummy(ImVec2(ImGui::GetWindowWidth(), large));
    ImGui::EndChild();

    // The selected game: name, facts, the big white button, then cards along the bottom.
    if (selected != nullptr) {
        const float s = scale_;
        const float left = style.WindowPadding.x + 20.0f * s;
        ImGui::SetCursorPos(ImVec2(left, ImGui::GetCursorPosY() + 18.0f * s));
        ImGui::BeginGroup();
        ImGui::PushFont(nullptr, style.FontSizeBase * 2.2f);
        ImGui::PushTextWrapPos(size.x * 0.6f);
        ImGui::TextUnformatted(selected->metadata.name.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        std::string facts = selected->metadata.titleId + T("  \xC2\xB7  v") + selected->metadata.contentVersion + "  \xC2\xB7  " + std::string(ToString(selected->format));
        const auto region = std::string(T(RegionOf(selected->metadata.contentId).c_str()));
        if (!region.empty()) facts += "  \xC2\xB7  " + region;
        ImGui::TextColored(Dim, "%s", facts.c_str());
        ImGui::Dummy(ImVec2(0, 10.0f * s));

        // The white, rounded main button, and a round "..." beside it.
        const float button = ImGui::GetFrameHeight() * 1.65f;
        const float wide = ImGui::GetFontSize() * 12.0f;
        const auto* manifest = InstallFor(*selected);
        std::string reason;
        const char* label = nullptr;
        int action = 0;  // 1 stop, 2 play, 3 install, 4 convert SELF to ELF
        if (IsRunning(*selected)) {
            label = T("Stop");
            action = 1;
        } else if (manifest != nullptr) {
            label = T("Play Game");
            action = 2;
            reason = PlayBlocker(*selected);
        } else if (NeedsSelfConversion(*selected)) {
            // As the details panel does: Install would only refuse these files.
            label = T("Convert SELF to ELF");
            action = 4;
            if (job_.Busy()) reason = T("Another task is running");
        } else {
            label = T("Install");
            action = 3;
            reason = InstallBlocker(*selected);
        }
        // Wide enough for a longer word (Convert SELF to ELF, or another language's).
        ImGui::PushFont(nullptr, style.FontSizeBase * 1.1f);
        const float wanted = ImGui::CalcTextSize(label).x + ImGui::GetFontSize() * 3.0f;
        ImGui::PopFont();
        if (HeroButton(label, ImVec2(std::max(wide, wanted), button), !reason.empty(), action == 2)) {
            if (action == 1) {
                if (!JustLaunched()) session_->Stop();
            } else if (action == 2) Play(*selected);
            else if (action == 4) StartConvertSelf(*selected);
            else StartInstall(*selected);
        }
        HomeSpotHere(HomeRow::Main);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            if (!reason.empty()) ImGui::SetTooltip("%s", reason.c_str());
            else if (action == 4) ImGui::SetTooltip("%s", T("Needed before Install; the originals are zipped first."));
        }
        ImGui::SameLine(0, 12.0f * s);
        // Triangle opens the actions from anywhere on the view; on a game in the row, its own do.
        const bool actionsKey = tvOn_ && homeRow_ != HomeRow::Games && homeRow_ != HomeRow::None && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) &&
                                ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false);
        if (RoundButton("##home-more", button) || actionsKey) ImGui::OpenPopup("home-actions");
        HomeSpotHere(HomeRow::Main);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("All actions"));
        if (BeginGameMenu("home-actions")) {
            DrawActionItems(*selected);
            ImGui::EndPopup();
        }
        ImGui::Dummy(ImVec2(0, 8.0f * s));
        ImGui::PushTextWrapPos(size.x * 0.5f);
        DrawStatus(*selected);
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();

        // Activity cards along the bottom, like the console's.
        // As tall as fits below the status. Where even the smallest doesn't fit (a short
        // window, a long status), they are left out rather than scrolled to: the "..."
        // menu has the same six.
        const float roomBelow = size.y - ImGui::GetCursorPosY() - 16.0f * s - 20.0f * s;
        const float cardHeight = std::clamp(std::min(size.y * 0.2f, roomBelow), 80.0f * s, 140.0f * s);
        const float cardGap = 14.0f * s;
        // Six side by side: narrower in a narrow window.
        const float cardWidth = std::min(std::max(cardHeight * 1.75f, 220.0f * s), (size.x - left - 16.0f * s - cardGap * 5.0f) / 6.0f);
        const float bottom = size.y - cardHeight - 20.0f * s;
        const bool cardsFit = roomBelow >= 80.0f * s;
        if (cardsFit) {
            ImGui::SetCursorPos(ImVec2(left, std::max(ImGui::GetCursorPosY() + 16.0f * s, bottom)));
            bool loading = false;
            const auto* set = TrophiesOf(*selected, loading);
            std::string trophyLine = T("No trophy list");
            float trophyShare = -1.0f;
            if (loading) {
                trophyLine = T("Reading...");
            } else if (set != nullptr && set->encrypted) {
                trophyLine = std::to_string(set->lockedCount) + T(" trophies, locked");
            } else if (set != nullptr) {
                trophyLine = std::to_string(set->Count().earned) + T(" of ") + std::to_string(set->Count().total) + "  \xC2\xB7  " + std::to_string(set->Percent()) + "%";
                trophyShare = static_cast<float>(set->Percent()) / 100.0f;
            }
            if (HomeCard(T("Trophies"), trophyLine.c_str(), DetailGlyph::Trophy, ImVec2(cardWidth, cardHeight), trophyShare)) OpenTrophies();
            HomeSpotHere(HomeRow::Cards);
            ImGui::SameLine(0, cardGap);
            if (HomeCard(T("Screenshots"), T("Captured while playing"), DetailGlyph::Picture, ImVec2(cardWidth, cardHeight))) OpenScreenshots(*selected);
            HomeSpotHere(HomeRow::Cards);
            ImGui::SameLine(0, cardGap);
            if (HomeCard(T("Controls"), T("Keys and pad"), DetailGlyph::Pad, ImVec2(cardWidth, cardHeight))) OpenControls(*selected);
            HomeSpotHere(HomeRow::Cards);
            ImGui::SameLine(0, cardGap);
            if (HomeCard(T("Game settings"), T("How the game runs"), DetailGlyph::Sliders, ImVec2(cardWidth, cardHeight))) OpenGameSettings(*selected);
            HomeSpotHere(HomeRow::Cards);
            ImGui::SameLine(0, cardGap);
            if (HomeCard(T("Saves"), T("Copy, export, back up"), DetailGlyph::Save, ImVec2(cardWidth, cardHeight))) OpenSaves(selected->metadata.titleId, selected->metadata.name);
            HomeSpotHere(HomeRow::Cards);
            ImGui::SameLine(0, cardGap);
            const auto dlcLine = selected->dlc > 0 ? Fmt(T("{0} installed"), {std::to_string(selected->dlc)}) : std::string(T("None installed"));
            if (HomeCard(T("DLC"), dlcLine.c_str(), DetailGlyph::Dlc, ImVec2(cardWidth, cardHeight))) OpenDlc(*selected);
            HomeSpotHere(HomeRow::Cards);
        }
    }
    // Nothing (the pad moving to a card, a long name) scrolls it either.
    ImGui::SetScrollY(0.0f);
    ImGui::EndChild();
}

bool LauncherApp::HeroButton(const char* label, ImVec2 size, bool disabled, bool play) {
    const float s = scale_;
    ImGui::BeginDisabled(disabled);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, size);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    ImGui::EndDisabled();
    auto* draw = ImGui::GetWindowDrawList();
    const float r = size.y * 0.5f;
    const float alpha = disabled ? 0.35f : held ? 0.82f : hovered ? 1.0f : 0.94f;
    if ((hovered || focused) && !disabled) {
        for (int ring = 4; ring >= 1; --ring) {
            const float grow = static_cast<float>(ring) * 2.0f * s;
            draw->AddRectFilled(ImVec2(at.x - grow, at.y - grow), ImVec2(at.x + size.x + grow, at.y + size.y + grow), IM_COL32(255, 255, 255, 14), r + grow);
        }
    }
    if (focused && !disabled) draw->AddRect(ImVec2(at.x - 4.0f * s, at.y - 4.0f * s), ImVec2(at.x + size.x + 4.0f * s, at.y + size.y + 4.0f * s), ImGui::GetColorU32(Accent), r + 4.0f * s, 0, 2.5f * s);
    draw->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), ImGui::GetColorU32(ImVec4(1, 1, 1, alpha)), r);
    const ImU32 ink = IM_COL32(18, 20, 26, 255);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.1f);
    const ImVec2 text = ImGui::CalcTextSize(label);
    const float mark = play ? ImGui::GetFontSize() * 0.6f + 10.0f * s : 0.0f;
    const float x = at.x + (size.x - text.x - mark) * 0.5f;
    if (play) {
        const float h = ImGui::GetFontSize() * 0.6f;
        const float y = at.y + size.y * 0.5f;
        draw->AddTriangleFilled(ImVec2(x, y - h * 0.6f), ImVec2(x + h * 0.9f, y), ImVec2(x, y + h * 0.6f), ink);
    }
    draw->AddText(ImVec2(x + mark, at.y + (size.y - text.y) * 0.5f), ink, label);
    ImGui::PopFont();
    return pressed && !disabled;
}

bool LauncherApp::RoundButton(const char* id, float size) {
    const float s = scale_;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    const bool hovered = ImGui::IsItemHovered() || focused;
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 c(at.x + size * 0.5f, at.y + size * 0.5f);
    draw->AddCircleFilled(c, size * 0.5f, ImGui::GetColorU32(Fade(WindowColor, hovered ? 0.85f : 0.6f)));
    draw->AddCircle(c, size * 0.5f - 0.5f, ImGui::GetColorU32(ImVec4(1, 1, 1, hovered ? 0.6f : 0.25f)), 0, 1.2f * s);
    if (focused) draw->AddCircle(c, size * 0.5f + 4.0f * s, ImGui::GetColorU32(Accent), 0, 2.5f * s);
    for (int i = -1; i <= 1; ++i) draw->AddCircleFilled(ImVec2(c.x + static_cast<float>(i) * 6.5f * s, c.y), 2.2f * s, ImGui::GetColorU32(ImGuiCol_Text));
    return pressed;
}

bool LauncherApp::HomeCard(const char* title, const char* line, DetailGlyph glyph, ImVec2 size, float share) {
    const float s = scale_;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(title, size);
    const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    const bool hovered = ImGui::IsItemHovered() || focused;
    auto* draw = ImGui::GetWindowDrawList();
    const float rounding = 14.0f * s;
    const ImVec2 end(at.x + size.x, at.y + size.y);
    draw->AddRectFilled(at, end, ImGui::GetColorU32(Fade(WindowColor, hovered ? 0.9f : 0.72f)), rounding);
    draw->AddRect(at, end, ImGui::GetColorU32(ImVec4(1, 1, 1, hovered ? 0.7f : 0.08f)), rounding, 0, (hovered ? 2.0f : 1.0f) * s);
    if (focused) draw->AddRect(at, end, ImGui::GetColorU32(Accent), rounding, 0, 2.5f * s);
    const float pad = 16.0f * s;
    const float u = ImGui::GetFontSize() * 0.7f;
    // On a short card the icon moves to the top right, out of the text's way.
    const bool compact = size.y < 112.0f * s;
    const ImVec2 glyphAt = compact ? ImVec2(end.x - pad - u, at.y + size.y * 0.5f) : ImVec2(at.x + pad + u, at.y + pad + u);
    DrawDetailGlyph(draw, glyph, glyphAt, u, ImGui::GetColorU32(hovered ? Accent : ImGui::GetStyle().Colors[ImGuiCol_Text]));
    const float textY = end.y - pad - ImGui::GetFontSize() * 2.3f - (share >= 0.0f ? 10.0f * s : 0.0f);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.05f);
    draw->AddText(ImVec2(at.x + pad, textY), ImGui::GetColorU32(ImGuiCol_Text), title);
    ImGui::PopFont();
    draw->AddText(ImVec2(at.x + pad, textY + ImGui::GetFontSize() * 1.25f), ImGui::GetColorU32(Dim), Elide(line, size.x - pad * 2.0f - (compact ? u * 2.0f + pad : 0.0f)).c_str());
    if (share >= 0.0f) {
        const float barY = end.y - pad - 3.0f * s;
        draw->AddRectFilled(ImVec2(at.x + pad, barY), ImVec2(end.x - pad, barY + 4.0f * s), ImGui::GetColorU32(ImVec4(1, 1, 1, 0.12f)), 2.0f * s);
        if (share > 0.0f) draw->AddRectFilled(ImVec2(at.x + pad, barY), ImVec2(at.x + pad + (size.x - pad * 2.0f) * std::min(share, 1.0f), barY + 4.0f * s), ImGui::GetColorU32(Accent), 2.0f * s);
    }
    return pressed;
}

bool LauncherApp::QuitRequested() const { return quitRequested_; }

bool LauncherApp::CloseRequested() {
    if (!job_.Busy() && !session_) return true;
    if (finishing_) {  // nothing to ask: it closes once the saves are back (and synced)
        closeAfterJob_ = true;
        return false;
    }
    askClose_ = true;
    if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) {  // closed from the taskbar: the question has to be seen
        SDL_RestoreWindow(window_);
        SDL_RaiseWindow(window_);
    }
    return false;
}

void LauncherApp::SetStartRequest(std::optional<LaunchRequest> request) { pendingRequest_ = std::move(request); }

void LauncherApp::SetJustUpdated() {
#ifdef LAUNCHER_VERSION
    message_ = Message{Green, T("Launcher updated"), std::string(T("You're on AnyPS5 Launcher ")) + LAUNCHER_VERSION + "."};
#endif
}

std::filesystem::path LauncherApp::RequestFile() const { return launcherFolder_ / "anyps5-launcher.request"; }

void LauncherApp::HandleRequests() {
    const Uint64 now = SDL_GetTicks();
    if (now >= nextRequestCheck_) {
        nextRequestCheck_ = now + 500;
        std::error_code error;
        if (std::filesystem::exists(RequestFile(), error)) {
            std::ifstream stream(RequestFile(), std::ios::binary);
            std::string line;
            std::getline(stream, line);
            stream.close();
            std::filesystem::remove(RequestFile(), error);
            if (auto request = ParseRequest(line)) pendingRequest_ = request;
            // Another start of the launcher (a link, or the menu): come to the front.
            SDL_RestoreWindow(window_);
            SDL_RaiseWindow(window_);
        }
    }
    if (!pendingRequest_ || !scanned_) return;
    const auto request = *pendingRequest_;
    pendingRequest_.reset();
    const GameEntry* found = nullptr;
    for (const auto& game : result_.games) {
        if (game.metadata.titleId != request.titleId) continue;
        if (found == nullptr || (InstallFor(*found) == nullptr && InstallFor(game) != nullptr)) found = &game;  // the installed copy first
    }
    if (found == nullptr) {
        message_ = Message{Amber, T("Link"), request.titleId + T(" isn't in the games folder")};
        return;
    }
    selected_ = ToUtf8(found->location);
    if (request.kind == LaunchRequest::Kind::Play && !session_) {
        if (const auto reason = PlayBlocker(*found); reason.empty()) Play(*found);
        else message_ = Message{Amber, T("Can't play ") + found->metadata.name, reason};
    }
}

void LauncherApp::CopyLink(const GameEntry& game, LaunchRequest::Kind kind) {
    const auto link = LinkFor({kind, game.metadata.titleId});
    SDL_SetClipboardText(link.c_str());
    message_ = Message{Green, T("Link copied"), link + T(" (paste it in a shortcut, Steam, a browser...)")};
}

void LauncherApp::MakeShortcut(const GameEntry& game, ShortcutPlace place) {
    try {
        const auto file = CreateGameShortcut(place, game.metadata.titleId, game.metadata.name, game.icon, layout_.library / "shortcuts");
        message_ = Message{Green, T("Shortcut created"), ToUtf8(file)};
    } catch (const std::exception& failure) {
        message_ = Message{Red, T("Can't create the shortcut"), ReadableText(failure.what())};
    }
}

void LauncherApp::CheckAnyPS5Update() {
    // The releases of where the AnyPS5 in use came from (the official one for a local build or none).
    if (anyps5Releases_.Running()) return;
    const auto* inUse = FindVersion(versions_, settings_.anyps5Version);
    const std::string repository = inUse != nullptr && !inUse->Local() ? inUse->repository : std::string(OfficialRepository);
    anyps5Releases_.Start([repository] {
        ReleaseList list;
        list.repository = repository;
        try {
            list.releases = ParseReleases(HttpGetText(ReleasesUrl(repository)));
        } catch (const std::exception& failure) {
            list.error = ReadableText(failure.what());
        }
        return list;
    });
}

std::optional<Release> LauncherApp::AnyPS5Update() const {
    // The newest usable release (no prereleases), while it isn't among the downloaded versions.
    if (!anyps5Latest_ || !anyps5Latest_->error.empty()) return std::nullopt;
    auto newest = NewestRelease(anyps5Latest_->releases);
    if (!newest || IsInstalled(anyps5Latest_->repository, newest->tag)) return std::nullopt;
    return newest;
}

void LauncherApp::CheckLauncherUpdate() {
    if (launcherReleases_.Running()) return;
    launcherChecked_ = false;
    launcherReleases_.Start([] {
        ReleaseList list;
        list.repository = LauncherRepository;
        try {
            list.releases = ParseReleases(HttpGetText(ReleasesUrl(LauncherRepository)));
        } catch (const std::exception& failure) {
            list.error = ReadableText(failure.what());
        }
        return list;
    });
}

std::filesystem::path LauncherApp::LauncherExe() const {
#ifdef _WIN32
    wchar_t path[1024];
    win::ExePath(path, 1024);
    return std::filesystem::path(path);
#else
    std::error_code error;
    if (auto self = std::filesystem::read_symlink("/proc/self/exe", error); !error) return self;
    return launcherFolder_ / LauncherExeName;
#endif
}

void LauncherApp::StartLauncherUpdate() {
    if (!launcherUpdate_) return;
    if (stagedLauncher_ && !stagedLauncher_->error.empty()) stagedLauncher_.reset();
    StageLauncher();
    openLauncherUpdate_ = true;
}

void LauncherApp::StageLauncher() {
    if (!launcherUpdate_ || launcherStager_.Running() || updateApplied_) return;
    if (stagedLauncher_ && stagedLauncher_->tag == launcherUpdate_->release.tag) return;  // done, or failed: retried on click
    stageControl_ = std::make_shared<JobControl>();
    launcherStager_.Start([update = *launcherUpdate_, folder = launcherFolder_, control = stageControl_] {
        StagedLauncher staged;
        staged.tag = update.release.tag;
        try {
            staged.exe = StageLauncherUpdate(update, folder, HttpDownload, RunToFile, *control);
        } catch (const std::exception& failure) {
            staged.error = ReadableText(failure.what());
        }
        return staged;
    });
}

bool LauncherApp::LauncherUpdateReady() const {
    return launcherUpdate_ && stagedLauncher_ && stagedLauncher_->tag == launcherUpdate_->release.tag && !stagedLauncher_->exe.empty();
}

int LauncherApp::StagePercent() const {
    if (!stageControl_ || stageControl_->Total() == 0) return 0;
    return static_cast<int>(std::min<std::uint64_t>(100, stageControl_->Done() * 100 / stageControl_->Total()));
}

void LauncherApp::ApplyLauncherUpdate(bool restart) {
    if (updateApplied_ || !LauncherUpdateReady()) return;
    try {
        SwapLauncherExe(LauncherExe(), stagedLauncher_->exe);
        updateApplied_ = true;
    } catch (const std::exception& failure) {
        if (restart) message_ = Message{Red, T("Can't update the launcher"), ReadableText(failure.what())};
        return;
    }
    if (restart) RestartLauncher();
}

void LauncherApp::RestartLauncher() {
    std::vector<std::string> arguments{ToUtf8(LauncherExe()), "--updated"};
    WindowPlacement placement;
    SDL_GetWindowPosition(window_, &placement.x, &placement.y);
    SDL_GetWindowSize(window_, &placement.width, &placement.height);
    placement.maximized = (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) != 0;
    arguments.push_back(FormatWindowArgument(placement));
    for (const auto& game : result_.games) {
        if (ToUtf8(game.location) == selected_ && !game.metadata.titleId.empty()) {
            arguments.push_back("--game");
            arguments.push_back(game.metadata.titleId);
        }
    }
    std::vector<const char*> pointers;
    for (const auto& argument : arguments) pointers.push_back(argument.c_str());
    pointers.push_back(nullptr);
    SDL_PropertiesID properties = SDL_CreateProperties();
    SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, const_cast<char**>(pointers.data()));
    SDL_SetBooleanProperty(properties, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    SDL_Process* process = SDL_CreateProcessWithProperties(properties);
    SDL_DestroyProperties(properties);
    if (process == nullptr) {
        message_ = Message{Amber, T("Updated"), T("Start the launcher again to use the new version.")};
        return;
    }
    SDL_DestroyProcess(process);  // it runs on by itself
    quitRequested_ = true;
}

void LauncherApp::DrawCloseConfirm() {
    if (askClose_) {
        askClose_ = false;
        if ((job_.Busy() || session_) && !closeAfterJob_) ImGui::OpenPopup("Close the launcher?");
    }
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 30.0f, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * s, 20.0f * s));
    if (ImGui::BeginPopupModal("Close the launcher?", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        if (!job_.Busy() && !session_) {
            // It ended while the question was open: nothing to ask any more.
            ImGui::CloseCurrentPopup();
        }
        const bool playing = session_ != nullptr;
        ImGui::PushFont(nullptr, style.FontSizeBase * 1.25f);
        ImGui::TextUnformatted(playing ? T("A game is still running") : T("A task is still running"));
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 4.0f * s));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(Amber, "%s", playing ? session_->Name().c_str() : job_.Title().c_str());
        const auto& control = job_.Control();
        if (!playing && control.Total() > 0) {
            ImGui::ProgressBar(static_cast<float>(static_cast<double>(control.Done()) / static_cast<double>(control.Total())), ImVec2(-FLT_MIN, 6.0f * s), "");
        }
        ImGui::Dummy(ImVec2(0, 4.0f * s));
        ImGui::TextColored(Dim, "%s", playing ? T("Closing the launcher ends the game too, and what you haven't saved in it is lost. Close anyway?")
                                      : job_.Cancellable()
                                          ? T("Closing stops it first, as its Cancel button does. Close anyway?")
                                          : T("This task can't be stopped half way: the launcher closes as soon as it ends. Close then?"));
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 10.0f * s));
        const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
        const float buttonWidth = ImGui::GetFontSize() * 9.0f;
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - style.WindowPadding.x - buttonWidth * 2.0f - style.ItemSpacing.x);
        const char* keep = playing ? T("Keep playing") : T("Keep running");
        if (ImGui::Button(keep, FitLabel(keep, ImVec2(buttonWidth, buttonHeight))) || BackPressed()) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (PrimaryButton(playing ? T("End game and close") : job_.Cancellable() ? T("Stop and close") : T("Close when done"), ImVec2(buttonWidth, buttonHeight))) {
            // The launcher closes once the game's saves are back in the profile (and synced).
            if (playing) session_->Stop();
            else if (job_.Cancellable()) job_.Control().Cancel();
            closeAfterJob_ = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

void LauncherApp::DrawLauncherUpdate() {
    if (openLauncherUpdate_) {
        ImGui::OpenPopup("Launcher update");
        openLauncherUpdate_ = false;
    }
    FollowWindow(0.50f, 0.62f);
    if (!BeginDialog("Launcher update")) return;
    if (!launcherUpdate_) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const auto& release = launcherUpdate_->release;
    const auto& style = ImGui::GetStyle();
    std::string note = T("You have ");
#ifdef LAUNCHER_VERSION
    note += std::string("v") + LAUNCHER_VERSION;
#endif
    if (release.publishedAt.size() >= 10) note += T(". Released ") + release.publishedAt.substr(0, 10);
    note += ".";
    bool close = DialogHeader((T("AnyPS5 Launcher ") + release.tag).c_str(), note.c_str());
    const float footer = ImGui::GetFrameHeight() * 1.3f + style.ItemSpacing.y * 3 + ImGui::GetTextLineHeightWithSpacing();
    ImGui::BeginChild("update-notes", ImVec2(0, -footer), ImGuiChildFlags_Borders);
    const auto lines = ReleaseNoteLines(release.notes);
    ImGui::PushTextWrapPos(0.0f);
    if (lines.empty()) ImGui::TextColored(Dim, "%s", T("No notes for this release."));
    for (const auto& line : lines) {
        if (line.text.empty()) {
            ImGui::Spacing();
        } else if (line.heading) {
            // "New", "Fixed": larger and in the accent colour, so the groups stand out.
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.15f);
            ImGui::TextColored(Accent, "%s", line.text.c_str());
            ImGui::PopFont();
        } else {
            ImGui::TextUnformatted(line.text.c_str());
        }
    }
    ImGui::PopTextWrapPos();
    ImGui::EndChild();

    // What happens next, in one line.
    if (LauncherUpdateReady()) {
        ImGui::TextColored(session_ ? Amber : Green, "%s",
                           session_ ? T("Ready. Restart after the game closes, or it goes in place when you close the launcher.") : T("Ready. Restarting takes a second; you come back to the same game."));
    } else if (launcherStager_.Running()) {
        const float fraction = static_cast<float>(StagePercent()) / 100.0f;
        ImGui::ProgressBar(fraction, ImVec2(-FLT_MIN, ImGui::GetTextLineHeight()), T("Downloading..."));
    } else if (stagedLauncher_ && !stagedLauncher_->error.empty()) {
        ImGui::TextColored(Red, "%s", Elide(T("Download failed: ") + stagedLauncher_->error, ImGui::GetContentRegionAvail().x).c_str());
    } else {
        ImGui::TextColored(Dim, "%s", T("Getting it ready..."));
    }
    ImGui::Spacing();
    const float buttonWidth = ImGui::GetFontSize() * 7.5f;
    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    // On the left, the same size as Later and Restart now.
    if (ImGui::Button(T("All changes on GitHub"), ImVec2(ImGui::CalcTextSize(T("All changes on GitHub")).x + ImGui::GetFontSize() * 2.0f, buttonHeight))) {
        SDL_OpenURL(("https://github.com/" + std::string(LauncherRepository) + "/releases/tag/" + release.tag).c_str());
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("This release's page, in your browser"));
    ImGui::SameLine();
    if (stagedLauncher_ && !stagedLauncher_->error.empty() && !launcherStager_.Running()) {
        if (ImGui::Button(T("Try again"), FitLabel(T("Try again"), ImVec2(buttonWidth, buttonHeight)))) {
            stagedLauncher_.reset();
            StageLauncher();
        }
        ImGui::SameLine();
    }
    ImGui::SameLine(ImGui::GetContentRegionMax().x - buttonWidth * 2 - style.ItemSpacing.x);
    if (ImGui::Button(T("Later"), FitLabel(T("Later"), ImVec2(buttonWidth, buttonHeight)))) close = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Keep going; the update goes in place when you close the launcher."));
    ImGui::SameLine();
    ImGui::BeginDisabled(!LauncherUpdateReady() || session_ != nullptr || job_.Busy());
    if (PrimaryButton(T("Restart now"), ImVec2(buttonWidth, buttonHeight))) {
        ApplyLauncherUpdate(true);
        close = true;
    }
    ImGui::EndDisabled();
    if (close) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

std::string LauncherApp::UrlEncode(std::string_view text) {
    std::string out;
    for (const unsigned char c : text) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", c);
            out += hex;
        }
    }
    return out;
}

// The settings for a report others read: a microphone's name can hold its owner's.
static std::vector<std::pair<std::string, std::string>> ReportedSettings(const PcSettings& pc, const GameSettings& settings) {
    auto env = RunSettingsEnvironment(pc, settings);
    for (auto& [name, value] : env) {
        if (name == "ANYPS5_AUDIO_IN_DEVICE") value = "(set)";
    }
    return env;
}

void LauncherApp::OpenIssue(const GameEntry& game) {
    const auto& serial = game.metadata.titleId;
    const auto found = diagnoses_.find(serial);
    const std::string headline = found != diagnoses_.end() ? found->second.headline : "a problem";
    const std::string title = game.metadata.name + " (" + serial + ") v" + game.metadata.contentVersion + ": " + headline;
    std::string body = "**What happened**\n\n" + headline + "\n";
    if (found != diagnoses_.end() && !found->second.detail.empty()) body += "\n```\n" + found->second.detail + "\n```\n";
    body += "\n**Game**: " + game.metadata.name + " (" + serial + ") v" + game.metadata.contentVersion + ", " + std::string(ToString(game.format)) + "\n";
    body += "**AnyPS5**: " + VersionLabelFor(serial) + (StateFor(serial).version.empty() ? std::string() : " (relinker " + StateFor(serial).version + ")") + "\n";
    body += "**System**: " + SystemDescription() + "\n";
    const auto gameSettings = LoadGameSettings(layout_.GameSettingsFile(serial));
    const auto env = ReportedSettings(settings_.pc, gameSettings);
    if (!env.empty()) {
        body += "**Settings**:";
        for (const auto& [name, value] : env) body += " `" + name + "=" + value + "`";
        body += "\n";
    }
    for (const auto& [label, options] : {std::pair<const char*, const LaunchOptions*>{"Launch options for every game", &settings_.launch}, std::pair<const char*, const LaunchOptions*>{"Launch options", &gameSettings.launch}}) {
        if (const auto text = DescribeLaunchOptions(*options); !text.empty()) body += "**" + std::string(label) + "**: `" + text + "`\n";
    }
    body += "\n_Sent from AnyPS5 Launcher. Attach the report file from \"Make a report\" (library\\reports) for the log._\n";
    const auto url = "https://github.com/boykopovar/AnyPS5/issues/new?title=" + UrlEncode(RedactPersonal(title)) + "&body=" + UrlEncode(RedactPersonal(body));
    SDL_OpenURL(url.c_str());
}

void LauncherApp::StartBackUpSaves(const std::string& serial) {
    if (session_ || job_.Busy()) return;
    const auto layout = layout_;
    job_.Start(T("Back up saves: ") + serial, false, [layout, serial](JobControl& control) {
        const auto zip = BackUpSaves(layout, serial, control);
        return T("Saves and trophies of profile ") + layout.profile + T(" are in ") + ToUtf8(zip);
    });
}

void LauncherApp::StartRestoreSaves(const std::string& serial, const std::filesystem::path& backup) {
    if (session_ || job_.Busy()) return;
    const auto layout = layout_;
    job_.Start(T("Restore saves: ") + serial, false, [layout, serial, backup](JobControl& control) {
        const auto kept = RestoreSaves(layout, serial, backup, control);
        return T("Restored ") + ToUtf8(backup.filename()) + (kept ? T("; the saves you had are kept in ") + ToUtf8(kept->filename()) : std::string());
    });
}

void LauncherApp::ClearShaderCache(const std::string& serial) {
    try {
        std::filesystem::remove_all(layout_.ShaderCache(serial));  // rebuilt by AnyPS5; can be gigabytes, so not to the Recycle Bin
        message_ = Message{Green, T("Shader cache cleared"), serial + T(" builds it again at its next start.")};
    } catch (const std::exception& failure) {
        message_ = Message{Red, T("Can't clear the shader cache"), ReadableText(failure.what())};
    }
}

std::string LauncherApp::FolderSize(const std::filesystem::path& folder) {
    std::uint64_t total = 0;
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        if (it->is_regular_file(error)) total += it->file_size(error);
    }
    return FormatBytes(total);
}

void LauncherApp::MakeReport(const GameEntry& game) {
    const auto& serial = game.metadata.titleId;
    std::string text = "AnyPS5 Launcher report\n======================\n\n";
    const auto now = std::time(nullptr);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    text += "Created:   " + std::string(stamp) + "\n";
#ifdef LAUNCHER_VERSION
    text += "Launcher:  " + std::string(LAUNCHER_VERSION) + "\n";
#endif
    text += "System:    " + SystemDescription() + ", " + std::to_string(SDL_GetNumLogicalCPUCores()) + " CPU threads, " + std::to_string(SDL_GetSystemRAM()) + " MiB RAM\n";
    text += "AnyPS5:    " + CurrentVersionLabel() + (anyps5_.version.empty() ? std::string() : " (relinker " + anyps5_.version + ")") + "\n\n";
    text += "Game:      " + game.metadata.name + " (" + serial + ") v" + game.metadata.contentVersion + ", " + std::string(ToString(game.format)) + "\n";
    if (const auto* manifest = InstallFor(game)) {
        text += "Installed: " + manifest->installedAt + " with relinker " + manifest->relinkerVersion + "\n";
        std::string arguments;
        for (const auto& argument : manifest->arguments) arguments += " " + argument;
        text += "Relinker arguments:" + arguments + "\n";
    } else {
        text += "Installed: no\n";
    }
    text += "eboot.bin: " + std::string(ToString(game.executable.kind)) + "; modules: " + std::to_string(game.modules.elf) + " ELF, " + std::to_string(game.modules.self) + " SELF\n";
    text += "Profile language: " + LanguageLabel(profileSettings_.language) + "\n";
    const auto settings = LoadGameSettings(layout_.GameSettingsFile(serial));
    text += "Game settings:";
    const auto env = ReportedSettings(settings_.pc, settings);
    if (env.empty()) text += " AnyPS5's defaults";
    for (const auto& [name, value] : env) text += " " + name + "=" + value;
    text += "\n";
    for (const auto& [label, options] : {std::pair<const char*, const LaunchOptions*>{"Launch options for every game", &settings_.launch}, std::pair<const char*, const LaunchOptions*>{"Launch options", &settings.launch}}) {
        if (const auto described = DescribeLaunchOptions(*options); !described.empty()) text += std::string(label) + ": " + described + "\n";
    }
    text += "Controllers:";
    int count = 0;
    if (SDL_JoystickID* pads = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count; ++i) {
            const char* name = SDL_GetGamepadNameForID(pads[i]);
            text += std::string(i == 0 ? " " : ", ") + (name != nullptr ? name : "a gamepad");
        }
        SDL_free(pads);
    }
    if (count == 0) text += " none";
    text += "\n\n";
    if (const auto found = diagnoses_.find(serial); found != diagnoses_.end()) {
        text += "Last run:  " + found->second.headline + "\n";
        if (!found->second.detail.empty()) text += "           " + found->second.detail + "\n";
    }
    const auto log = LatestRunLog(layout_, serial);
    if (log) {
        auto reportFile = *log;
        reportFile.replace_extension(".report.json");
        std::ifstream report(reportFile, std::ios::binary);
        if (report) {
            text += "\n--- " + ToUtf8(reportFile.filename()) + " ---\n";
            text += std::string(std::istreambuf_iterator<char>(report), std::istreambuf_iterator<char>()) + "\n";
        }
    }
    for (const auto& file : {layout_.InputConfig(), layout_.GameInputConfig(serial)}) {
        std::ifstream input(file, std::ios::binary);
        if (!input) continue;
        text += "\n--- " + ToUtf8(file.filename()) + " ---\n" + std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()) + "\n";
    }
    if (log) {
        text += "\n--- end of " + ToUtf8(log->filename()) + " ---\n" + ReadLogTail(*log, 96 * 1024) + "\n";
    }
    try {
        const auto folder = layout_.library / "reports";
        std::filesystem::create_directories(folder);
        std::string name = serial + "-" + std::string(stamp) + ".txt";
        std::replace(name.begin(), name.end(), ':', '-');
        std::replace(name.begin(), name.end(), ' ', '_');
        const auto file = folder / FromUtf8(name);
        WriteFileAtomically(file, RedactPersonal(text));
        message_ = Message{Green, T("Report saved"), ToUtf8(file) + T(" (read it before you share it)")};
        OpenPath(file);
    } catch (const std::exception& failure) {
        message_ = Message{Red, T("Can't write the report"), ReadableText(failure.what())};
    }
}

void LauncherApp::DrawLaunchScreen() {
    if (!launching_) return;
    if (!session_) {
        launching_ = false;
        return;
    }
    // That question comes first, and isn't minimized away when the game's window shows.
    if (askClose_ || ImGui::IsPopupOpen("Close the launcher?")) return;
    const float elapsed = static_cast<float>(SDL_GetTicks() - launchStarted_) / 1000.0f;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    const bool shown = session_->WindowRect(x, y, w, h) && w > 0;
    if (shown || (session_->Started() && elapsed > 25.0f)) {
        launching_ = false;
        if (shown && settings_.hideWhilePlaying) {
            SDL_MinimizeWindow(window_);
            minimizedForGame_ = true;
        }
        return;
    }
    // With the console open, the log tells how the start goes: nothing goes over the launcher.
    if (!settings_.console.empty() && !tvOn_ && !ImGui::IsPopupOpen("Starting")) return;
    if (!ImGui::IsPopupOpen("Starting")) ImGui::OpenPopup("Starting");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28.0f * scale_, 24.0f * scale_));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f * scale_);
    const bool open = ImGui::BeginPopupModal("Starting", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove);
    ImGui::PopStyleVar(2);
    if (!open) return;
    const GameEntry* game = nullptr;
    for (const auto& entry : result_.games) {
        if (IsRunning(entry)) game = &entry;
    }
    const float art = ImGui::GetFontSize() * 9;
    if (game != nullptr) {
        if (auto* texture = icons_->Get(game->location, game->icon)) {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), at, ImVec2(at.x + art, at.y + art), ImVec2(0, 0),
                                                        ImVec2(1, 1), IM_COL32_WHITE, 14.0f * scale_);
            ImGui::Dummy(ImVec2(art, art));
        }
    }
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.3f);
    ImGui::TextUnformatted(session_->Name().c_str());
    ImGui::PopFont();
    // Three dots that take turns.
    const int dots = static_cast<int>(elapsed * 3.0f) % 4;
    ImGui::TextColored(Dim, T("Starting%s  %.0f s"), std::string(static_cast<std::size_t>(dots), '.').c_str(), static_cast<double>(elapsed));
    ImGui::TextColored(Dim, "%s", session_->Started() || elapsed < 1.0f ? T("The first start of a game takes longest: shaders are compiled.")
                                                                       : T("Its saves are being moved to it: this takes longer when they are on another drive."));
    ImGui::Spacing();
    if (ImGui::Button(T("Hide"))) launching_ = false;
    ImGui::SameLine();
    if (ImGui::Button(T("Stop"))) session_->Stop();
    if (!launching_) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void LauncherApp::WatchTrophies(bool now) {
    if (!session_) {
        watchPrimed_ = false;
        return;
    }
    if (!session_->Started() || finishing_) return;  // its trophies are being moved
    const Uint64 ticks = SDL_GetTicks();
    if (!now && ticks < nextWatch_) return;
    nextWatch_ = ticks + 500;
    const auto& home = session_->Plan().workingDirectory;
    const auto records = ReadTrophyRecords(home / "_trophy");
    if (!watchPrimed_) {
        seenUnlocks_ = records.unlocks;
        watchPrimed_ = true;
        runTrophies_.reset();
        for (const auto& game : result_.games) {
            if (game.home.empty() || game.home != home) continue;
            try {
                auto package = OpenGamePackage(game);
                runTrophies_ = LoadTrophies(*package, TrophyLanguagesFor(CurrentLanguage()), ParseTrophyKey(settings_.ps4TrophyKey));
            } catch (const std::exception&) {
            }
            break;
        }
        return;
    }
    for (const auto& [key, tick] : records.unlocks) {
        if (!seenUnlocks_.emplace(key, tick).second || !settings_.trophyPopups) continue;
        ToastItem item;
        item.game = session_->Name();
        item.name = T("Trophy ") + std::to_string(key.second);
        if (runTrophies_) {
            for (const auto& trophy : runTrophies_->trophies) {
                if (trophy.label != key.first || trophy.id != key.second) continue;
                item.grade = trophy.grade;
                item.name = trophy.name.empty() ? item.name : trophy.name;
                item.detail = trophy.detail;
                item.icon = trophy.icon;
                break;
            }
        }
        std::optional<SDL_Rect> area;
        SDL_Rect rect{};
        if (session_->WindowRect(rect.x, rect.y, rect.w, rect.h) && rect.w > 0 && rect.h > 0) area = rect;
        toast_->Push(std::move(item), area, settings_);
    }
}

std::string LauncherApp::GameKey(const GameEntry& game) { return ToUtf8(game.location); }

std::filesystem::path LauncherApp::TrophyRecordsFor(const GameEntry& game) const {
    if (!game.home.empty() && HasSession(game.home)) return game.home / "_trophy";
    return layout_.Trophies(game.metadata.titleId);
}

void LauncherApp::StartGameLoads() {
    const auto* game = SelectedGame();
    if (game == nullptr) return;
    const auto key = GameKey(*game);
    if (!artLoader_.Running() && artAsked_.insert(key).second) {
        auto copy = *game;
        // Shrunk only as far as the screen still shows every pixel of it.
        int screen = 1920;
        if (const auto* mode = SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(window_))) {
            screen = std::max(screen, static_cast<int>(static_cast<float>(mode->w) * mode->pixel_density));
        }
        artLoader_.Start([copy, key, screen] {
            ArtLoad load{key, {}};
            try {
                auto package = OpenGamePackage(copy);
                // PS5 games keep their background in pic0.png; many PS4 games have only
                // pic1.png (and some dumps write the names in capitals).
                for (const char* name : {"sce_sys/pic0.png", "sce_sys/pic1.png", "sce_sys/PIC0.PNG", "sce_sys/PIC1.PNG"}) {
                    if (auto png = package->ReadAll(name, 32u << 20); png && !png->empty()) {
                        load.picture = DecodePicture(png->data(), png->size(), screen - 1);
                        break;
                    }
                }
            } catch (const std::exception&) {
            }
            return load;
        });
    }
    if (!trophyLoader_.Running() && trophyAsked_.insert(key).second) {
        auto copy = *game;
        const auto records = TrophyRecordsFor(*game);
        const auto languages = TrophyLanguagesFor(CurrentLanguage());
        const auto ps4Key = ParseTrophyKey(settings_.ps4TrophyKey);
        trophyLoader_.Start([copy, key, records, languages, ps4Key] {
            TrophyLoad load{key, std::nullopt};
            try {
                auto package = OpenGamePackage(copy);
                load.set = LoadTrophies(*package, languages, ps4Key);
                if (load.set) ApplyTrophyRecords(*load.set, ReadTrophyRecords(records));
            } catch (const std::exception&) {
                load.set.reset();
            }
            return load;
        });
    }
}

void LauncherApp::KeepArtwork(const ArtLoad& load) {
    std::erase_if(art_, [&](const Artwork& art) { return art.key == load.key; });
    if (load.picture.rgba.empty()) {
        artTextures_->Forget(FromUtf8(load.key));
        return;
    }
    art_.push_back({load.key, artTextures_->Put(FromUtf8(load.key), load.picture), load.picture.rgba.size()});
    // The ones not shown for longest go; they are read again when their game is selected.
    constexpr std::size_t Budget = 64u << 20;
    std::size_t total = 0;
    for (const auto& art : art_) total += art.bytes;
    const auto* selected = SelectedGame();
    const auto shown = selected != nullptr ? GameKey(*selected) : std::string();
    for (auto it = art_.begin(); it != art_.end() && total > Budget;) {
        if (it->key == shown) {
            ++it;
            continue;
        }
        total -= it->bytes;
        artAsked_.erase(it->key);
        artTextures_->Forget(FromUtf8(it->key));
        it = art_.erase(it);
    }
}

SDL_Texture* LauncherApp::ArtworkOf(const GameEntry& game) {
    const auto found = std::find_if(art_.begin(), art_.end(), [key = GameKey(game)](const Artwork& art) { return art.key == key; });
    if (found == art_.end()) return nullptr;
    std::rotate(found, found + 1, art_.end());  // shown last
    return art_.back().texture;
}

void LauncherApp::DrawArtwork(const GameEntry& game, ImVec2 at, ImVec2 size) {
    auto* texture = ArtworkOf(game);
    if (texture == nullptr) return;
    float width = 0;
    float height = 0;
    SDL_GetTextureSize(texture, &width, &height);
    if (width <= 0 || height <= 0) return;
    const float shown = std::floor(std::min(size.y, size.x * 0.75f));  // the top of the panel only, on a whole pixel
    // Cover: crop the picture to the shown area's shape.
    ImVec2 uv0(0, 0);
    ImVec2 uv1(1, 1);
    const float aspect = size.x / shown;
    if (width / height > aspect) {
        const float cut = (1.0f - aspect * height / width) * 0.5f;
        uv0.x = cut;
        uv1.x = 1.0f - cut;
    } else {
        const float cut = (1.0f - width / (aspect * height)) * 0.5f;
        uv0.y = cut;
        uv1.y = 1.0f - cut;
    }
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(at, ImVec2(at.x + size.x, at.y + size.y), false);
    const float rounding = ImGui::GetStyle().ChildRounding;
    const bool dark = WantDark(settings_.theme);
    draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), at, ImVec2(at.x + size.x, at.y + shown), uv0, uv1,
                          ImGui::GetColorU32(ImVec4(1, 1, 1, dark ? 0.55f : 0.40f)), rounding, ImDrawFlags_RoundCornersTop);
    const ImU32 clear = ImGui::GetColorU32(Fade(Card, 0.25f));
    const ImU32 solid = ImGui::GetColorU32(Card);
    // The wash over the top part and the fade below it meet on one whole pixel, and
    // the wash is drawn without a soft edge: its anti-aliased bottom edge left a
    // lighter line across the picture where the two met.
    const float washEnd = std::floor(shown * 0.35f);
    const auto flags = draw->Flags;
    draw->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    draw->AddRectFilled(at, ImVec2(at.x + size.x, at.y + washEnd), clear, rounding, ImDrawFlags_RoundCornersTop);
    draw->Flags = flags;
    draw->AddRectFilledMultiColor(ImVec2(at.x, at.y + washEnd), ImVec2(at.x + size.x, at.y + shown), clear, clear, solid, solid);
    // The picture's anti-aliased edge reaches a pixel or two below `shown`, past the
    // fade: cover it with the card colour, or it shows as a bright line.
    draw->AddRectFilled(ImVec2(at.x, at.y + shown - 1.0f), ImVec2(at.x + size.x, at.y + shown + 3.0f * scale_), solid);
    draw->PopClipRect();
}

void LauncherApp::DrawDetails(const GameEntry& game) {
    ImGui::PushTextWrapPos(0.0f);  // everything in the panel wraps to its width
    DrawDetailsBody(game);
    ImGui::PopTextWrapPos();
}

void LauncherApp::DrawDetailsBody(const GameEntry& game) {
    const auto& style = ImGui::GetStyle();
    const float width = ImGui::GetContentRegionAvail().x;
    const float art = std::min(width, 280.0f * scale_);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (width - art) * 0.5f);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    if (auto* texture = icons_->Get(game.location, game.icon)) {
        draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(texture)), at, ImVec2(at.x + art, at.y + art), ImVec2(0, 0), ImVec2(1, 1),
                              IM_COL32_WHITE, 12.0f * scale_);
    } else {
        draw->AddRectFilled(at, ImVec2(at.x + art, at.y + art), ImGui::GetColorU32(Placeholder), 12.0f * scale_);
    }
    ImGui::Dummy(ImVec2(art, art));
    ImGui::Dummy(ImVec2(0, 4.0f * scale_));

    // The name, then small chips: platform, serial, version, kind of copy.
    ImGui::PushFont(nullptr, style.FontSizeBase * 1.35f);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(game.metadata.name.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    {
        const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        bool first = true;
        const auto chip = [&](const std::string& text, ImVec4 color, const char* tip) {
            const float w = ImGui::CalcTextSize(text.c_str()).x + 16.0f * ImGui::GetStyle().FontScaleDpi;
            if (!first) {
                ImGui::SameLine(0.0f, 6.0f * scale_);
                if (ImGui::GetCursorScreenPos().x + w > right) ImGui::NewLine();
            }
            first = false;
            Pill(text.c_str(), color);
            if (tip != nullptr && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        };
        if (const auto platform = PlatformOf(game.metadata.titleId); !platform.empty()) chip(platform, Accent, nullptr);
        chip(game.metadata.titleId, Dim, T("Title ID"));
        if (!game.metadata.contentVersion.empty()) chip("v" + game.metadata.contentVersion, Dim, T("The game's version"));
        chip(std::string(ToString(game.format)), Dim, game.format == PackageFormat::Zar ? T("A .zar archive: the launcher reads it without unpacking") : T("A game folder"));
        const auto badge = BadgeFor(game);
        if (badge.text != nullptr) chip(badge.text, badge.color, nullptr);
    }
    if (GroupByTitleId(result_.games).at(game.metadata.titleId).size() > 1) {
        Pill(T("Another copy of this game is in the list"), Amber);
    }
    ImGui::Dummy(ImVec2(0, 6.0f * scale_));

    // The main action, big, with a menu button for everything else beside it.
    const auto* manifest = InstallFor(game);
    const float full = ImGui::GetContentRegionAvail().x;
    const float buttonHeight = ImGui::GetFrameHeight() * 1.5f;
    const float menuWidth = buttonHeight;
    const float mainWidth = full - menuWidth - style.ItemSpacing.x;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f * scale_);
    std::string hint;
    ImVec4 hintColor = Dim;
    const ImVec2 mainAt = ImGui::GetCursorScreenPos();
    bool mainGlyph = false;
    if (IsRunning(game)) {
        if (PrimaryButton(T("Stop"), ImVec2(mainWidth, buttonHeight)) && !JustLaunched()) session_->Stop();
    } else if (manifest != nullptr) {
        const auto reason = PlayBlocker(game);
        ImGui::BeginDisabled(!reason.empty());
        if (PrimaryButton(T("Play"), ImVec2(mainWidth, buttonHeight))) Play(game);
        ImGui::EndDisabled();
        if (!reason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", reason.c_str());
        mainGlyph = true;
    } else {
        if (NeedsSelfConversion(game)) {
            ImGui::BeginDisabled(job_.Busy());
            if (PrimaryButton(T("Convert SELF to ELF"), ImVec2(mainWidth, buttonHeight))) StartConvertSelf(game);
            ImGui::EndDisabled();
            hint = T("Needed before Install; the originals are zipped first.");
        } else {
            const auto reason = InstallBlocker(game);
            ImGui::BeginDisabled(!reason.empty());
            if (PrimaryButton(T("Install"), ImVec2(mainWidth, buttonHeight))) StartInstall(game);
            ImGui::EndDisabled();
            hint = reason;
            hintColor = Amber;
        }
    }
    if (mainGlyph) {
        // A play triangle before the word.
        auto* list = ImGui::GetWindowDrawList();
        const float h = ImGui::GetFontSize() * 0.62f;
        const float textWidth = ImGui::CalcTextSize(T("Play")).x;
        const float x = mainAt.x + (mainWidth - textWidth) * 0.5f - h - 8.0f * scale_;
        const float y = mainAt.y + buttonHeight * 0.5f;
        list->AddTriangleFilled(ImVec2(x, y - h * 0.6f), ImVec2(x + h * 0.9f, y), ImVec2(x, y + h * 0.6f), IM_COL32(255, 255, 255, 255));
    }
    ImGui::SameLine();
    if (ImGui::Button("##details-more", ImVec2(menuWidth, buttonHeight))) ImGui::OpenPopup("details-actions");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("All actions"));
    {
        const ImVec2 b = ImGui::GetItemRectMin();
        auto* list = ImGui::GetWindowDrawList();
        for (int i = -1; i <= 1; ++i) {
            list->AddCircleFilled(ImVec2(b.x + menuWidth * 0.5f + static_cast<float>(i) * 6.0f * scale_, b.y + buttonHeight * 0.5f), 2.0f * scale_, ImGui::GetColorU32(ImGuiCol_Text));
        }
    }
    ImGui::PopStyleVar();
    if (BeginGameMenu("details-actions")) {
        DrawActionItems(game);
        ImGui::EndPopup();
    }
    if (!hint.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(hintColor, "%s", hint.c_str());
        ImGui::PopTextWrapPos();
    }

    // Six tiles, each with its icon, in three rows of two.
    const float half = (full - style.ItemSpacing.x) * 0.5f;
    const float tile = ImGui::GetFrameHeight() * 1.25f;
    if (ActionTile(T("Trophies"), DetailGlyph::Trophy, ImVec2(half, tile))) OpenTrophies();
    ImGui::SameLine();
    if (ActionTile(T("Screenshots"), DetailGlyph::Picture, ImVec2(half, tile))) OpenScreenshots(game);
    if (ActionTile(T("Controls"), DetailGlyph::Pad, ImVec2(half, tile))) OpenControls(game);
    ImGui::SameLine();
    if (ActionTile(T("Game settings"), DetailGlyph::Sliders, ImVec2(half, tile))) OpenGameSettings(game);
    if (ActionTile(T("Saves"), DetailGlyph::Save, ImVec2(half, tile))) OpenSaves(game.metadata.titleId, game.metadata.name);
    ImGui::SameLine();
    if (ActionTile(T("DLC"), DetailGlyph::Dlc, ImVec2(half, tile))) OpenDlc(game);
    ImGui::Dummy(ImVec2(0, 6.0f * scale_));

    // The facts, each group in its own card.
    InfoCard("status", T("Status"), [&] { DrawStatus(game); });
    InfoCard("trophies", T("Trophies"), [&] { DrawTrophySummary(game); });
    InfoCard("store", T("Store"), [&] { DrawStore(game); });
    // The game's own notes, only when the Store card has none: ORBISPatches gives the
    // same notes for PS4 updates. (PROSPEROPatches gives none, so PS5 games keep them.)
    bool storeNotes = false;
    if (const auto found = online_.find(game.metadata.titleId); found != online_.end() && settings_.onlineInfo) {
        for (const auto& patch : found->second.patches) storeNotes = storeNotes || !patch.notes.empty();
    }
    if (!game.changes.empty() && !storeNotes) InfoCard("changes", T("What's new"), [&] { DrawChanges(game); });
    InfoCard("files", T("Files"), [&] {
        DrawExecutable(game);
        ImGui::Dummy(ImVec2(0, 2.0f * scale_));
        const auto where = game.home.empty() ? game.location : game.home;
        ImGui::TextColored(Dim, "%s", ToUtf8(where).c_str());
        if (game.format == PackageFormat::Zar && game.layout == ZarLayout::Nested) ImGui::TextColored(Amber, "%s", T("The game is inside a folder of the archive"));
        ImGui::Dummy(ImVec2(0, 2.0f * scale_));
        if (ChipButton(T("Open folder"), ChipIcon::Folder, ImGui::GetStyle().Colors[ImGuiCol_Text])) {
            OpenFolder(std::filesystem::is_directory(where) ? where : where.parent_path());
        }
    });
}

void LauncherApp::DrawDetailGlyph(ImDrawList* draw, DetailGlyph glyph, ImVec2 c, float u, ImU32 ink) const {
    const float s = scale_;
    const float line = std::max(1.6f * s, u * 0.16f);
    switch (glyph) {
    case DetailGlyph::Trophy:
        // The trophy lists' cup, a little bigger than the line icons, in their colour (the accent on hover).
        DrawTrophyCup(draw, ImVec2(c.x - u * 1.15f, c.y - u * 1.15f), ink, u * 2.3f);
        (void)line;
        break;
    case DetailGlyph::Picture:
        // A frame with a hill and a sun.
        draw->AddRect(ImVec2(c.x - u * 0.9f, c.y - u * 0.7f), ImVec2(c.x + u * 0.9f, c.y + u * 0.7f), ink, 2.0f * s, 0, line);
        draw->AddLine(ImVec2(c.x - u * 0.7f, c.y + u * 0.45f), ImVec2(c.x - u * 0.15f, c.y - u * 0.1f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.15f, c.y - u * 0.1f), ImVec2(c.x + u * 0.7f, c.y + u * 0.45f), ink, line);
        draw->AddCircleFilled(ImVec2(c.x + u * 0.45f, c.y - u * 0.32f), u * 0.14f, ink);
        break;
    case DetailGlyph::Pad:
        // A controller's outline with a cross and two buttons.
        draw->AddRect(ImVec2(c.x - u * 0.95f, c.y - u * 0.5f), ImVec2(c.x + u * 0.95f, c.y + u * 0.55f), ink, u * 0.45f, 0, line);
        draw->AddLine(ImVec2(c.x - u * 0.62f, c.y), ImVec2(c.x - u * 0.22f, c.y), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.42f, c.y - u * 0.2f), ImVec2(c.x - u * 0.42f, c.y + u * 0.2f), ink, line);
        draw->AddCircleFilled(ImVec2(c.x + u * 0.35f, c.y + u * 0.08f), u * 0.1f, ink);
        draw->AddCircleFilled(ImVec2(c.x + u * 0.58f, c.y - u * 0.12f), u * 0.1f, ink);
        break;
    case DetailGlyph::Dlc:
        // A puzzle piece.
        {
            const float a = u * 0.8f, k = u * 0.3f;
            draw->PathLineTo(ImVec2(c.x - a, c.y - a + k));
            draw->PathLineTo(ImVec2(c.x - k * 1.2f, c.y - a + k));
            draw->PathArcTo(ImVec2(c.x - k * 0.2f, c.y - a + k * 0.5f), k, 2.6f, 6.8f);
            draw->PathLineTo(ImVec2(c.x + a - k, c.y - a + k));
            draw->PathLineTo(ImVec2(c.x + a - k, c.y - k * 0.6f));
            draw->PathArcTo(ImVec2(c.x + a - k * 0.5f, c.y + k * 0.4f), k, -2.1f, 2.1f);
            draw->PathLineTo(ImVec2(c.x + a - k, c.y + a));
            draw->PathLineTo(ImVec2(c.x - a, c.y + a));
            draw->PathStroke(ink, ImDrawFlags_Closed, line);
        }
        break;
    case DetailGlyph::Save:
        // A floppy disk: its body with a cut corner, the shutter at the top, the label below.
        {
            const ImVec2 body[5] = {ImVec2(c.x - u * 0.8f, c.y - u * 0.8f), ImVec2(c.x + u * 0.5f, c.y - u * 0.8f), ImVec2(c.x + u * 0.8f, c.y - u * 0.5f),
                                    ImVec2(c.x + u * 0.8f, c.y + u * 0.8f), ImVec2(c.x - u * 0.8f, c.y + u * 0.8f)};
            draw->AddPolyline(body, 5, ink, ImDrawFlags_Closed, line);
            draw->AddRectFilled(ImVec2(c.x - u * 0.4f, c.y - u * 0.8f), ImVec2(c.x + u * 0.3f, c.y - u * 0.3f), ink, 1.0f * s);
            draw->AddRect(ImVec2(c.x - u * 0.5f, c.y + u * 0.1f), ImVec2(c.x + u * 0.5f, c.y + u * 0.8f), ink, 1.5f * s, 0, line);
        }
        break;
    case DetailGlyph::Sliders:
        // Three lines with a knob each.
        for (int i = 0; i < 3; ++i) {
            const float y = c.y + (static_cast<float>(i) - 1.0f) * u * 0.6f;
            draw->AddLine(ImVec2(c.x - u * 0.85f, y), ImVec2(c.x + u * 0.85f, y), ink, line);
            const float knob = c.x + (i == 0 ? 0.35f : i == 1 ? -0.4f : 0.1f) * u;
            draw->AddCircleFilled(ImVec2(knob, y), u * 0.2f, ink);
        }
        break;
    }
}

bool LauncherApp::ActionTile(const char* label, DetailGlyph glyph, ImVec2 size) {
    const auto& style = ImGui::GetStyle();
    const float s = scale_;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, size, ImGuiButtonFlags_EnableNav);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec4 back = held ? style.Colors[ImGuiCol_ButtonActive] : hovered ? style.Colors[ImGuiCol_ButtonHovered] : style.Colors[ImGuiCol_Button];
    draw->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), ImGui::GetColorU32(back), 10.0f * s);
    if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
        draw->AddRect(ImVec2(at.x - 2, at.y - 2), ImVec2(at.x + size.x + 2, at.y + size.y + 2), ImGui::GetColorU32(ImGuiCol_NavCursor), 12.0f * s, 0, 2.0f);
    }
    const float g = ImGui::GetFontSize() * 0.95f;
    const ImVec2 c(at.x + 12.0f * s + g * 0.5f, at.y + size.y * 0.5f);
    const ImU32 ink = ImGui::GetColorU32(hovered ? Accent : Dim);
    DrawDetailGlyph(draw, glyph, c, g * 0.5f, ink);
    // Cut with "..." when it doesn't fit (a translation can be longer than the English).
    const float textX = at.x + 12.0f * s + g + 10.0f * s;
    const std::string shown = Elide(label, at.x + size.x - 10.0f * s - textX);
    const ImVec2 text = ImGui::CalcTextSize(shown.c_str());
    draw->AddText(ImVec2(textX, at.y + (size.y - text.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), shown.c_str());
    if (shown != label && hovered) ImGui::SetTooltip("%s", label);
    return pressed;
}

void LauncherApp::DrawExecutable(const GameEntry& game) {
    const auto& info = game.executable;
    const ImVec4 color = info.kind == ExecutableKind::Elf ? Green : info.kind == ExecutableKind::Self ? Amber : Red;
    ImGui::TextColored(color, T("eboot.bin: %s"), ToString(info.kind).data());
    if (!info.detail.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(Dim, "%s", info.detail.c_str());
        ImGui::PopTextWrapPos();
    }
    if (game.unwrapped) {
        const bool good = game.unwrapped->kind == ExecutableKind::Elf;
        ImGui::TextColored(good ? Green : Red, T("eboot.elf: %s"), ToString(game.unwrapped->kind).data());
    }
    if (game.modules.elf + game.modules.self > 0) {
        if (game.modules.self == 0) ImGui::TextColored(Green, T("modules: %d ELF"), game.modules.elf);
        else ImGui::TextColored(Amber, T("modules: %d ELF, %d SELF"), game.modules.elf, game.modules.self);
    }
}

void LauncherApp::DrawStatus(const GameEntry& game) {
    const auto& serial = game.metadata.titleId;
    if (IsRunning(game)) {
        ImGui::TextColored(Green, "%s", T("Running"));
    } else if (JobOn(game)) {
        ImGui::TextColored(Amber, "%s", storageFreeing_ ? T("Working...") : T("Installing..."));
    } else if (const auto* manifest = InstallFor(game)) {
        const auto reason = ReinstallReason(game, *manifest, StateFor(serial).version);
        if (reason.empty()) ImGui::TextColored(Green, T("Installed %s"), manifest->installedAt.substr(0, 10).c_str());
        else ImGui::TextColored(Amber, T("Reinstall: %s"), reason.c_str());
    } else {
        ImGui::TextColored(Dim, "%s", T("Not installed"));
    }
    // A dump repacked for ampr_emu: until an install has put its packed files back.
    if (const auto* manifest = InstallFor(game); game.amprPack && !JobOn(game) && (manifest == nullptr || !manifest->amprPack)) {
        const auto& pack = *game.amprPack;
        if (!pack.problem.empty()) {
            ImGui::TextColored(Red, "%s", Fmt(T("Repacked for ampr_emu, and files are missing, but its ampr_assets.index can't be read: {0}"), {pack.problem}).c_str());
        } else {
            ImGui::TextColored(Accent, "%s",
                               Fmt(T("Repacked for ampr_emu: {0} files ({1}) are in ampr_assets-*.pak instead of the game's folder. Install puts back the ones that are missing; the .pak files stay as they are."),
                                   {std::to_string(pack.files), FormatBytes(pack.bytes)})
                                   .c_str());
        }
    }
    if (const auto played = PlayedSeconds(serial); played > 0 || playtimes_.count(serial) != 0) {
        std::string text = played < 60 ? std::string(T("Played less than a minute")) : T("Played ") + FormatPlaytime(played);
        if (const auto found = playtimes_.find(serial); found != playtimes_.end() && found->second.lastPlayed > 0 && !IsRunning(game)) {
            text += T("  \xC2\xB7  last ") + LocalDate(found->second.lastPlayed).substr(0, 10);
        }
        ImGui::TextColored(Dim, "%s", text.c_str());
        if (ImGui::IsItemHovered()) {
            const auto found = playtimes_.find(serial);
            const int sessions = found == playtimes_.end() ? 0 : found->second.sessions;
            ImGui::SetTooltip(sessions == 1 ? T("%d session with profile %s, counted from when the game's window shows")
                                              : T("%d sessions with profile %s, counted from when the game's window shows"),
                              sessions, layout_.profile.c_str());
        }
    }
    if (const auto found = diagnoses_.find(serial); found != diagnoses_.end() && !IsRunning(game)) {
        const auto& diagnosis = found->second;
        ImGui::PushTextWrapPos(0.0f);
        const bool problem = diagnosis.level == RunDiagnosis::Level::Problem;
        ImGui::TextColored(problem ? Red : Dim, T("Last run: %s"), T(diagnosis.headline.c_str()));
        if (problem && !diagnosis.detail.empty()) ImGui::TextColored(Dim, "%s", diagnosis.detail.c_str());
        if (problem && !diagnosis.hint.empty()) ImGui::TextColored(Amber, "%s", T(diagnosis.hint.c_str()));
        ImGui::PopTextWrapPos();
        if (problem) {
            // Pills with icons; one wraps to the next line when the panel is narrow.
            ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y * 0.5f));
            const float gap = ImGui::GetFontSize() * 0.5f;
            const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            const auto next = [&](const char* label) {
                const float width = ImGui::GetFontSize() * 2.85f + ImGui::CalcTextSize(label).x;  // as ChipButton measures it
                ImGui::SameLine(0.0f, gap);
                if (ImGui::GetCursorScreenPos().x + width > right) ImGui::NewLine();
            };
            if (ChipButton(T("Make a report"), ChipIcon::Report, Accent)) MakeReport(game);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("One text file for a GitHub issue: system, versions, settings, the reason and the end of the log (your user name and home folder removed)"));
            next(T("Open an issue"));
            if (ChipButton(T("Open an issue"), ChipIcon::Issue, Accent)) OpenIssue(game);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("Opens a new issue on github.com/boykopovar/AnyPS5 with the facts filled in; you check it and submit it"));
            next(T("Open log"));
            if (ChipButton(T("Open log"), ChipIcon::Log, ImGui::GetStyle().Colors[ImGuiCol_Text])) OpenLatestLog(serial);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T("The game's newest log, in the app that opens .log files"));
        }
    }
}

void LauncherApp::UpdateLastRuns() {
    if (auto load = runsLoader_.Take(); load && load->library == layout_.library) {
        // A run that ended meanwhile is known better (its exit code, stopped or not).
        for (const auto& serial : runsSince_) {
            load->diagnoses.erase(serial);
            load->reports.erase(serial);
            if (const auto found = diagnoses_.find(serial); found != diagnoses_.end()) load->diagnoses.emplace(serial, found->second);
            if (const auto found = lastRuns_.find(serial); found != lastRuns_.end()) load->reports.emplace(serial, found->second);
        }
        diagnoses_ = std::move(load->diagnoses);
        lastRuns_ = std::move(load->reports);
    }
    if (!runsWanted_ || runsLoader_.Running()) return;
    runsWanted_ = false;
    runsSince_.clear();
    std::set<std::string> serials;
    for (const auto& game : result_.games) serials.insert(game.metadata.titleId);
    runsLoader_.Start([layout = layout_, serials, &stop = runsStop_] {
        RunsLoad load;
        load.library = layout.library;
        for (const auto& serial : serials) {
            if (stop) break;
            try {
                if (const auto log = LatestRunLog(layout, serial)) {
                    auto reportFile = *log;
                    reportFile.replace_extension(".report.json");
                    load.diagnoses[serial] = DiagnoseRun(ReadRunReport(reportFile), ReadLogTail(*log, 128 * 1024), std::nullopt, false);
                }
                if (auto report = LatestRunReport(layout, serial)) load.reports.emplace(serial, std::move(*report));
            } catch (const std::exception&) {
                // That game shows no last run.
            }
        }
        return load;
    });
}

void LauncherApp::OpenLatestLog(const std::string& serial) {
    if (settings_.logViewer) {
        OpenLogViewer(serial);
        return;
    }
    if (const auto log = LatestRunLog(layout_, serial)) OpenPath(*log);
    else OpenFolder(layout_.Logs(serial));
}

bool LauncherApp::BeginGameMenu(const char* id, bool contextItem) {
    const float s = scale_;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 8.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 18.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    // Never taller than the window: past that it scrolls.
    const auto* viewport = ImGui::GetMainViewport();
    if (tvOn_ && ImGui::IsPopupOpen(id)) {
        // In TV mode, a sheet along the right edge, from the tab bar down to the hints.
        const float width = std::min(viewport->WorkSize.x * 0.34f, 420.0f * s);
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - 12.0f * s, tvTop_), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(width, std::max(tvBottom_ - tvTop_, 200.0f * s)), ImGuiCond_Always);
    } else {
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, viewport->WorkSize.y - 16.0f * s));
    }
    const bool open = contextItem ? ImGui::BeginPopupContextItem(id) : ImGui::BeginPopup(id);
    ImGui::PopStyleVar(3);
    return open;
}

void LauncherApp::DrawMenuGlyph(ImDrawList* draw, MenuGlyph glyph, ImVec2 c, float u, ImU32 ink) const {
    const float line = std::max(1.4f * scale_, u * 0.15f);
    switch (glyph) {
    case MenuGlyph::More:
    case MenuGlyph::Less: {
        // A chevron, down to open the rest, up to close it.
        const float flip = glyph == MenuGlyph::More ? 1.0f : -1.0f;
        draw->AddLine(ImVec2(c.x - u * 0.6f, c.y - flip * u * 0.28f), ImVec2(c.x, c.y + flip * u * 0.32f), ink, line);
        draw->AddLine(ImVec2(c.x, c.y + flip * u * 0.32f), ImVec2(c.x + u * 0.6f, c.y - flip * u * 0.28f), ink, line);
        break;
    }
    case MenuGlyph::Play:
        draw->AddTriangleFilled(ImVec2(c.x - u * 0.55f, c.y - u * 0.8f), ImVec2(c.x + u * 0.8f, c.y), ImVec2(c.x - u * 0.55f, c.y + u * 0.8f), ink);
        break;
    case MenuGlyph::Stop:
        draw->AddRectFilled(ImVec2(c.x - u * 0.62f, c.y - u * 0.62f), ImVec2(c.x + u * 0.62f, c.y + u * 0.62f), ink, u * 0.15f);
        break;
    case MenuGlyph::Trophy: DrawDetailGlyph(draw, DetailGlyph::Trophy, c, u * 0.95f, ink); break;
    case MenuGlyph::Pad: DrawDetailGlyph(draw, DetailGlyph::Pad, c, u, ink); break;
    case MenuGlyph::Sliders: DrawDetailGlyph(draw, DetailGlyph::Sliders, c, u, ink); break;
    case MenuGlyph::Picture: DrawDetailGlyph(draw, DetailGlyph::Picture, c, u, ink); break;
    case MenuGlyph::Shortcut:
        // An arrow leaving a box, as on a shortcut's icon.
        draw->PathLineTo(ImVec2(c.x + u * 0.1f, c.y - u * 0.75f));
        draw->PathLineTo(ImVec2(c.x - u * 0.8f, c.y - u * 0.75f));
        draw->PathLineTo(ImVec2(c.x - u * 0.8f, c.y + u * 0.8f));
        draw->PathLineTo(ImVec2(c.x + u * 0.75f, c.y + u * 0.8f));
        draw->PathLineTo(ImVec2(c.x + u * 0.75f, c.y - u * 0.05f));
        draw->PathStroke(ink, 0, line);
        draw->AddLine(ImVec2(c.x - u * 0.15f, c.y + u * 0.15f), ImVec2(c.x + u * 0.85f, c.y - u * 0.85f), ink, line);
        draw->AddLine(ImVec2(c.x + u * 0.4f, c.y - u * 0.85f), ImVec2(c.x + u * 0.85f, c.y - u * 0.85f), ink, line);
        draw->AddLine(ImVec2(c.x + u * 0.85f, c.y - u * 0.85f), ImVec2(c.x + u * 0.85f, c.y - u * 0.4f), ink, line);
        break;
    case MenuGlyph::Link:
        // Two links of a chain, on a slant.
        for (const float side : {-1.0f, 1.0f}) {
            const ImVec2 m(c.x + side * u * 0.32f, c.y - side * u * 0.32f);
            const ImVec2 d(u * 0.38f, -u * 0.38f);
            const ImVec2 n(u * 0.2f, u * 0.2f);
            const ImVec2 pts[] = {{m.x - d.x - n.x, m.y - d.y - n.y}, {m.x + d.x - n.x, m.y + d.y - n.y}, {m.x + d.x + n.x, m.y + d.y + n.y}, {m.x - d.x + n.x, m.y - d.y + n.y}};
            draw->AddPolyline(pts, 4, ink, ImDrawFlags_Closed, line);
        }
        break;
    case MenuGlyph::Dlc: DrawDetailGlyph(draw, DetailGlyph::Dlc, c, u, ink); break;
    case MenuGlyph::Save: DrawDetailGlyph(draw, DetailGlyph::Save, c, u, ink); break;
    case MenuGlyph::Tray:
        // An arrow down into a tray.
        draw->AddLine(ImVec2(c.x, c.y - u * 0.85f), ImVec2(c.x, c.y + u * 0.25f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.42f, c.y - u * 0.15f), ImVec2(c.x, c.y + u * 0.27f), ink, line);
        draw->AddLine(ImVec2(c.x + u * 0.42f, c.y - u * 0.15f), ImVec2(c.x, c.y + u * 0.27f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.85f, c.y + u * 0.35f), ImVec2(c.x - u * 0.85f, c.y + u * 0.8f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.85f, c.y + u * 0.8f), ImVec2(c.x + u * 0.85f, c.y + u * 0.8f), ink, line);
        draw->AddLine(ImVec2(c.x + u * 0.85f, c.y + u * 0.8f), ImVec2(c.x + u * 0.85f, c.y + u * 0.35f), ink, line);
        break;
    case MenuGlyph::Install:
        // A box with an arrow going in.
        draw->AddRect(ImVec2(c.x - u * 0.8f, c.y - u * 0.1f), ImVec2(c.x + u * 0.8f, c.y + u * 0.85f), ink, u * 0.15f, 0, line);
        draw->AddLine(ImVec2(c.x, c.y - u * 0.9f), ImVec2(c.x, c.y + u * 0.45f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.35f, c.y + u * 0.08f), ImVec2(c.x, c.y + u * 0.45f), ink, line);
        draw->AddLine(ImVec2(c.x + u * 0.35f, c.y + u * 0.08f), ImVec2(c.x, c.y + u * 0.45f), ink, line);
        break;
    case MenuGlyph::Log:
        for (int i = 0; i < 4; ++i) {
            const float y = c.y + u * (-0.66f + 0.44f * static_cast<float>(i));
            draw->AddLine(ImVec2(c.x - u * 0.8f, y), ImVec2(c.x + u * (i % 2 == 0 ? 0.8f : 0.25f), y), ink, line);
        }
        break;
    case MenuGlyph::Report: {
        const ImVec2 pts[] = {{c.x - u * 0.62f, c.y - u * 0.9f}, {c.x + u * 0.25f, c.y - u * 0.9f}, {c.x + u * 0.65f, c.y - u * 0.5f}, {c.x + u * 0.65f, c.y + u * 0.9f}, {c.x - u * 0.62f, c.y + u * 0.9f}};
        draw->AddPolyline(pts, 5, ink, ImDrawFlags_Closed, line);
        draw->AddLine(ImVec2(c.x - u * 0.3f, c.y), ImVec2(c.x + u * 0.33f, c.y), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.3f, c.y + u * 0.42f), ImVec2(c.x + u * 0.33f, c.y + u * 0.42f), ink, line);
        break;
    }
    case MenuGlyph::Clear:
        // A ring with a slash: emptied.
        draw->AddCircle(c, u * 0.82f, ink, 0, line);
        draw->AddLine(ImVec2(c.x - u * 0.56f, c.y + u * 0.56f), ImVec2(c.x + u * 0.56f, c.y - u * 0.56f), ink, line);
        break;
    case MenuGlyph::Folder:
        draw->AddRect(ImVec2(c.x - u * 0.9f, c.y - u * 0.4f), ImVec2(c.x + u * 0.9f, c.y + u * 0.75f), ink, u * 0.12f, 0, line);
        draw->AddLine(ImVec2(c.x - u * 0.9f, c.y - u * 0.4f), ImVec2(c.x - u * 0.75f, c.y - u * 0.75f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.75f, c.y - u * 0.75f), ImVec2(c.x - u * 0.15f, c.y - u * 0.75f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.15f, c.y - u * 0.75f), ImVec2(c.x, c.y - u * 0.4f), ink, line);
        break;
    case MenuGlyph::Remove:
        // A bin with its lid.
        draw->AddLine(ImVec2(c.x - u * 0.85f, c.y - u * 0.55f), ImVec2(c.x + u * 0.85f, c.y - u * 0.55f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.25f, c.y - u * 0.85f), ImVec2(c.x + u * 0.25f, c.y - u * 0.85f), ink, line);
        draw->AddRect(ImVec2(c.x - u * 0.6f, c.y - u * 0.55f), ImVec2(c.x + u * 0.6f, c.y + u * 0.9f), ink, u * 0.12f, ImDrawFlags_RoundCornersBottom, line);
        draw->AddLine(ImVec2(c.x - u * 0.2f, c.y - u * 0.2f), ImVec2(c.x - u * 0.2f, c.y + u * 0.55f), ink, line);
        draw->AddLine(ImVec2(c.x + u * 0.2f, c.y - u * 0.2f), ImVec2(c.x + u * 0.2f, c.y + u * 0.55f), ink, line);
        break;
    case MenuGlyph::Convert:
        // Two arrows, one each way.
        draw->AddLine(ImVec2(c.x - u * 0.85f, c.y - u * 0.4f), ImVec2(c.x + u * 0.8f, c.y - u * 0.4f), ink, line);
        draw->AddLine(ImVec2(c.x + u * 0.42f, c.y - u * 0.78f), ImVec2(c.x + u * 0.82f, c.y - u * 0.4f), ink, line);
        draw->AddLine(ImVec2(c.x + u * 0.85f, c.y + u * 0.4f), ImVec2(c.x - u * 0.8f, c.y + u * 0.4f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.42f, c.y + u * 0.78f), ImVec2(c.x - u * 0.82f, c.y + u * 0.4f), ink, line);
        break;
    case MenuGlyph::Search:
        draw->AddCircle(ImVec2(c.x - u * 0.15f, c.y - u * 0.15f), u * 0.58f, ink, 0, line);
        draw->AddLine(ImVec2(c.x + u * 0.28f, c.y + u * 0.28f), ImVec2(c.x + u * 0.82f, c.y + u * 0.82f), ink, line);
        break;
    case MenuGlyph::Person:
        // A head over shoulders.
        draw->AddCircle(ImVec2(c.x, c.y - u * 0.42f), u * 0.4f, ink, 0, line);
        draw->PathArcTo(ImVec2(c.x, c.y + u * 0.85f), u * 0.72f, 3.14159f, 6.28318f, 16);
        draw->PathStroke(ink, 0, line);
        break;
    case MenuGlyph::Tv:
        draw->AddRect(ImVec2(c.x - u * 0.9f, c.y - u * 0.7f), ImVec2(c.x + u * 0.9f, c.y + u * 0.45f), ink, u * 0.15f, 0, line);
        draw->AddLine(ImVec2(c.x - u * 0.4f, c.y + u * 0.8f), ImVec2(c.x + u * 0.4f, c.y + u * 0.8f), ink, line);
        break;
    case MenuGlyph::Power:
        // An open ring with a stroke at the top.
        draw->PathArcTo(c, u * 0.75f, -0.9f, 4.04f, 24);
        draw->PathStroke(ink, 0, line);
        draw->AddLine(ImVec2(c.x, c.y - u * 0.9f), ImVec2(c.x, c.y - u * 0.05f), ink, line);
        break;
    case MenuGlyph::None: break;
    case MenuGlyph::Check:
        // A tick in a ring: checked.
        draw->AddCircle(c, u * 0.82f, ink, 0, line);
        draw->AddLine(ImVec2(c.x - u * 0.38f, c.y + u * 0.02f), ImVec2(c.x - u * 0.08f, c.y + u * 0.32f), ink, line);
        draw->AddLine(ImVec2(c.x - u * 0.08f, c.y + u * 0.32f), ImVec2(c.x + u * 0.42f, c.y - u * 0.28f), ink, line);
        break;
    case MenuGlyph::Restore:
        // A circular arrow, turning back.
        draw->PathArcTo(c, u * 0.75f, 3.14159f * 0.85f, 3.14159f * 2.55f, 20);
        draw->PathStroke(ink, 0, line);
        draw->AddTriangleFilled(ImVec2(c.x - u * 1.05f, c.y - u * 0.05f), ImVec2(c.x - u * 0.35f, c.y - u * 0.05f), ImVec2(c.x - u * 0.72f, c.y + u * 0.45f), ink);
        break;
    }
}

void LauncherApp::MenuHeader(const GameEntry& game) {
    const float s = scale_;
    const float width = std::max(ImGui::GetContentRegionAvail().x, menuMinWidth_ * s);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.08f);
    const float height = ImGui::GetFontSize() + 12.0f * s;
    ImGui::Dummy(ImVec2(width, height));
    const std::string name = Elide(game.metadata.name, width - 24.0f * s);
    ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + 12.0f * s, at.y + 6.0f * s), ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
    ImGui::PopFont();
    MenuDivider();
}

void LauncherApp::MenuDivider() {
    const float s = scale_;
    const float width = std::max(ImGui::GetContentRegionAvail().x, menuMinWidth_ * s);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(width, 7.0f * s));
    ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x + 10.0f * s, at.y + 3.5f * s), ImVec2(at.x + width - 10.0f * s, at.y + 3.5f * s), ImGui::GetColorU32(ImGuiCol_Separator, 0.6f), 1.0f);
}

bool LauncherApp::BeginMenuGroup(const char* label, MenuGlyph glyph) {
    const float s = scale_;
    const auto& style = ImGui::GetStyle();
    const float font = ImGui::GetFontSize();
    const float height = font * 1.7f;
    const float iconBox = font * 2.1f;
    const float width = std::max({ImGui::GetContentRegionAvail().x, menuMinWidth_ * s, iconBox + ImGui::CalcTextSize(label).x + 40.0f * s});
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool windowHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    const ImVec4 text = style.Colors[ImGuiCol_Text];
    const ImVec4 panel = style.Colors[ImGuiCol_PopupBg];
    const ImVec2 spacing = style.ItemSpacing;
    // ImGui's item, invisible and as tall as a row: centred in it, with the rest as spacing.
    const float pad = (height - font) * 0.5f;
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + pad));
    const ImGuiCol hidden[] = {ImGuiCol_Text, ImGuiCol_Header, ImGuiCol_HeaderHovered, ImGuiCol_HeaderActive, ImGuiCol_NavCursor};
    for (const auto col : hidden) ImGui::PushStyleColor(col, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing.x, pad + spacing.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 8.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 18.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    const std::string id = std::string("##group-") + label;
    const bool open = ImGui::BeginMenu(id.c_str());
    // When open this runs in the group's window, whose style stack must stay as it began:
    // the same number of entries go back, with the normal values.
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(5);
    if (open) {
        for (const auto col : hidden) ImGui::PushStyleColor(col, style.Colors[col]);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, spacing);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, style.WindowPadding);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, style.PopupRounding);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, style.PopupBorderSize);
    }
    const bool focused = open || (windowHovered && ImGui::IsMouseHoveringRect(at, ImVec2(at.x + width, at.y + height)));
    if (focused) draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(ImVec4(text.x, text.y, text.z, 0.94f)), 10.0f * s);
    const ImU32 ink = focused ? ImGui::GetColorU32(ImVec4(panel.x, panel.y, panel.z, 1.0f)) : ImGui::GetColorU32(text);
    DrawMenuGlyph(draw, glyph, ImVec2(at.x + iconBox * 0.5f + 2.0f * s, at.y + height * 0.5f), font * 0.46f, ink);
    draw->AddText(ImVec2(at.x + iconBox + 4.0f * s, at.y + (height - font) * 0.5f), ink, label);
    // A chevron to the right: there's more beside it.
    const ImVec2 c(at.x + width - 16.0f * s, at.y + height * 0.5f);
    const float u = font * 0.22f;
    const float line = std::max(1.4f * s, font * 0.08f);
    draw->AddLine(ImVec2(c.x - u * 0.5f, c.y - u), ImVec2(c.x + u * 0.5f, c.y), ink, line);
    draw->AddLine(ImVec2(c.x + u * 0.5f, c.y), ImVec2(c.x - u * 0.5f, c.y + u), ink, line);
    if (open) menuMinWidth_ = 190.0f;
    return open;
}

void LauncherApp::EndMenuGroup() {
    menuMinWidth_ = 270.0f;
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(5);
    ImGui::EndMenu();
}

bool LauncherApp::MenuRow(const char* label, MenuGlyph glyph, const std::string& disabledReason, const std::string& tooltip, bool keepOpen) {
    const float s = scale_;
    const float font = ImGui::GetFontSize();
    const float height = font * 1.7f;
    const float iconBox = font * 2.1f;
    const float textWidth = ImGui::CalcTextSize(label, nullptr, true).x;
    const float width = std::max({ImGui::GetContentRegionAvail().x, menuMinWidth_ * s, iconBox + textWidth + 24.0f * s});
    const bool enabled = disabledReason.empty();
    ImGui::PushID(label);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
    ImGuiSelectableFlags flags = enabled ? 0 : ImGuiSelectableFlags_Disabled;
    if (keepOpen) flags |= ImGuiSelectableFlags_NoAutoClosePopups;
    const bool chosen = ImGui::Selectable("##row", false, flags, ImVec2(width, height));
    ImGui::PopStyleColor(3);
    const bool focused = enabled && (ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible));
    const bool held = enabled && ImGui::IsItemActive();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec4 text = ImGui::GetStyle().Colors[ImGuiCol_Text];
    const ImVec4 panel = ImGui::GetStyle().Colors[ImGuiCol_PopupBg];
    if (focused) {
        // The console's focus: a solid light pill with dark text (dark with light in the light theme).
        draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(ImVec4(text.x, text.y, text.z, held ? 0.82f : 0.94f)), 10.0f * s);
    }
    const ImU32 ink = focused ? ImGui::GetColorU32(ImVec4(panel.x, panel.y, panel.z, 1.0f)) : ImGui::GetColorU32(enabled ? text : ImVec4(text.x, text.y, text.z, 0.38f));
    DrawMenuGlyph(draw, glyph, ImVec2(at.x + iconBox * 0.5f + 2.0f * s, at.y + height * 0.5f), font * 0.46f, ink);
    draw->AddText(ImVec2(at.x + iconBox + 4.0f * s, at.y + (height - font) * 0.5f), ink, label);
    const std::string& tip = enabled ? tooltip : disabledReason;
    if (!tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("%s", tip.c_str());
    ImGui::PopID();
    return chosen;
}

void LauncherApp::DrawActionItems(const GameEntry& game) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 1.0f * scale_));
    // The less used actions wait behind "More options", so the menu stays short.
    if (ImGui::IsWindowAppearing()) menuMore_ = false;
    MenuHeader(game);
    const auto& serial = game.metadata.titleId;
    const auto* manifest = InstallFor(game);

    if (IsRunning(game)) {
        if (MenuRow(T("Stop"), MenuGlyph::Stop)) session_->Stop();
    } else if (MenuRow(T("Play"), MenuGlyph::Play, PlayBlocker(game), T("Runs the converted game with profile ") + layout_.profile)) {
        Play(game);
    }
    if (!IsRunning(game) && MenuRow(T("Play with options..."), MenuGlyph::Play, PlayBlocker(game), T("Starts the game once with other arguments; the saved ones stay as they are"))) {
        OpenPlayWithOptions(game);
    }
    if (MenuRow(T("Trophies..."), MenuGlyph::Trophy)) OpenTrophies();
    if (MenuRow(T("Screenshots..."), MenuGlyph::Picture)) OpenScreenshots(game);
    if (MenuRow(T("Controls..."), MenuGlyph::Pad)) OpenControls(game);
    if (MenuRow(T("Game settings..."), MenuGlyph::Sliders)) OpenGameSettings(game);
    if (MenuRow(T("Saves..."), MenuGlyph::Save, "", T("The saves of profile ") + layout_.profile + T(" one by one, and their backups"))) OpenSaves(serial, game.metadata.name);
    if (MenuRow(T("DLC..."), MenuGlyph::Dlc, "", T("The add-ons installed for the game: remove one, or install one from its package"))) OpenDlc(game);
    MenuDivider();
    {
        const auto home = HomeFor(game);
        std::string how;
        if (!game.home.empty()) how = T("Relinks the game again in ") + ToUtf8(home) + ".";
        else if (game.format == PackageFormat::Folder && !game.app0Parent.empty()) how = T("The game already sits in ") + ToUtf8(game.location) + T("; nothing is moved.");
        else if (!game.app0Parent.empty()) how = T("The .zar stays where it is; only eboot, sce_sys and the modules are extracted into ") + ToUtf8(home / "app0") + T(", then relinks.");
        else if (game.format == PackageFormat::Folder) how = T("Moves the game's files into ") + ToUtf8(home / "app0") + T(" (a rename, nothing is copied), then relinks.");
        else how = T("Moves the .zar unchanged to ") + ToUtf8(home / "app0.zar") + T(" and extracts only eboot, sce_sys and the modules into ") +
                   ToUtf8(home / "app0") + T(", then relinks.");
        if (MenuRow(manifest != nullptr ? T("Reinstall with AnyPS5") : T("Install with AnyPS5"), MenuGlyph::Tray, InstallBlocker(game),
                       how + T(" The exe goes into ") + ToUtf8(home) + T("; the relinker writes <module>.guest.prx beside each module. Nothing is linked."))) {
            StartInstall(game);
        }
    }
    {
        std::string reason = job_.Busy() ? T("Another task is running") : IsRunning(game) ? T("Stop the game first") : "";
        if (reason.empty() && game.home.empty()) reason = T("Not set up for AnyPS5");
        const std::string what = game.format == PackageFormat::Zar ? T("moves the .zar back to ") + ToUtf8(game.home.parent_path() / T("<its old name>")) + T(" and deletes the extracted files")
                                                                   : T("moves the game's files out of app0 back into ") + ToUtf8(game.home);
        if (MenuRow(T("Remove install"), MenuGlyph::Remove, reason, T("Deletes the exe and the relinker's outputs, ") + what + T(". Saves stay in the profile."))) StartRemoveInstall(game);
    }
    if (BeginMenuGroup(T("Create shortcut"), MenuGlyph::Shortcut)) {
        const char* tip = T("Starts the game through the launcher, so its saves and play time work as usual");
        if (MenuRow(T("On the desktop"), MenuGlyph::Shortcut, "", tip)) MakeShortcut(game, ShortcutPlace::Desktop);
#ifdef _WIN32
        if (MenuRow(T("In the Start menu"), MenuGlyph::Shortcut, "", tip)) MakeShortcut(game, ShortcutPlace::Menu);
#else
        if (MenuRow(T("In the applications menu"), MenuGlyph::Shortcut, "", tip)) MakeShortcut(game, ShortcutPlace::Menu);
#endif
        EndMenuGroup();
    }
    if (MenuRow(T("Open last log"), MenuGlyph::Log, PathExists(layout_.Logs(serial)) ? "" : T("No logs yet"), ToUtf8(layout_.Logs(serial)))) OpenLatestLog(serial);
    if (MenuRow(T("Make a report"), MenuGlyph::Report, PathExists(layout_.Logs(serial)) ? "" : T("Run the game once first"),
                   T("One text file for a GitHub issue: system, versions, settings, the last run's reason and the end of its log, with your user name and home folder removed"))) {
        MakeReport(game);
    }
    MenuDivider();
    if (MenuRow(menuMore_ ? T("Fewer options") : T("More options"), menuMore_ ? MenuGlyph::Less : MenuGlyph::More, "", "", true)) menuMore_ = !menuMore_;
    if (!menuMore_) {
        ImGui::PopStyleVar();
        KeepMenuInWindow();
        return;
    }
    if (BeginMenuGroup(T("Copy link"), MenuGlyph::Link)) {
        if (MenuRow(T("Link to play"), MenuGlyph::Play, "", T("A link that starts the game: ") + LinkFor({LaunchRequest::Kind::Play, serial}))) {
            CopyLink(game, LaunchRequest::Kind::Play);
        }
        if (MenuRow(T("Link to show"), MenuGlyph::Link, "", T("A link that opens the launcher on the game: ") + LinkFor({LaunchRequest::Kind::Select, serial}))) {
            CopyLink(game, LaunchRequest::Kind::Select);
        }
        EndMenuGroup();
    }
    if (MenuRow(T("Clear shader cache"), MenuGlyph::Clear, PathExists(layout_.ShaderCache(serial)) ? (IsRunning(game) ? T("Not while the game runs") : "") : T("No shader cache"),
                   T("Deletes ") + ToUtf8(layout_.ShaderCache(serial)) + T("; AnyPS5 builds it again (the next start is slower)"))) {
        ClearShaderCache(serial);
    }
    if (BeginMenuGroup(T("Open folder"), MenuGlyph::Folder)) {
        if (MenuRow(T("Game folder"), MenuGlyph::Folder, game.home.empty() ? T("Not set up for AnyPS5") : "", ToUtf8(game.home))) OpenFolder(game.home);
        if (MenuRow(T("Saves folder"), MenuGlyph::Save, "", ToUtf8(layout_.Saves(serial)))) OpenFolder(layout_.Saves(serial));
        if (MenuRow(T("Logs folder"), MenuGlyph::Log, "", ToUtf8(layout_.Logs(serial)))) OpenFolder(layout_.Logs(serial));
        EndMenuGroup();
    }
    MenuDivider();

    const std::string busy = job_.Busy() ? T("Another task is running") : IsRunning(game) ? T("Stop the game first") : "";
    if (MenuRow(T("Check files"), MenuGlyph::Check, job_.Busy() ? T("Another task is running") : "",
                game.format == PackageFormat::Zar
                    ? T("Reads the whole .zar and compares it with the SHA-256 stored in it: any damaged or changed byte shows.")
                    : T("Reads every file to the end and looks at eboot.bin, sce_sys and the modules.\n"
                        "Keeps a fingerprint of the files (with the serial, the version, and ELF or SELF for each executable) in ") +
                          ToUtf8(FingerprintFolderFor(game, layout_.library)) + T(", so the next check lists what changed since."))) {
        StartCheckFiles(game);
    }
    // SELF and ELF: converting the game's executables, and putting the originals back.
    if (BeginMenuGroup(T("SELF and ELF"), MenuGlyph::Convert)) {
        {
            std::string reason = busy;
            if (reason.empty() && game.format != PackageFormat::Folder) reason = T("The files are inside the archive; Install unwraps them while extracting");
            if (reason.empty() && game.executable.kind != ExecutableKind::Self && game.modules.self == 0) reason = T("eboot.bin and the modules are already ELF");
            if (MenuRow(T("Convert SELF to ELF"), MenuGlyph::Convert, reason,
                           T("First stores the originals in ") + ToUtf8(OriginalsZipFor(game, layout_.library)) + T(", with their MD5, and checks the zip.\n"
                           "Then replaces eboot.bin, the SELF modules (sce_module, sce_modules, prx, the title's module folders) and extra executables with their ELF.\n"
                           "Same conversion as AnyPS5's unwrap_self.py. Install needs this done first."))) {
                StartConvertSelf(game);
            }
        }
        {
            const auto zip = OriginalsZipFor(game, layout_.library);
            std::string reason = busy;
            if (reason.empty() && game.format != PackageFormat::Folder) reason = T("Only for game folders");
            if (reason.empty() && !PathExists(zip)) reason = T("No ") + FileName(zip) + T(" in ") + ToUtf8(zip.parent_path());
            if (MenuRow(T("Restore original SELF files"), MenuGlyph::Restore, reason, T("Puts every file from ") + FileName(zip) + T(" back, each checked against its MD5, then deletes the zip."))) {
                StartRestoreOriginals(game);
            }
        }
        EndMenuGroup();
    }
    // .zar and folder: one into the other.
    if (BeginMenuGroup(T(".zar and folder"), MenuGlyph::Install)) {
        {
            const auto output = FolderOutputFor(game);
            std::string reason = busy;
            if (reason.empty() && game.format != PackageFormat::Zar) reason = T("This game is already a folder");
            if (reason.empty() && !game.home.empty()) reason = T("Remove the install first");
            if (reason.empty() && PathExists(output)) reason = FileName(output) + T(" already exists next to the archive");
            if (reason.empty() && PathExists(std::filesystem::path(output) += ".partial")) reason = FileName(output) + T(".partial is left from a conversion that was cut off; delete it first");
            if (MenuRow(T("Convert .zar to folder"), MenuGlyph::Convert, reason, T("First checks the .zar against the SHA-256 stored in it, then extracts to ") + ToUtf8(output) +
                                                   T(" and reads every file back to compare. The .zar is kept."))) StartExtract(game, output);
        }
        {
            const auto output = ZarOutputFor(game);
            std::string reason = busy;
            if (reason.empty() && game.format != PackageFormat::Folder) reason = T("This game is already a .zar");
            if (reason.empty() && !game.home.empty()) reason = T("Remove the install first");
            if (reason.empty() && PathExists(output)) reason = FileName(output) + T(" already exists next to the folder");
            if (reason.empty() && PathExists(std::filesystem::path(output) += ".partial")) reason = FileName(output) + T(".partial is left from a conversion that was cut off; delete it first");
            if (MenuRow(T("Convert folder to .zar"), MenuGlyph::Convert, reason, T("Packs into ") + ToUtf8(output) + T(", then unpacks every file from it again to compare with the folder. The folder is kept."))) StartPack(game, output);
        }
        EndMenuGroup();
    }
        ImGui::PopStyleVar();
    KeepMenuInWindow();
}

void LauncherApp::KeepMenuInWindow() {
    const auto* viewport = ImGui::GetMainViewport();
    const float margin = 8.0f * scale_;
    const ImVec2 pos = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    const float bottom = viewport->WorkPos.y + viewport->WorkSize.y - margin;
    if (pos.y + size.y > bottom) ImGui::SetWindowPos(ImVec2(pos.x, std::max(viewport->WorkPos.y + margin, bottom - size.y)));
}

void LauncherApp::DrawJobRow() {
    const float s = scale_;
    const auto& style = ImGui::GetStyle();
    auto& control = job_.Control();
    const auto total = control.Total();
    const auto done = control.Done();
    const float font = ImGui::GetFontSize();
    const float height = JobRowHeight();
    const float width = ImGui::GetContentRegionAvail().x - ConsoleChipWidth();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    const float mid = at.y + height * 0.5f;
    const float time = static_cast<float>(ImGui::GetTime());
    const ImU32 accent = ImGui::GetColorU32(Accent);
    const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
    const ImU32 dim = ImGui::GetColorU32(Dim);

    // The panel the row sits on.
    draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(Card), height * 0.5f);

    // The spinner: an arc going round.
    const float r = font * 0.42f;
    const ImVec2 spin(at.x + height * 0.5f, mid);
    draw->AddCircle(spin, r, ImGui::GetColorU32(ImVec4(Accent.x, Accent.y, Accent.z, 0.22f)), 24, std::max(2.0f, 2.2f * s));
    draw->PathArcTo(spin, r, time * 6.0f, time * 6.0f + 4.4f, 18);
    draw->PathStroke(accent, 0, std::max(2.0f, 2.2f * s));

    // Cancel, on the right.
    float right = at.x + width - height * 0.2f;
    if (job_.Cancellable()) {
        const char* label = control.Cancelled() ? T("Cancelling...") : T("Cancel");
        const float buttonWidth = ImGui::CalcTextSize(label).x + font * 1.6f;
        const float buttonHeight = height - height * 0.3f;
        const ImVec2 b(right - buttonWidth, mid - buttonHeight * 0.5f);
        ImGui::SetCursorScreenPos(b);
        ImGui::BeginDisabled(control.Cancelled());
        if (ImGui::InvisibleButton("##cancel-job", ImVec2(buttonWidth, buttonHeight))) control.Cancel();
        HomeSpotHere(HomeRow::Footer);
        const bool hovered = ImGui::IsItemHovered();
        ImGui::EndDisabled();
        draw->AddRectFilled(b, ImVec2(b.x + buttonWidth, b.y + buttonHeight), ImGui::GetColorU32(hovered ? style.Colors[ImGuiCol_ButtonHovered] : style.Colors[ImGuiCol_Button]), buttonHeight * 0.5f);
        const ImVec2 size = ImGui::CalcTextSize(label);
        draw->AddText(ImVec2(b.x + (buttonWidth - size.x) * 0.5f, mid - size.y * 0.5f), control.Cancelled() ? dim : text, label);
        right = b.x - font * 0.8f;
    }

    // What has been done, before Cancel.
    std::string amount;
    float fraction = -1.0f;
    if (total > 0) {
        fraction = static_cast<float>(static_cast<double>(std::min(done, total)) / static_cast<double>(total));
        const std::string percent = std::to_string(static_cast<int>(fraction * 100.0f)) + "%";
        amount = total != 1000 ? FormatBytes(done) + " / " + FormatBytes(total) + "  \xC2\xB7  " + percent : percent;
        // A task in steps: the step, and its own amount (the bar is still the whole task).
        if (const int step = control.StepNumber(); step > 0 && control.StepCount() > 1) {
            const auto stepTotal = control.StepTotal();
            amount = Fmt(T("Step {0} of {1}: {2}"), {std::to_string(step), std::to_string(control.StepCount()), T(control.StepName())});
            if (stepTotal > 0) amount += "  \xC2\xB7  " + FormatBytes(std::min(control.StepDone(), stepTotal)) + " / " + FormatBytes(stepTotal);
        }
    } else {
        amount = T("Working...");
    }
    const ImVec2 amountSize = ImGui::CalcTextSize(amount.c_str());
    draw->AddText(ImVec2(right - amountSize.x, mid - amountSize.y * 0.5f), dim, amount.c_str());
    right -= amountSize.x + font * 0.9f;

    // The task's name after the spinner, as much as fits beside a bar of a fair width.
    const float left = at.x + height * 0.5f + r + font * 0.7f;
    const float room = std::max(0.0f, right - left);
    const std::string title = Elide(job_.Title(), std::min(ImGui::CalcTextSize(job_.Title().c_str()).x, room * 0.4f));
    const ImVec2 titleSize = ImGui::CalcTextSize(title.c_str());
    draw->AddText(ImVec2(left, mid - titleSize.y * 0.5f), text, title.c_str());

    // The bar.
    const float barLeft = left + titleSize.x + font * 0.9f;
    const float barRight = right;
    if (barRight - barLeft > font * 2.0f) {
        const float thick = std::max(4.0f * s, font * 0.32f);
        const ImVec2 a(barLeft, mid - thick * 0.5f), z(barRight, mid + thick * 0.5f);
        draw->AddRectFilled(a, z, ImGui::GetColorU32(ImGuiCol_Text, 0.10f), thick * 0.5f);
        const float span = barRight - barLeft;
        if (fraction >= 0.0f) {
            jobShown_ += (fraction - jobShown_) * std::min(1.0f, ImGui::GetIO().DeltaTime * 8.0f);
            if (fraction < jobShown_) jobShown_ = fraction;
            const float end = barLeft + span * jobShown_;
            if (end - barLeft >= 1.0f) {
                draw->AddRectFilled(a, ImVec2(std::max(end, barLeft + thick), z.y), accent, thick * 0.5f);
                // A soft light running along the filled part.
                const float sweep = std::fmod(time * 0.6f, 1.6f) - 0.3f;
                const float glowX = barLeft + (end - barLeft) * sweep;
                const float glowW = std::min(span * 0.12f, end - barLeft);
                const float x0 = std::max(barLeft, glowX - glowW), x1 = std::min(end, glowX + glowW);
                if (x1 > x0) {
                    const ImU32 clear = IM_COL32(255, 255, 255, 0), shine = IM_COL32(255, 255, 255, 70);
                    const float c = std::clamp(glowX, x0, x1);
                    draw->AddRectFilledMultiColor(ImVec2(x0, a.y), ImVec2(c, z.y), clear, shine, shine, clear);
                    draw->AddRectFilledMultiColor(ImVec2(c, a.y), ImVec2(x1, z.y), shine, clear, clear, shine);
                }
            }
        } else {
            // Not known yet: a short piece sliding back and forth.
            const float piece = span * 0.25f;
            const float t = 0.5f - 0.5f * std::cos(time * 2.2f);
            const float x = barLeft + (span - piece) * t;
            draw->AddRectFilled(ImVec2(x, a.y), ImVec2(x + piece, z.y), accent, thick * 0.5f);
        }
        if (ImGui::IsMouseHoveringRect(ImVec2(barLeft, at.y), ImVec2(barRight, at.y + height))) ImGui::SetTooltip("%s", job_.Title().c_str());
    }

    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(width, height));
}

void LauncherApp::DrawMessageRow() {
    // Drawn like the running task's row (DrawJobRow), so the footer has one look: the same
    // panel, a ring where the spinner goes (a tick or "!" in the message's colour), the title,
    // a divider, the text (cut to fit, whole in a tooltip) and a round button like Cancel.
    const float s = scale_;
    const auto& style = ImGui::GetStyle();
    const float font = ImGui::GetFontSize();
    const float height = JobRowHeight();
    const float width = ImGui::GetContentRegionAvail().x - ConsoleChipWidth();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    const float mid = at.y + height * 0.5f;
    const ImVec4 color = message_->color;
    const ImU32 tint = ImGui::GetColorU32(color);
    const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
    const ImU32 dim = ImGui::GetColorU32(Dim);

    // The panel the row sits on.
    draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(Card), height * 0.5f);

    // The ring, where the task's spinner is: a tick for done, "!" for anything else.
    const float r = font * 0.42f;
    const float line = std::max(2.0f, 2.2f * s);
    const ImVec2 c(at.x + height * 0.5f, mid);
    draw->AddCircle(c, r, tint, 24, line);
    if (color.x == Green.x && color.y == Green.y && color.z == Green.z) {
        const ImVec2 tick[3] = {ImVec2(c.x - r * 0.45f, c.y + r * 0.02f), ImVec2(c.x - r * 0.12f, c.y + r * 0.35f), ImVec2(c.x + r * 0.47f, c.y - r * 0.33f)};
        draw->AddPolyline(tick, 3, tint, ImDrawFlags_None, line * 0.8f);
    } else {
        draw->AddLine(ImVec2(c.x, c.y - r * 0.5f), ImVec2(c.x, c.y + r * 0.1f), tint, line * 0.8f);
        draw->AddCircleFilled(ImVec2(c.x, c.y + r * 0.42f), line * 0.5f, tint);
    }

    // Close, on the right: a round button the height of Cancel.
    const float button = height - height * 0.3f;
    const ImVec2 b(at.x + width - height * 0.2f - button, mid - button * 0.5f);
    ImGui::SetCursorScreenPos(b);
    const bool close = ImGui::InvisibleButton("##close-message", ImVec2(button, button));
    HomeSpotHere(HomeRow::Footer);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetTooltip("%s", T("Close"));
    const ImVec2 bc(b.x + button * 0.5f, mid);
    draw->AddCircleFilled(bc, button * 0.5f, ImGui::GetColorU32(hovered ? style.Colors[ImGuiCol_ButtonHovered] : style.Colors[ImGuiCol_Button]));
    const float k = font * 0.28f;
    draw->AddLine(ImVec2(bc.x - k, bc.y - k), ImVec2(bc.x + k, bc.y + k), text, line * 0.8f);
    draw->AddLine(ImVec2(bc.x + k, bc.y - k), ImVec2(bc.x - k, bc.y + k), text, line * 0.8f);

    // The title where the task's name goes, a divider, then the text in what is left.
    float x = at.x + height * 0.5f + r + font * 0.7f;
    const float right = b.x - font * 0.8f;
    const std::string title = Elide(message_->title, std::max(0.0f, (right - x) * 0.5f));
    const ImVec2 titleSize = ImGui::CalcTextSize(title.c_str());
    draw->AddText(ImVec2(x, mid - titleSize.y * 0.5f), text, title.c_str());
    x += titleSize.x + font * 0.9f;
    if (!message_->text.empty()) {
        draw->AddLine(ImVec2(x, mid - font * 0.55f), ImVec2(x, mid + font * 0.55f), ImGui::GetColorU32(ImGuiCol_Text, 0.14f), 1.0f);
        x += font * 0.9f;
        const std::string body = Elide(message_->text, std::max(0.0f, right - x));
        draw->AddText(ImVec2(x, mid - font * 0.5f), dim, body.c_str());
        if (body != message_->text && ImGui::IsMouseHoveringRect(ImVec2(x, at.y), ImVec2(right, at.y + height))) ImGui::SetTooltip("%s", message_->text.c_str());
    }

    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(width, height));
    if (close) message_.reset();
}

void LauncherApp::DrawFooter() {
    if (!tvOn_) {
        ImGui::Separator();
        DrawConsoleChip();
    }
    const auto& style = ImGui::GetStyle();
    bool drew = false;
    if (job_.Busy()) {
        drew = true;
        DrawJobRow();
    } else {
        jobShown_ = 0.0f;
    }
    // A line of text in the first line's place sits in the middle of the task row's height.
    const float firstPad = (JobRowHeight() - ImGui::GetFrameHeight()) * 0.5f;
    if (session_) {
        if (!drew) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + firstPad);
        drew = true;
        ImGui::AlignTextToFramePadding();
        const std::string name = Elide(session_->Name(), std::max(ImGui::GetFontSize() * 6.0f, (ImGui::GetContentRegionAvail().x - ConsoleChipWidth()) * 0.5f));
        ImGui::TextColored(Green, finishing_ ? T("Moving the saves of %s back") : session_->Started() ? T("Playing %s") : T("Starting %s"), name.c_str());
        ImGui::SameLine();
        ImGui::TextColored(Dim, T("profile %s"), layout_.profile.c_str());
    }
    if (!drew && message_) {
        DrawMessageRow();
    } else if (!drew && !tvOn_) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + firstPad);
        ImGui::AlignTextToFramePadding();
        const std::string tip = settings_.view == "home" ? T("Scroll or click to pick a game; double-click to play; \"...\" beside Play for every action.")
                                                                : T("Select a game to see it; double-click to play; right-click for every action.");
        ImGui::TextColored(Dim, "%s", Elide(tip, ImGui::GetContentRegionAvail().x - ConsoleChipWidth()).c_str());
    }
}

void LauncherApp::DrawNewProfile() {
    if (openNewProfile_) {
        ImGui::OpenPopup("###new-profile");
        openNewProfile_ = false;
    }
    if (!ImGui::BeginPopupModal((std::string(T("New profile")) + "###new-profile").c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ImGui::TextUnformatted(T("Each profile has its own saves, trophies, input mapping and screenshots."));
    ImGui::TextColored(Dim, "%s", T("Games still show the player name \"Player\": AnyPS5 doesn't let it be changed yet."));
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool submit = ImGui::InputTextWithHint("##name", T("profile name"), &newProfileName_, ImGuiInputTextFlags_EnterReturnsTrue);
    if (!newProfileError_.empty()) ImGui::TextColored(Red, "%s", newProfileError_.c_str());
    if (ImGui::Button(T("Create")) || submit) {
        if (!IsValidProfileName(newProfileName_)) {
            newProfileError_ = T("Use a name that can be a folder name (no \\ / : * ? \" < > |)");
        } else if (std::find(profiles_.begin(), profiles_.end(), newProfileName_) != profiles_.end()) {
            newProfileError_ = T("That profile already exists");
        } else {
            SwitchProfile(newProfileName_);
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(T("Cancel")) || BackPressed()) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

std::string LauncherApp::ProfileBusyReason() const {
    if (session_) return T("a game is running");
    for (const auto& game : result_.games) {
        if (!game.home.empty() && HasSession(game.home)) return game.metadata.name + T(" still has the profile's saves beside its exe; restart the launcher to put them back");
    }
    return {};
}

void LauncherApp::OpenEditProfile() {
    editName_ = layout_.profile;
    editProfile_ = profileSettings_;
    editError_.clear();
    openEditProfile_ = true;
}

void LauncherApp::DrawEditProfile() {
    if (openEditProfile_) {
        ImGui::OpenPopup("Edit profile");
        openEditProfile_ = false;
    }
    const float scale = scale_;
    const float width = ImGui::GetFontSize() * 26;
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * scale, 20.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * scale);
    const bool open = ImGui::BeginPopupModal("Edit profile", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                                                          ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar(2);
    if (!open) return;
    const auto& style = ImGui::GetStyle();
    bool close = DialogHeader(T("Edit profile"), T("Saves, trophies, controls and screenshots stay with the profile."));

    // The avatar follows the name as it's typed.
    const float avatar = ImGui::GetFontSize() * 3.6f;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    DrawProfileAvatar(editName_.empty() ? std::string("?") : editName_, at, avatar);
    ImGui::Dummy(ImVec2(avatar, avatar));
    ImGui::SameLine(0, 16.0f * scale);
    ImGui::BeginGroup();
    ImGui::TextUnformatted(T("Name"));
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool submit = ImGui::InputText("##profile-name", &editName_, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::TextColored(Dim, "%s", T("Games still see the player as \"Player\"."));
    ImGui::EndGroup();
    ImGui::Spacing();

    ImGui::TextUnformatted(T("Console language"));
    ImGui::TextColored(Dim, "%s", T("The language games start in."));
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##profile-language", LanguageLabel(editProfile_.language).c_str())) {
        if (ImGui::Selectable(LanguageLabel("").c_str(), editProfile_.language.empty())) editProfile_.language.clear();
        if (ImGui::Selectable(LanguageLabel("auto").c_str(), editProfile_.language == "auto")) editProfile_.language = "auto";
        if (ImGui::Selectable(LanguageLabel("launcher").c_str(), editProfile_.language == "launcher")) editProfile_.language = "launcher";
        for (const auto& item : ConsoleLanguages()) {
            const auto value = std::to_string(item.number);
            if (ImGui::Selectable(LanguageLabel(value).c_str(), editProfile_.language == value)) editProfile_.language = value;
        }
        ImGui::EndCombo();
    }
    if (!editError_.empty()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(Red, "%s", editError_.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    ImGui::Spacing();

    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    const auto busy = ProfileBusyReason();
    const bool only = profiles_.size() <= 1;
    ImGui::BeginDisabled(!busy.empty() || only);
    ImGui::PushStyleColor(ImGuiCol_Text, Red);
    if (ImGui::Button(T("Delete profile..."), FitLabel(T("Delete profile..."), ImVec2(0, buttonHeight)))) ImGui::OpenPopup("###delete-profile");
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && (only || !busy.empty())) {
        ImGui::SetTooltip("%s", only ? T("It's the only profile") : (T("Not now: ") + busy).c_str());
    }
    const float buttonWidth = ImGui::GetFontSize() * 5.5f;
    ImGui::SameLine(ImGui::GetContentRegionMax().x - buttonWidth * 2 - style.ItemSpacing.x);
    if (ImGui::Button(T("Cancel"), FitLabel(T("Cancel"), ImVec2(buttonWidth, buttonHeight)))) close = true;
    ImGui::SameLine();
    if (PrimaryButton(T("Save"), ImVec2(buttonWidth, buttonHeight)) || submit) {
        try {
            if (editName_ != layout_.profile) {
                if (!busy.empty()) throw std::runtime_error(T("the profile can't be renamed now: ") + busy);
                RenameProfile(layout_, editName_);
                layout_.profile = editName_;
                settings_.profile = editName_;
                SaveSettings(settingsFile_, settings_);
                profiles_ = ListProfiles(layout_.userdata);
            }
            SaveProfile(layout_, editProfile_);
            LoadCurrentProfile();
            trophyAsked_.clear();  // texts may follow the new language
            close = true;
        } catch (const std::exception& failure) {
            editError_ = ReadableText(failure.what());
        }
    }

    // Asked once more before anything goes.
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(T("Delete profile?")) + "###delete-profile").c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        ImGui::Text(T("Delete the profile \"%s\"?"), layout_.profile.c_str());
#ifdef _WIN32
        ImGui::TextColored(Dim, "%s", T("Its saves, trophies, controls and screenshots go to the Recycle Bin."));
#else
        ImGui::TextColored(Amber, "%s", T("Its saves, trophies, controls and screenshots are deleted for good."));
#endif
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, Red);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Fade(Red, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        const bool confirmed = ImGui::Button(T("Delete"), FitLabel(T("Delete"), ImVec2(ImGui::GetFontSize() * 6, 0)));
        ImGui::PopStyleColor(3);
        ImGui::SameLine();
        if (ImGui::Button(T("Keep it"), FitLabel(T("Keep it"), ImVec2(ImGui::GetFontSize() * 6, 0)))) ImGui::CloseCurrentPopup();
        if (confirmed) {
            ImGui::CloseCurrentPopup();
            if (DeleteCurrentProfile()) close = true;
        }
        ImGui::EndPopup();
    }

    if (close) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

bool LauncherApp::DeleteCurrentProfile() {
    try {
        if (const auto busy = ProfileBusyReason(); !busy.empty()) throw std::runtime_error(T("not now: ") + busy);
        const auto doomed = layout_.profile;
        std::string next;
        for (const auto& name : profiles_) {
            if (name != doomed) {
                next = name;
                break;
            }
        }
        if (next.empty()) throw std::runtime_error(T("it's the only profile"));
        const auto folder = layout_.Profile();
        SwitchProfile(next);
        if (layout_.profile != next) throw std::runtime_error(T("couldn't switch to ") + next);
#ifdef _WIN32
        if (const auto code = win::RecycleItem(folder.c_str()); code != 0) {
            throw std::runtime_error(T("couldn't move ") + ToUtf8(folder) + T(" to the Recycle Bin (error ") + std::to_string(code) + ")");
        }
#else
        std::filesystem::remove_all(folder);
#endif
        profiles_ = ListProfiles(layout_.userdata);
        message_ = Message{Green, T("Profile deleted"), "\"" + doomed + T("\" is gone; now using ") + next + "."};
        return true;
    } catch (const std::exception& failure) {
        editError_ = ReadableText(failure.what());
        return false;
    }
}

void LauncherApp::ApplyCurrentTheme() {
    auto& style = ImGui::GetStyle();
    ApplyTheme(style, WantDark(settings_.theme));
    style.ScaleAllSizes(scale_);
    style.FontScaleDpi = scale_;
    if (consoleWindow_) {
        consoleWindow_->SetTheme(WantDark(settings_.theme));
        consoleFrames_ = 3;
    }
}

void LauncherApp::AdoptConfiguredFolder() {
    // Launchers up to 0.2.5 listed a downloaded release twice after a restart: merge those.
    bool changed = MergeDuplicateVersions(versions_);
    if (!settings_.anyps5Folder.empty()) {
        if (const auto* known = FindVersionByFolder(versions_, FromUtf8(settings_.anyps5Folder))) {
            settings_.anyps5Version = known->id;
        } else {
            VersionEntry entry;
            entry.id = "local:" + settings_.anyps5Folder;
            entry.folder = FromUtf8(settings_.anyps5Folder);
            settings_.anyps5Version = PutVersion(versions_, std::move(entry));
            changed = true;
        }
    }
    if (!changed) return;
    try {
        SaveVersions(versionsRoot_, versions_);
    } catch (const std::exception&) {
    }
}

}  // namespace app
