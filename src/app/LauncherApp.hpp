#pragma once

// The launcher's window: LauncherApp holds its state and draws it. Its member functions are
// spread over LauncherApp.cpp (state, actions, library, details, menus) and one file
// per view (SettingsView.cpp, TrophiesView.cpp, ControlsView.cpp and so on).

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iterator>
#include <deque>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_stdlib.h>

#include <nlohmann/json.hpp>

#include "app/BackgroundJob.hpp"
#include "app/Devices.hpp"
#include "app/Fonts.hpp"
#include "app/FolderPicker.hpp"
#include "app/IconCache.hpp"
#include "app/Platform.hpp"
#include "app/Processes.hpp"
#include "app/Shortcuts.hpp"
#include "app/HomeMusic.hpp"
#include "app/OverlayWindow.hpp"
#include "app/ConsoleWindow.hpp"
#include "app/LogPane.hpp"
#include "app/TrophyToast.hpp"
#include "app/Ui.hpp"
#include "core/AnyPS5.hpp"
#include "core/Archive.hpp"
#include "core/Diagnosis.hpp"
#include "core/Dlc.hpp"
#include "core/FileOps.hpp"
#include "core/FolderWatch.hpp"
#include "core/LogView.hpp"
#include "core/GameSettings.hpp"
#include "core/Storage.hpp"
#include "core/GameCheck.hpp"
#include "core/I18n.hpp"
#include "core/PkgInstall.hpp"
#include "core/InputMapping.hpp"
#include "core/Install.hpp"
#include "core/Launch.hpp"
#include "core/Modules.hpp"
#include "core/PatchInfo.hpp"
#include "core/Playtime.hpp"
#include "core/Profiles.hpp"
#include "core/LaunchLinks.hpp"
#include "core/SaveBackup.hpp"
#include "core/SaveSlots.hpp"
#include "core/SaveSync.hpp"
#include "core/SelfUpdate.hpp"
#include "core/Scanner.hpp"
#include "core/Session.hpp"
#include "core/Settings.hpp"
#include "core/Trophies.hpp"
#include "core/Unwrap.hpp"
#include "core/Utf8.hpp"
#include "core/Versions.hpp"

#ifdef _WIN32
#include "core/WinShim.hpp"
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace app {

using namespace launcher;

template <typename Result>
class Background {
public:
    template <typename Work>
    void Start(Work work) {
        if (running_) return;
        if (worker_.joinable()) worker_.join();
        running_ = true;
        worker_ = std::thread([this, work = std::move(work)]() mutable {
            auto result = work();
            std::lock_guard lock(mutex_);
            finished_ = std::move(result);
            running_ = false;
            // Wakes the window's loop, which waits for events while nothing changes.
            SDL_Event wake{};
            wake.type = SDL_EVENT_USER;
            SDL_PushEvent(&wake);
        });
    }

    std::optional<Result> Take() {
        std::lock_guard lock(mutex_);
        auto result = std::move(finished_);
        finished_.reset();
        return result;
    }

    bool Running() const { return running_; }

    ~Background() {
        if (worker_.joinable()) worker_.join();
    }

private:
    std::thread worker_;
    std::atomic<bool> running_ = false;
    std::mutex mutex_;
    std::optional<Result> finished_;
};

// What the game settings window shows from disk, read in the background: a shader
// cache can hold thousands of files, and walking it held up the window opening.
struct GameFacts {
    std::string serial;
    std::string cacheSize;  // empty when there's no cache
    bool hasSaves = false;
    std::vector<SaveBackup> backups;
};

// One game's saves and backups for the saves window, read in the background, with
// the pictures the saves carry.
struct SavesLoad {
    std::string serial;
    std::string profile;
    std::vector<SaveSlot> slots;
    std::vector<SaveBackup> backups;
    std::map<std::filesystem::path, std::vector<std::uint8_t>> icons;
    std::string error;
};

// One game's installed add-ons for the DLC window, read in the background.
struct DlcLoad {
    std::string location;  // the game's
    std::vector<DlcDetails> dlc;
    std::vector<KeptDlc> kept;  // packages of others, which can be installed again
    std::set<std::string> copies;  // the labels of the installed ones with a kept package
    std::map<std::filesystem::path, std::vector<std::uint8_t>> icons;
    std::string error;
};

// Every game the profile has saves of, for Settings > Saves.
struct SavedGamesLoad {
    std::string profile;
    std::vector<SavedGame> games;
};

// A game's trophies as read in the background; set is empty when it has none.
struct TrophyLoad {
    std::string key;
    std::optional<TrophySet> set;
};

// A game's background (sce_sys/pic0.png, else pic1.png), read, decoded and shrunk to the
// screen in the background; empty when it has none.
struct ArtLoad {
    std::string key;
    Picture picture;
};

// One of the backgrounds shown last.
struct Artwork {
    std::string key;
    SDL_Texture* texture = nullptr;  // artTextures_ owns it
    std::size_t bytes = 0;
};

// A game's folders moved beside its exe, or why that failed.
struct RunStart {
    std::optional<RunPlan> plan;
    std::string error;
};

// A run's end: its folders moved back and its report read, or why that failed.
struct RunEnd {
    std::optional<RunReport> report;
    RunDiagnosis diagnosis;
    std::string error;
};

// How each game's last run went, read from its logs in the background.
struct RunsLoad {
    std::filesystem::path library;
    std::map<std::string, RunDiagnosis> diagnoses;
    std::map<std::string, RunReport> reports;
};

// The answer for one title from PROSPEROPatches or ORBISPatches, or why there is none.
struct OnlineLookup {
    std::string titleId;
    std::optional<TitleOnlineInfo> info;
    std::string error;
};

// Answers are kept for a day; a refresh asks again at once.
constexpr std::int64_t OnlineCacheAge = 24 * 60 * 60;

struct ReleaseList {
    std::string repository;
    std::vector<Release> releases;
    std::string error;
};

// A launcher update downloaded and unpacked in the background, waiting to be put in place.
struct StagedLauncher {
    std::string tag;
    std::filesystem::path exe;  // empty when it failed
    std::string error;
};

struct AnyPS5State {
    AnyPS5Probe probe;
    std::string version;
    std::string versionError;
    std::map<std::string, TitleEntry> titles;
    std::string titlesError;
};

inline AnyPS5State LoadAnyPS5(const std::string& folder, const std::filesystem::path& scratch) {
    AnyPS5State state;
    state.probe = ProbeAnyPS5(folder);
    if (!state.probe.runtime) return state;
    try {
        state.version = QueryRelinkerVersion(*state.probe.runtime, RunToFile, scratch);
    } catch (const std::exception& failure) {
        state.versionError = failure.what();
    }
    if (state.probe.runtime->titleCatalog) {
        try {
            state.titles = LoadTitleCatalog(*state.probe.runtime->titleCatalog);
        } catch (const std::exception& failure) {
            state.titlesError = failure.what();
        }
    }
    return state;
}

class LauncherApp {
public:
    LauncherApp(SDL_Window* window, SDL_Renderer* renderer, float scale);

    // Windows switched between light and dark.
    void ThemeChanged();

    ~LauncherApp();

    // Takes what tasks, scans and the game's end left to do. Runs every loop, even while
    // the launcher is minimized: a game that ends then gets its saves moved back too.
    void Update();

    // Draws the window.
    void Frame();

    bool TakeEvent(const SDL_Event& event);
    // A pad's event while another window is in front: nothing in the launcher's window changes.
    bool QuietEvent(const SDL_Event& event) const;

    // Runs every loop, even while the launcher is minimized: trophy cards over the game.
    // While a pad's test is on screen the pad only shows there: it doesn't move
    // around Settings or press anything (the mouse and keyboard still do).
    void BeforeFrame();

    void Tick();

    // Something on screen moves without input (a task's progress, a scan's spinner, the
    // "Starting" screen, a trophy card): the window keeps drawing every frame rather
    // than waiting for events.
    bool Animating() const;

private:
    // ---- state -------------------------------------------------------------------

    void ApplySettings();

    void LoadCurrentProfile();

    // ---- play time: from the game's window showing to its exit, saved every minute ----

    void TrackPlaytime();

    // Adds the time not yet counted to the profile's file.
    void FlushPlaytime();
    void ReadPlaytimes();

    // Counted time plus what the running session has added since.
    std::uint64_t PlayedSeconds(const std::string& serial) const;

    void SwitchProfile(const std::string& name);

    void RefreshInstalls();

    // Saves left beside an exe because the launcher or the PC stopped during a game.
    void RecoverSessions();

    // The system's preferred languages, best first ("el-GR", "en-US").
    static std::vector<std::string> PreferredLanguages();

    // The language "Same as Windows" picks (asked once, the system's choice doesn't change while we run).
    std::string SystemLanguage();

    void ApplyLanguage();

    // The launcher language list: "Same as Windows (...)" (empty), then each language
    // in its own name. True when the choice changed.
    bool LanguageCombo(const char* id, std::string& value, float width);

    // quiet: started by a change in the games folders, not by the user or a task; if it
    // finds the same games, the list stays as it is.
    void StartScan(bool quiet = false);
    void ApplyScan(ScanResult result);
    // Takes what changed in the games folders and scans again once they have been
    // still for a moment and nothing else is going on (no task, scan or game).
    void WatchGameFolders();
    std::vector<std::filesystem::path> ScanExcluded() const;

    // The AnyPS5 version a game uses: the one it's pinned to, else the selected one.
    const AnyPS5State& StateFor(const std::string& serial) const;

    const TitleEntry* TitleFor(const std::string& serial) const;

    std::string VersionLabelFor(const std::string& serial);

    // Installed games whose relinker isn't the one they'd use now.
    std::vector<const GameEntry*> GamesToReinstall();

    void ReinstallAll();

    const InstallManifest* InstallFor(const GameEntry& game) const;

    // A job on this copy of the game (install, remove, sync before play). Jobs for a
    // title rather than a copy (a save backup) count for every copy of it.
    bool JobOn(const GameEntry& game) const;

    // By the copy, not the title ID: two copies of a game (a .zar and a folder) share the ID.
    bool IsRunning(const GameEntry& game) const;

    // Play turns into Stop under the pointer: the second click of a double-click on Play isn't a Stop.
    bool JustLaunched() const;

    // ---- actions -----------------------------------------------------------------

    // A game folder whose eboot.bin or modules are still SELF: Convert SELF to ELF comes before
    // Install (a folder is relinked as it is; only a .zar is unwrapped while it is extracted).
    static bool NeedsSelfConversion(const GameEntry& game);

    std::string InstallBlocker(const GameEntry& game) const;

    std::string PlayBlocker(const GameEntry& game) const;

    void StartInstall(const GameEntry& game);

    void StartRemoveInstall(const GameEntry& game);

    // Starts a game; with save sync on, newer saves from the sync folder come in first.
    // thisTime: the arguments for this start only ("Play with options..."), instead of the saved ones.
    void Play(const GameEntry& game, std::optional<std::string> thisTime = std::nullopt);
    void OpenPlayWithOptions(const GameEntry& game);
    void DrawPlayWithOptions();
    // The arguments and variables fields of Settings > While playing and Game settings.
    void LaunchArgumentsField(const char* id, std::string& arguments, float width);
    void LaunchVariablesField(const char* id, LaunchVariables& variables, float width);
    static std::string VariableProblemText(const VariableCheck& check);

    // Moves the saves beside the exe in the background (slow when they are on another
    // drive), then LaunchGame starts it. session_ is there from the first moment on.
    void StartGame(const GameEntry& game);
    void LaunchGame(RunStart start);

    // The game ended, or was stopped before it started: its saves are moved back in the
    // background, then SessionFinished takes the outcome and session_ goes.
    void FinishSession(const RunPlan& plan);
    void SessionFinished(RunEnd end);

    // With save sync on, this PC's newer saves go to the sync folder after a run.
    void PushAfterRun(const std::string& serial);

    void StartBackupAllSaves(std::filesystem::path target);

    // ---- Backup and restore of every game's saves ----

    // A small box with an arrow going up (out of it) or down (into it).
    void BoxArrow(ImVec2 at, float size, bool up, ImU32 ink);

    void DrawBackupCard();

    // What a backup zip holds, the games to put back and the profile each goes to.
    void DrawRestoreDialog();

    void StartRestore(std::filesystem::path zip, std::vector<RestoreChoice> choices);

    void StartConvertSelf(const GameEntry& game);

    void StartRestoreOriginals(const GameEntry& game);

    void StartExtract(const GameEntry& game, std::filesystem::path output);

    struct PackageCheck {
        std::filesystem::path path;
        PackageInfo info;
        std::string error;
        std::filesystem::path dlcHome;  // an add-on: the set-up folder replaces was read from
        bool replaces = false;          // it is installed there already
    };

    // Where a package's game goes: the PS4 games folder for PS4 games (the main one when
    // there is none), the main games folder for PS5 games.
    std::filesystem::path PackageFolder(const PackageInfo& info) const;

    // Whether a package is one of the add-on packages the launcher keeps in userdata.
    bool IsKeptPackage(const PackageCheck& check) const;

    // <serial>\app0 or <serial>\app0.zar: the layout AnyPS5 runs games from.
    std::filesystem::path PackageOutput(const PackageInfo& info, bool asZar) const;

    void StartPackageInstall(const PackageCheck& check, bool asZar);

    // The installed game an add-on package is for: the DLC window's game or the selected one
    // when it has that title ID, else the first. Null when there is none.
    const GameEntry* DlcGame(const PackageInfo& info) const;

    void StartDlcInstall(const PackageCheck& check, const GameEntry& game);

    // The package's game, and how to install it: as a .zar or a folder.
    void DrawPackageDialog();

    // ---- Checking a game's files ----

    struct FilesCheck {
        std::string title;
        GameEntry game;
        GameCheckReport report;
    };

    void StartCheckFiles(const GameEntry& game, bool fingerprintZar = false);

    // The outcome of Check files, kept open until closed.
    void DrawFilesCheck();

    void StartPack(const GameEntry& game, std::filesystem::path output);

    // ---- drawing -----------------------------------------------------------------

    // The profile as a pill: avatar, name and a chevron; a menu lists the others.
    static const char* PadTypeName(SDL_GamepadType type);

    // The connected pads with their kind, connection and battery; a live test and vibration.
    void DrawControllers(float width);

    // A live picture of the pad: face buttons, shoulders, d-pad, both sticks and the triggers.
    void DrawPadTest(SDL_Gamepad* pad);

    // The search box: rounded, a magnifier on the left, a clear button once something is typed.
    void DrawSearchField(float width, float height);
    // A rounded text field with a magnifier, and an x that empties it.
    void SearchField(const char* id, std::string& text, const char* hint, float width, float height);

    float ProfileSelectorWidth() const;

    void DrawProfileSelector();

    void DrawTopBar();

    int FooterLines() const;

    float FooterHeight() const;

    float JobRowHeight() const;

    struct Badge {
        const char* text = nullptr;
        ImVec4 color;
    };

    // "PS5" or "PS4" in a small dark tag, as the console's own home screen marks games.
    // right: the tag's top-right corner. height: the tag's height.
    void DrawPlatformTag(ImDrawList* draw, const GameEntry& game, ImVec2 topRight, float height) const;

    Badge BadgeFor(const GameEntry& game) const;

    const GameEntry* SelectedGame() const;

    void ActivateGame(const GameEntry& game);

    void DrawLibrary();

    void DrawEmptyDetails();

    void DrawGrid();

    std::filesystem::path OnlineCacheFolder() const;

    // Looks up the selected game on PROSPEROPatches (PS5) or ORBISPatches (PS4), one title at a time.
    void StartOnlineLookup();

    // ORBISPatches sends the start of long notes: the length says there's more.
    static bool PatchNotesCut(const PatchRelease& patch);

    void DrawStore(const GameEntry& game);

    static void DrawChanges(const GameEntry& game);

    // ---- first start ------------------------------------------------------------------

    void OpenSetup();

    // ---- first start: a sidebar with the steps, the step itself on the right -------------

    static constexpr int SetupSteps = 5;

    struct SetupStepText {
        const char* title;
        const char* subtitle;
    };

    static constexpr SetupStepText SetupStepTexts[SetupSteps] = {
        {N("Look and feel"), N("Theme and library view")},
        {N("Your games"), N("Where your dumps are")},
        {"AnyPS5", N("Relinker and libraries")},
        {N("Trophies"), N("Cards while you play")},
        {N("Your profile"), N("Saves, trophies, controls")},
    };

    static ImU32 Col(int rgb, float alpha = 1.0f);

    // A check mark inside a box of this size.
    static void DrawCheck(ImDrawList* draw, ImVec2 center, float size, ImU32 color, float thickness);

    // The app's mark: a rounded square in the accent with a play triangle.
    // The launcher's icon (assets/icon.png), smooth at the size drawn.
    void DrawLogo(ImDrawList* draw, ImVec2 at, float size);

    // A card to pick: hover and selected states, a check badge when selected. paint draws inside.
    template <typename Paint>
    bool ChoiceCard(const char* id, ImVec2 size, bool selected, Paint paint) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
        const bool hovered = ImGui::IsItemHovered();
        auto* draw = ImGui::GetWindowDrawList();
        const float rounding = 12.0f * scale_;
        const ImVec2 end(at.x + size.x, at.y + size.y);
        draw->AddRectFilled(at, end, ImGui::GetColorU32(hovered ? CardHover : Card), rounding);
        paint(draw, at, end);
        if (selected) {
            draw->AddRect(at, end, ImGui::GetColorU32(Accent), rounding, 0, 2.0f * scale_);
            const float badge = 20.0f * scale_;
            const ImVec2 c(end.x - badge * 0.5f - 8.0f * scale_, at.y + badge * 0.5f + 8.0f * scale_);
            draw->AddCircleFilled(c, badge * 0.5f, ImGui::GetColorU32(Accent));
            DrawCheck(draw, c, badge * 0.8f, IM_COL32_WHITE, 2.0f * scale_);
        } else {
            draw->AddRect(at, end, ImGui::GetColorU32(hovered ? Fade(Accent, 0.5f) : ImGui::GetStyle().Colors[ImGuiCol_Border]), rounding, 0, 1.0f * scale_);
        }
        return clicked;
    }

    // A small window in a palette: title bar, a side panel and three tiles.
    void DrawMiniWindow(ImDrawList* draw, ImVec2 at, ImVec2 end, const Palette& p);

    void DrawSetupSidebar(float width);

    // Counts the games in the chosen folder in the background, so the step can say what it found.
    void CountSetupGames();

    void DrawSetupStep(float width);

    void DrawSetup();

    // ---- TV mode: full screen and larger, for a controller -----------------------------
    // The Home row under a bar of tabs (Games, Settings), with the
    // pad's buttons named along the bottom. Trophies, Screenshots and Settings are the
    // usual dialogs, made larger with everything else: TV mode lays the launcher out as
    // if the screen were 720 points tall. TvModeView.cpp.

    // Turns TV mode on or off now (F11, the top bar's TV button), and keeps the choice.
    void SetTvMode(bool on);

    // Before each frame: full screen and the size for TV mode, and whether back may close a dialog.
    void PrepareTvFrame();

    // In TV mode, every pad's left stick moves as its d-pad does, and the right one scrolls.
    void ReadTvPads();

    // The pads plugged in now: opened when they come, closed when they go.
    void RefreshPads();

    // Which of the tabs is in front: 0 Games, 1 Settings.
    int TvTab() const;

    // Puts the pad on the item just drawn, its highlight showing.
    static void FocusLastItem();

    // ---- the pad on the Home view: ImGui's own moves find nothing in a row that slides, so
    // the view's rows are kept here, and up, down, left and right go from one to the next.
    enum class HomeRow { None, Tabs, Games, Main, Cards, Footer };

    struct HomeSpot {
        HomeRow row;
        ImGuiID id;
        float x;  // its middle
    };

    // The item just drawn can have the pad, in this row (not when it is disabled).
    void HomeSpotHere(HomeRow row);

    // Moves the pad's focus between the spots of this frame.
    void MoveHomeFocus();

    // L1 / R1, L2 / R2, the square button and back on the Games tab.
    void TvInput();

    // The tabs on the left; the pad, the time and the profile on the right.
    void DrawTvTopBar();

    float TvHintHeight() const;

    // Options on the pad: search, the profile, controllers, Settings, leaving TV mode and closing the launcher.
    void DrawTvQuickMenu();

    // The buttons that do something now, named along the bottom, over any dialog.
    void DrawTvHints();

    // Search with the pad: a keyboard on screen, the games filtered as you type.
    void DrawTvKeyboard();

    // The same keyboard for the text field being edited with the pad (a folder, a name).
    void DrawTvFieldKeyboard();

    float TvKeysHeight() const;

    enum class TvKey { None, Text, Delete, Done };

    // The keys, their highlight moved with the pad; text gets what a key types.
    TvKey DrawTvKeys(ImDrawList* draw, ImVec2 at, float width, bool input, std::string& text);

    // The in-game overlay (GameOverlayView.cpp): a bar of cards over the running game.
    bool OverlayWanted();
    bool OverlayEvent(const SDL_Event& event);
    void OpenOverlay();
    void CloseOverlay(bool backToGame);
    void OverlayTick();
    void DrawOverlay(float s);
    void DrawOverlayTrophies(ImVec2 at, ImVec2 size, float s);
    void DrawOverlayPads(ImVec2 at, ImVec2 size, float s);
    void DrawOverlayQuit(ImVec2 at, ImVec2 size, float s);
    std::string ScreenshotKeyName() const;  // the game's Screenshot key ("F12"), empty when it has none

    // ---- home view: a row of tiles, the selected one large ---------------------------

    void DrawHome();

    // The console's main button: white and fully rounded, dark text; a play mark when it plays.
    bool HeroButton(const char* label, ImVec2 size, bool disabled, bool play);

    // A round, see-through button with three dots.
    bool RoundButton(const char* id, float size);

    // A card along the bottom of the home view: an icon, a title and a line; share >= 0 adds a progress bar.
    bool HomeCard(const char* title, const char* line, DetailGlyph glyph, ImVec2 size, float share = -1.0f);

    // ---- links, requests from a second launcher, self-update, issues -----------------

public:
    bool QuitRequested() const;

    // The window's X: closes at once, unless a task (an install, a conversion...) is
    // running, or a game is; then the user is asked first.
    bool CloseRequested();

    void SetStartRequest(std::optional<LaunchRequest> request);

    // Started by an update: say so once.
    void SetJustUpdated();

private:
    std::filesystem::path RequestFile() const;

    // A link opened while the launcher runs reaches it through a small file the
    // second launcher writes (it then exits); checked twice a second.
    void HandleRequests();

    void CopyLink(const GameEntry& game, LaunchRequest::Kind kind);

    // A shortcut to the game on the desktop or in the menu; the message says where.
    void MakeShortcut(const GameEntry& game, ShortcutPlace place);

    void CheckLauncherUpdate();
    void CheckAnyPS5Update();                // at start, for the "AnyPS5 v... is out" chip
    std::optional<Release> AnyPS5Update() const;  // a newer AnyPS5 that isn't downloaded yet

    std::filesystem::path LauncherExe() const;

    // Opens the update dialog; the download starts (or starts again) if it isn't there yet.
    void StartLauncherUpdate();

    // Downloads and unpacks the update in the background, off the job queue, so it never
    // gets in the way of installs or games.
    void StageLauncher();

    bool LauncherUpdateReady() const;

    int StagePercent() const;

    // Puts the downloaded exe in place of this one; with restart, starts it where this window is.
    void ApplyLauncherUpdate(bool restart);

    // Starts the (new) launcher in this window's place, on the same game, and closes this one.
    void RestartLauncher();

    // "A task is running": keep it, or stop it and close once it has stopped.
    void DrawCloseConfirm();

    void DrawLauncherUpdate();

    static std::string UrlEncode(std::string_view text);

    // Opens a new issue on upstream AnyPS5 with the run's facts filled in; you read it and submit it.
    void OpenIssue(const GameEntry& game);

    // ---- game settings, saves, screenshots, reports ---------------------------------

    void StartBackUpSaves(const std::string& serial);

    void StartRestoreSaves(const std::string& serial, const std::filesystem::path& backup);

    void ClearShaderCache(const std::string& serial);

    static std::string FolderSize(const std::filesystem::path& folder);

    // One text file with what a bug report needs, in <library>\reports.
    void MakeReport(const GameEntry& game);

    // Asks for the game settings' disk facts again; StartGameFacts reads them off the UI thread.
    void RefreshGameFacts();

    void StartGameFacts();

    void OpenGameSettings(const GameEntry& game);

    // A labelled row of the game settings: the label and its note on the left, the control on the right.
    template <typename Control>
    void SettingRow(const char* label, const char* note, Control control) {
        ImGui::PushID(label);
        const float split = ImGui::GetContentRegionAvail().x * 0.42f;
        const float top = ImGui::GetCursorPosY();
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + split - ImGui::GetFontSize());
        ImGui::TextUnformatted(label);
        if (note != nullptr && note[0] != 0) ImGui::TextColored(Dim, "%s", note);
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        const float bottom = ImGui::GetCursorPosY();
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + split, top));
        ImGui::BeginGroup();
        ImGui::SetNextItemWidth(-FLT_MIN);
        control();
        ImGui::EndGroup();
        ImGui::SetCursorPosY(std::max(bottom, ImGui::GetCursorPosY()));
        ImGui::Spacing();
        ImGui::PopID();
    }

    // A choice from a few values, stored as AnyPS5 wants it.
    static void ChoiceCombo(const char* id, std::string& value, std::initializer_list<std::pair<const char*, const char*>> choices);

    void DrawGameSettings();

    // Writes the game's settings and own controls as one JSON file.
    void ExportGameSettings(const std::filesystem::path& file);

    // Reads an exported file into the open window (Save keeps it) and the game's controls.
    void ImportGameSettings(const std::filesystem::path& file);

    void OpenScreenshots(const GameEntry& game);

    // A screenshot as a texture, read from disk the first time it's needed (at most a few per frame).
    SDL_Texture* ShotTexture(const std::filesystem::path& file, int& budget);

    void DrawScreenshots();

    // ---- saves ---------------------------------------------------------------------

    // A save's name as the game gave it, else its folder's.
    static std::string SaveLabel(const SaveSlot& slot);

    // The game's name from the library, else the title ID.
    std::string GameNameOf(const std::string& serial) const;

    // The saves window of one game (SavesView.cpp).
    void OpenSaves(const std::string& serial, const std::string& name);

    // Reads the open window's saves again, off the window's thread.
    void RefreshSaves();

    void StartSavesLoad();

    // Takes what the background reads found, and the files picked for Export and Import.
    void TakeSavesLoads();

    void StartDeleteSave(const SaveSlot& slot);

    void StartCopySave(const SaveSlot& slot, const std::string& profile);

    void StartExportSave(const SaveSlot& slot, const std::filesystem::path& target);

    void StartImportSave(const std::filesystem::path& zip);

    // One save: its picture, names and facts, and Copy to, Export and Delete.
    void DrawSaveRow(const SaveSlot& slot, float width, bool blocked);

    void DrawSaves();

    // ---- DLC (DlcView.cpp) ---------------------------------------------------------

    void OpenDlc(const GameEntry& game);

    // The game the open DLC window is for; null when it's closed or the game went away.
    const GameEntry* DlcWindowGame() const;

    // Reads the open window's add-ons again, off the window's thread.
    void RefreshDlc();

    void StartDlcLoad();

    void TakeDlcLoad();

    void ForgetDlcList();

    void StartRemoveDlc(const GameEntry& game, const InstalledDlc& dlc);

    // One add-on: its picture, name and facts, and Remove.
    void DrawDlcRow(const GameEntry& game, const DlcDetails& item, float width, bool blocked);
    void DrawKeptDlcRow(const KeptDlc& kept, float width, bool blocked);
    // The picture, name and facts of a row, with room for a button at the right; moves the cursor to it.
    void DrawDlcCard(const InstalledDlc& dlc, const std::filesystem::path& picture, const std::string& facts, const std::string& tooltip, const char* buttonLabel, float width);

    void DrawDlc();

    // Settings > Saves: every game the profile has saves of, each opening its window.
    void DrawSavedGamesCard();

    // "Starting <game>" until its window shows (or 25 s, where the window can't be found).
    void DrawLaunchScreen();

    // ---- trophies while playing ---------------------------------------------------

    // Polls the running game's _trophy folder (AnyPS5 writes each unlock there at
    // once) and shows a card for every unlock that wasn't there at the start.
    void WatchTrophies(bool now);

    // ---- artwork and trophies -----------------------------------------------------

    static std::string GameKey(const GameEntry& game);

    std::filesystem::path TrophyRecordsFor(const GameEntry& game) const;

    // Reads the selected game's artwork and trophies, one game at a time.
    void StartGameLoads();

    // Puts a loaded background with the ones kept, dropping the ones not shown for longest.
    void KeepArtwork(const ArtLoad& load);

    // The game's background, or null while it isn't loaded or when the game has none.
    SDL_Texture* ArtworkOf(const GameEntry& game);

    // The game's pic0.png behind the details panel, faded into the card toward the bottom.
    void DrawArtwork(const GameEntry& game, ImVec2 at, ImVec2 size);

    const TrophySet* TrophiesOf(const GameEntry& game, bool& loading) const;

    static void ProgressBar(float fraction, float width, ImVec4 color);

    void DrawGradeCounts(const TrophySet& set, std::optional<std::uint32_t> label = std::nullopt);
    // A collection's games down the side of the Trophies window; picks trophyGame_.
    void DrawTrophyGames(const GameEntry& game, const TrophySet& set);

    void DrawTrophySummary(const GameEntry& game);

    // A PS4 list without the key: how many there are, and where the key goes.
    void DrawLockedTrophies(const TrophySet& set);

    void OpenTrophies();

    void DrawTrophies();

    // ---- controls -------------------------------------------------------------------

    std::string ProfileInputHeader() const;

    std::string GameInputHeader() const;

    // One game's own controls; the keys of every game are edited from Settings.
    void OpenControls(const GameEntry& game);

    // The keys of every game of the profile, opened from Settings (and drawn over it).
    void OpenProfileControls();

    InputFile& ControlsTarget();

    // What an action does in the scope being edited, and where that comes from.
    std::vector<std::string> ControlsEffective(const InputActionInfo& action, const char** origin);

    // Called with each SDL event while the controls window waits for a key. True when it took the event.
    bool CaptureEvent(const SDL_Event& event);

    void AssignSource(const InputActionInfo& action, const std::string& source);

    // A pad button, stick or touchpad as a drawn symbol, size by size, at the cursor.
    // False for actions that have no symbol (shake, AnyPS5's own keys).
    static bool PadGlyph(std::string_view name, float size);

    // A key as a keycap. Returns true when clicked.
    static bool Keycap(const char* id, const std::string& text, bool clash, bool removable);

    static std::string LowerText(std::string text);

    // One action as a card: its symbol (or name), then its keys as keycaps. Clicking the
    // card waits for a new key; + adds one; a keycap removes itself.
    void DrawControlRow(const InputActionInfo& action, const std::map<std::string, std::vector<std::string>>& conflicts, InputFile& target);

    void DrawControls();

    void DrawDetails(const GameEntry& game);

    void DrawDetailsBody(const GameEntry& game);

    // The details' small icons, centred on c, u half their size.
    void DrawDetailGlyph(ImDrawList* draw, DetailGlyph glyph, ImVec2 c, float u, ImU32 ink) const;

    // A button with an icon and its label on the left, for the details panel's tiles.
    bool ActionTile(const char* label, DetailGlyph glyph, ImVec2 size);

    // A rounded card in the details panel: a small dim title over its contents.
    template <typename Body>
    void InfoCard(const char* id, const char* title, Body body) {
        const float s = scale_;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, Fade(WindowColor, 0.55f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 12.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12.0f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
        ImGui::BeginChild(id, ImVec2(-FLT_MIN, 0), ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.92f);
        ImGui::TextColored(Dim, "%s", title);
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 2.0f * s));
        body();
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(0, 4.0f * s));
    }

    static void DrawExecutable(const GameEntry& game);

    void DrawStatus(const GameEntry& game);

    // Reads how every game's last run went, from its newest log and that run's report, in the
    // background when that is wanted, and takes the result.
    void UpdateLastRuns();

    void OpenLatestLog(const std::string& serial);

    // ---- the built-in log viewer (LogViewerView.cpp) ----
    void OpenLogViewer(const std::string& serial);
    void LoadLog(std::size_t pick);
    void DrawLogViewer();

    // ---- the console: the running game's log, live (ConsoleView.cpp) ----
    // Runs every loop, even while the launcher is minimized: reads what the game wrote, and
    // opens, draws and closes the console's own window.
    void ConsoleTick();
    // "panel", "window" or empty (closed); kept for the next start.
    void SetConsole(const std::string& place);
    void KeepConsoleWindowPlace();
    void SaveConsoleSettings();
    // The panel is on screen (not in TV mode), and the height it takes under the games.
    bool ConsolePanelShown() const;
    float ConsolePanelHeight() const;
    float ConsoleMostHeight() const;
    void DrawConsolePanel();
    // The title, the tools and the lines, in the panel or the window.
    void DrawConsole(bool ownWindow);
    // The footer's button, and the room it takes there.
    float ConsoleChipWidth() const;
    void DrawConsoleChip();

    // The game menu, drawn like the console's options menu: a rounded panel with the
    // game on top, and rows with an icon whose focus is a solid pill in the text colour.
    bool BeginGameMenu(const char* id, bool contextItem = false);

    void DrawMenuGlyph(ImDrawList* draw, MenuGlyph glyph, ImVec2 c, float u, ImU32 ink) const;

    // The game's name at the top of its menu.
    void MenuHeader(const GameEntry& game);

    void MenuDivider();

    // A row of the game menu that opens a few more rows beside it, like Open folder.
    // ImGui's own menu does the opening and closing; the row is drawn like the others.
    // Between BeginMenuGroup returning true and EndMenuGroup, the rows go into the group.
    bool BeginMenuGroup(const char* label, MenuGlyph glyph);

    void EndMenuGroup();

    // A row of the game menu. Disabled rows stay readable and say why on hover.
    bool MenuRow(const char* label, MenuGlyph glyph, const std::string& disabledReason = "", const std::string& tooltip = "", bool keepOpen = false);

    void DrawActionItems(const GameEntry& game);

    // "More options" makes the open menu taller: it moves up so all of it stays in the window.
    void KeepMenuInWindow();

    // The running task: a spinner and its name, a slim rounded bar that glides to the
    // progress (a sliding light while the size isn't known), the amount done, and Cancel.
    void DrawJobRow();

    // The last message (done, failed, a warning), drawn like DrawJobRow: a ring with a tick or
    // "!", the title, the text and a round close button.
    void DrawMessageRow();

    void DrawFooter();

    void DrawNewProfile();

    // A game whose run didn't finish still has the profile's saves beside its exe,
    // recorded by folder path: renaming or deleting the profile now would lose them.
    std::string ProfileBusyReason() const;

    void OpenEditProfile();

    void DrawEditProfile();

    // Switches to another profile, then deletes (or recycles) this one.
    bool DeleteCurrentProfile();

    void ApplyCurrentTheme();

    // ---- AnyPS5 versions ----------------------------------------------------------

    // A folder set in an older launcher, or by hand, becomes a local version.
    void AdoptConfiguredFolder();

    std::string CurrentVersionLabel() const;

    void SelectVersion(const std::string& id);

    void OpenVersions();

    void LoadReleases(const std::string& repository, bool downloadNewest);

    void StartDownload(const std::string& repository, const Release& release);

    const AnyPS5Probe& ProbeFor(const VersionEntry& entry);

    bool IsInstalled(const std::string& repository, const std::string& tag) const;

    void DrawMissingRelinker();

    // One installed AnyPS5 as a card: an icon, its name and state, Use and a menu.
    void DrawVersionCard(const VersionEntry& entry, bool busy, std::string& remove);

    // The releases of the chosen repository: one row each, newest first.
    void DrawReleaseList(float inner, bool busy);

    void DrawVersions();

    void OpenSettings();

    // Sizes the next window to a share of the launcher's window, kept on screen and centred.
    void FollowWindow(float widthShare, float heightShare);

    // width: the whole row, field and Browse... together; 0: up to the window's edge.
    void FolderField(const char* label, const char* note, const char* id, const std::string& hint, std::string& value, float width = 0.0f);

    // ---- settings: pages in a sidebar, each setting a row with its control on the right ----

    enum class SettingsPage { Library, Games, Appearance, Controls, Saves, Playing, Storage, Launcher };

    struct SettingsPageText {
        SettingsPage page;
        const char* title;
        const char* note;
    };

    static constexpr SettingsPageText SettingsPages[] = {
        {SettingsPage::Library, N("Library"), N("Where your games are, and where the launcher keeps its own files.")},
        {SettingsPage::Games, N("Games"), N("How games are converted, and what the launcher looks up about them.")},
        {SettingsPage::Appearance, N("Appearance"), N("How the launcher looks. A theme shows at once; Save keeps it.")},
        {SettingsPage::Controls, N("Controls"), N("Keys for every game of this profile, and the pads the launcher sees.")},
        {SettingsPage::Saves, N("Saves"), N("Every game's saves, keeping them the same on your other PCs, and backups.")},
        {SettingsPage::Playing, N("While playing"), N("What the launcher does while a game runs, and what every game starts with.")},
        {SettingsPage::Storage, N("Storage"), N("What each game takes on disk, and what can be freed. Freeing happens at once, without Save.")},
        {SettingsPage::Launcher, N("About"), N("This launcher's version and its updates.")},
    };

    // A small line icon for each page, drawn in code like the top bar's.
    void DrawPageGlyph(ImDrawList* draw, SettingsPage page, ImVec2 c, float r, ImU32 ink);

    // A square button with an eye: open when shown is true, struck through when not.
    bool EyeButton(const char* id, bool shown);

    // An on/off switch with a short slide. Returns true when flipped.
    bool Toggle(const char* id, bool* value);
    // A volume control in the style of Toggle: a speaker (click to mute or unmute), a
    // slim track filled up to the value with a knob that grows under the mouse, and the
    // value as text. Drag or click the track, turn the mouse wheel over it, or use the
    // arrow keys or d-pad while it has focus. 0 shows "Off". True when the value changed.
    bool VolumeSlider(const char* id, int* value, float width);
    // A list of devices by name. first: choices before them, as stored value and label. A
    // chosen one that isn't there now stays chosen and says so.
    void DeviceCombo(const char* id, std::string& value, const std::vector<std::string>& devices, const std::vector<std::pair<std::string, std::string>>& first, bool looking);
    // Asks for the graphics cards in the background, once until RefreshDevices.
    void WantGraphicsCards();
    void RefreshDevices();
    // Settings > While playing: the graphics card, microphone, pads and clock.
    void DrawPcSettings(float width);
    // Settings > Storage (StorageView.cpp).
    void DrawStorage();
    void DrawFreeUp(const GameStorage& game);
    // The size of the grid's covers in percent, in the same style: a small and a large
    // cover at the ends of the track.
    bool CoverSizeSlider(const char* id, int* value, float width);
    // The knob's growth, the track and the knob both sliders share. fraction: 0 to 1.
    void DrawSliderTrack(float left, float right, float middle, float fraction, bool hovered, bool active, bool disabled);

    // A rounded card behind whatever body draws, as wide as the page.
    template <typename Body>
    void CardBlock(const char* id, Body body) {
        const float s = scale_;
        const float pad = 16.0f * s;
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(id);
        draw->ChannelsSplit(2);
        draw->ChannelsSetCurrent(1);
        ImGui::SetCursorScreenPos(ImVec2(at.x + pad, at.y + pad));
        ImGui::BeginGroup();
        ImGui::PushItemWidth(width - pad * 2);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - pad * 2);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, WindowColor);
        ImGui::PushStyleColor(ImGuiCol_Button, WindowColor);
        body(width - pad * 2);
        ImGui::PopStyleColor(2);
        ImGui::PopTextWrapPos();
        ImGui::PopItemWidth();
        ImGui::EndGroup();
        const float bottom = ImGui::GetItemRectMax().y + pad;
        draw->ChannelsSetCurrent(0);
        draw->AddRectFilled(at, ImVec2(at.x + width, bottom), ImGui::GetColorU32(CardHover), 12.0f * s);
        draw->ChannelsMerge();
        ImGui::PopID();
        ImGui::SetCursorScreenPos(ImVec2(at.x, bottom));
        ImGui::Dummy(ImVec2(width, 10.0f * s));
    }

    // One setting: its name and a line about it on the left, its control on the right.
    template <typename Control>
    void SettingRow(const char* id, const char* title, const char* note, float controlWidth, Control control) {
        const float s = scale_;
        const float pad = 16.0f * s;
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(id);
        draw->ChannelsSplit(2);
        draw->ChannelsSetCurrent(1);
        const float textWidth = width - pad * 3 - controlWidth;
        const float textHeight = ImGui::GetTextLineHeight() + (note != nullptr && note[0] != 0 ? ImGui::CalcTextSize(note, nullptr, false, textWidth).y + 3.0f * s : 0.0f);
        const float inner = std::max(textHeight, ImGui::GetFrameHeight());
        ImGui::SetCursorScreenPos(ImVec2(at.x + pad, at.y + pad + (inner - textHeight) * 0.5f));
        ImGui::BeginGroup();
        ImGui::TextUnformatted(title);
        if (note != nullptr && note[0] != 0) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + textWidth);
            ImGui::TextColored(Dim, "%s", note);
            ImGui::PopTextWrapPos();
        }
        ImGui::EndGroup();
        ImGui::SetCursorScreenPos(ImVec2(at.x + width - pad - controlWidth, at.y + pad + (inner - ImGui::GetFrameHeight()) * 0.5f));
        ImGui::BeginGroup();
        ImGui::PushStyleColor(ImGuiCol_FrameBg, WindowColor);
        ImGui::PushStyleColor(ImGuiCol_Button, WindowColor);
        control();
        ImGui::PopStyleColor(2);
        ImGui::EndGroup();
        const float bottom = at.y + pad * 2 + inner;
        draw->ChannelsSetCurrent(0);
        draw->AddRectFilled(at, ImVec2(at.x + width, bottom), ImGui::GetColorU32(CardHover), 12.0f * s);
        draw->ChannelsMerge();
        ImGui::PopID();
        ImGui::SetCursorScreenPos(ImVec2(at.x, bottom));
        ImGui::Dummy(ImVec2(width, 8.0f * s));
    }

    void ToggleRow(const char* id, const char* title, const char* note, bool* value);

    // The trophy card rows (on or off, sound, where, how, a sample), edited in draft_:
    // on Settings > Playing and in the first-time setup.
    void DrawTrophyCardSettings();

    // A label above a group of rows.
    void GroupLabel(const char* text);

    void DrawSettingsNav(float width);

    // One width for the About page's buttons: the widest label fits.
    static float AboutButtonWidth();

    void DrawSettingsPage(float width);

    void DrawSettings();

    SDL_Window* window_;
    std::unique_ptr<IconCache> icons_;
    float scale_;
    std::filesystem::path launcherFolder_;
    std::filesystem::path settingsFile_;
    Settings settings_;
    const bool hostIntel_ = HostIsIntel();
    const std::string cpuName_ = HostCpuName();
    std::string settingsError_;
    Layout layout_;
    std::vector<std::string> profiles_;
    ProfileSettings profileSettings_;
    std::string profileError_;
    AnyPS5State anyps5_;
    Background<AnyPS5State> anyps5Loader_;
    bool anyps5Pending_ = false;
    std::map<std::string, InstallManifest> installs_;
    std::map<std::string, RunReport> lastRuns_;
    Settings draft_;
    ProfileSettings draftProfile_;
    std::string saveError_;
    bool openSettings_ = false;
    std::string search_;
    std::optional<int> coverPreview_;  // the size Settings shows on the grid behind it before Save
    bool coverSizeUnsaved_ = false;    // changed with Ctrl + mouse wheel; saved when Ctrl is let go
    std::string selected_;
    std::filesystem::path versionsRoot_;
    VersionStore versions_;
    Background<ReleaseList> releasesLoader_;
    std::optional<ReleaseList> releases_;
    std::string releasesRepository_ = OfficialRepository;
    std::string newRepository_;
    std::string versionsError_;
    std::string localPick_;
    std::string renamingVersion_;  // the local version being named in AnyPS5 versions
    std::string renameText_;
    bool renameFocus_ = false;
    SettingsPage settingsPage_ = SettingsPage::Library;
    bool versionsInSettings_ = false;
    bool addingFork_ = false;
    float homeWheel_ = 0.0f;  // wheel notches not yet turned into a move along the home row  // the "Add a fork" line shows its field
    bool forkFocus_ = false;
    std::map<std::string, AnyPS5Probe> versionProbes_;
    std::shared_ptr<std::optional<VersionEntry>> downloaded_;
    // Check files: the worker's result, then what the result window shows.
    std::shared_ptr<std::optional<FilesCheck>> checkResult_;
    std::optional<FilesCheck> filesCheck_;
    bool openFilesCheck_ = false;
    bool openVersions_ = false;
    bool openMissing_ = false;
    bool missingAsked_ = false;
    bool latestWanted_ = false;
    bool openNewProfile_ = false;
    bool openEditProfile_ = false;
    std::string editName_;
    ProfileSettings editProfile_;
    std::string editError_;
    std::string newProfileName_;
    std::string newProfileError_;
    std::unique_ptr<TrophyToast> toast_;
    int sampleTrophy_ = 0;  // the grade the next sample card shows, bronze first
    HomeMusic music_;
    std::map<std::pair<std::uint32_t, std::int32_t>, std::uint64_t> seenUnlocks_;
    std::optional<TrophySet> runTrophies_;  // the running game's list, for the cards
    bool watchPrimed_ = false;
    Uint64 nextWatch_ = 0;
    Background<TrophyLoad> trophyLoader_;
    std::map<std::string, std::optional<TrophySet>> trophies_;  // by game location
    std::set<std::string> trophyAsked_;
    Background<ArtLoad> artLoader_;
    std::unique_ptr<IconCache> artTextures_;  // apart from icons_, which a scan clears
    std::vector<Artwork> art_;                // the last ones shown, the newest at the end
    std::set<std::string> artAsked_;
    bool openTrophies_ = false;
    int trophyFilter_ = 0;
    std::size_t trophyGame_ = 0;  // the collection game shown in the Trophies window
    bool showHidden_ = false;
    bool openControls_ = false;
    std::string controlsSerial_;
    std::string controlsName_;
    int controlsScope_ = 0;  // 0: this game, 1: every game of the profile
    InputFile controlsProfile_;
    InputFile controlsGame_;
    std::string capture_;  // the action waiting for a key
    bool captureReplace_ = false;
    std::string captureNote_;
    std::string controlsError_;
    std::map<std::string, RunDiagnosis> diagnoses_;
    std::atomic<bool> runsStop_ = false;          // the launcher is closing; declared before runsLoader_, whose thread reads it
    Background<RunsLoad> runsLoader_;
    bool runsWanted_ = false;                     // read the last runs (again) once the loader is free
    std::set<std::string> runsSince_;             // games that ended a run while the loader was reading
    mutable std::map<std::string, AnyPS5State> pinnedStates_;  // versions games are pinned to, by id
    std::vector<std::string> reinstallQueue_;                  // game locations, installed one after another
    std::string pendingPlay_;                                  // a game waiting for its saves to sync
    std::optional<std::string> playArguments_;                // "Play with options...": the arguments of the start that is coming
    std::string playWithLocation_;                             // the game "Play with options..." is open for
    std::string playWithName_;
    std::string playWithArguments_;
    bool openPlayWith_ = false;
    std::optional<LaunchRequest> pendingRequest_;              // from a link, handled once the games are scanned
    Background<ReleaseList> anyps5Releases_;  // checked at start (see CheckAnyPS5Update)
    std::optional<ReleaseList> anyps5Latest_;
    Background<ReleaseList> launcherReleases_;
    std::optional<LauncherUpdate> launcherUpdate_;
    Background<StagedLauncher> launcherStager_;
    std::shared_ptr<JobControl> stageControl_;      // the background download's progress
    std::optional<StagedLauncher> stagedLauncher_;  // ready, or failed
    bool updateApplied_ = false;                    // the new exe is in place
    bool openLauncherUpdate_ = false;
    bool quitRequested_ = false;
    std::string systemLanguage_;  // see SystemLanguage()
    std::string trophyLanguage_;  // the launcher language the trophy lists were read in
    bool languageWanted_ = false;  // Settings changed the language: switch before the next frame
    std::optional<std::string> languagePreview_;
    bool menuMore_ = false;  // the game menu shows its less used actions too
    float jobShown_ = 0.0f;  // the bottom bar's drawn progress, gliding to the real one
    float menuMinWidth_ = 270.0f;  // the game menu's narrowest rows (unscaled); its groups' are narrower  // the setup's choice, shown before it is saved
    bool askClose_ = false;       // the window's X was pressed while a task or a game runs
    bool closeAfterJob_ = false;  // close as soon as the running task or game has ended
    bool launcherChecked_ = false;
    bool openSetup_ = false;
    int setupStep_ = 0;
    std::string setupProfile_;
    std::string setupError_;
    bool setupCanGoOn_ = true;
    Background<int> setupCounter_;     // games found in the chosen folder; -1: can't read it
    std::string setupCounted_;         // the folder it counted
    std::optional<int> setupGameCount_;
    std::string setupSeen_;            // the path as last typed, and when
    std::uint64_t setupSeenAt_ = 0;
    std::string launcherCheckError_;
    Uint64 nextRequestCheck_ = 0;  // the last run of each game, by serial
    // Game settings window.
    bool openGameSettings_ = false;
    std::string settingsSerial_;
    std::string settingsName_;
    GameSettings gameSettings_;
    std::vector<SaveBackup> backups_;
    std::string gameSettingsError_;
    std::string gamePin_;
    std::string cacheSize_;  // read in the background when the window opens
    bool hasSaves_ = false;
    bool factsReady_ = false;
    bool factsWanted_ = false;
    Background<GameFacts> factsLoader_;
    // Saves window.
    bool openSaves_ = false;
    bool savesInSettings_ = false;  // opened from Settings, so drawn over it
    std::string savesSerial_;
    std::string savesName_;
    int savesTab_ = 0;  // 0 the saves, 1 the backups
    bool savesWanted_ = false;
    Background<SavesLoad> savesLoader_;
    std::optional<SavesLoad> savesList_;
    std::optional<SaveSlot> saveExporting_;  // the save Export writes
    std::string saveExportPick_;             // where it goes
    std::string saveImportPick_;             // the zip Import reads
    // DLC window.
    bool dlcOpen_ = false;
    bool openDlc_ = false;
    std::string dlcLocation_;
    bool dlcWanted_ = false;
    Background<DlcLoad> dlcLoader_;
    std::optional<DlcLoad> dlcList_;
    Background<SavedGamesLoad> savedGamesLoader_;
    int devicesAsked_ = 0;  // counts RefreshDevices; a list looked up before the last one is dropped
    Background<std::pair<int, std::vector<std::string>>> cardsLoader_;
    std::optional<std::vector<std::string>> cards_;        // the graphics cards; empty until asked for
    std::optional<std::vector<std::string>> microphones_;
    std::atomic<bool> storageStop_ = false;  // the launcher closes: no need to measure on
    // What is on disk changed, or may have: a measurement started before this is dropped.
    void StorageChanged() {
        ++storageChange_;
        storage_.reset();
    }
    int storageChange_ = 0;
    Background<std::pair<int, std::vector<GameStorage>>> storageLoader_;  // with storageChange_ as it was at the start
    std::optional<std::vector<GameStorage>> storage_;
    bool storageFreeing_ = false;  // the running task frees space; its outcome goes to storageError_
    std::string storageError_;
    StorageChoice storageChoice_;
    std::optional<SavedGamesLoad> savedGames_;
    std::string exportPick_;
    std::string backupPick_;          // where Back up to a zip writes
    std::string restorePick_;         // the zip Restore reads
    std::shared_ptr<std::optional<std::filesystem::path>> backupMade_;
    bool restoreDone_ = false;
    // What the profiles have saved, for the backup card: counted off the window's thread.
    struct SummaryCount {
        bool all = false;
        SavesSummary summary;
    };
    Background<SummaryCount> savesCounter_;
    std::optional<SummaryCount> savesSummary_;
    struct RestorePlan {
        std::filesystem::path zip;
        std::vector<BackupGame> games;
        std::string error;
        std::vector<bool> chosen;
        std::map<std::string, std::string> into;  // profile in the zip -> profile here
    };
    Background<RestorePlan> restoreReader_;
    std::optional<RestorePlan> restorePlan_;
    bool openRestore_ = false;
    bool backupAllProfiles_ = false;
    bool showTrophyKey_ = false;
    std::string importPick_;
    // Installing a package: the file picked, what it holds, and the new game to select.
    std::string packagePick_;
    Background<PackageCheck> packageReader_;
    std::optional<PackageCheck> packageCheck_;
    bool openPackageDialog_ = false;
    bool packageAsZar_ = true;
    std::string selectAfterScan_;
    // Screenshots window.
    bool openScreenshots_ = false;
    // The log viewer.
    bool openLog_ = false;
    std::string logSerial_;
    std::string logName_;
    std::vector<std::filesystem::path> logFiles_;
    std::size_t logPick_ = 0;
    LogPane logPane_;
    std::uint64_t logCheckedAt_ = 0;
    // The console.
    LogPane consolePane_;
    std::filesystem::path consoleFile_;    // the run it shows; empty: none yet
    std::string consoleName_;              // and its game
    bool consoleLive_ = false;             // that run is still going
    std::uint64_t consoleReadUntil_ = 0;   // the last lines may come a moment after the game ends
    std::uint64_t consoleCheckedAt_ = 0;
    std::unique_ptr<ConsoleWindow> consoleWindow_;  // open while settings_.console is "window"
    bool consoleAsked_ = false;            // the user just opened it: it comes to the front
    std::uint64_t consoleBusyUntil_ = 0;   // drawn every frame until then: it was just used
    int consoleFrames_ = 0;                // frames its window still has to draw
    int logTextSeen_ = 0;                  // settings_.logTextSize as last seen; 0: not yet
    std::uint64_t logTextSaveAt_ = 0;      // when a new one is saved: once it stops changing; 0: nothing to save
    float consoleGrab_ = 0.0f;             // where the panel's edge was taken hold of
    std::vector<std::filesystem::path> shots_;
    std::set<std::filesystem::path> shotLoaded_;
    int shotViewed_ = -1;
    // The launch screen, until the game's window shows.
    bool launching_ = false;
    Uint64 launchStarted_ = 0;
    bool minimizedForGame_ = false;
    // Controllers in Settings.
    std::map<SDL_JoystickID, SDL_Gamepad*> pads_;
    SDL_JoystickID padTest_ = 0;
    bool padTestDrawn_ = false;  // the test is on screen in this frame
    bool padTesting_ = false;    // it was in the last one: the pad only shows there, and back ends it
    Background<OnlineLookup> onlineLoader_;
    std::map<std::string, TitleOnlineInfo> online_;
    std::map<std::string, std::string> onlineErrors_;
    std::set<std::string> onlineAsked_;  // titles looked up (or being looked up) this session
    std::string onlineRefresh_;          // a title whose cached answer should be ignored
    Background<ScanResult> scan_;
    BackgroundJob job_;
    std::string jobSerial_;
    std::string jobLocation_;  // the copy the job works on; empty: every copy of jobSerial_
    std::unique_ptr<GameSession> session_;
    Background<RunStart> runStarter_;
    Background<RunEnd> runFinisher_;
    bool finishing_ = false;       // session_ ended; its saves are being moved back
    std::string startFailure_;     // the game couldn't be started, told once its saves are back
    std::string sessionLocation_;  // the copy that runs (its location), as two copies share a title ID
    Playtimes playtimes_;           // the current profile's
    bool playtimesUnread_ = false;  // the file is there but couldn't be read: tried again
    Uint64 nextPlaytimesRead_ = 0;
    Uint64 nextPlaytimeFlush_ = 0;  // after a flush that failed
    std::uint64_t sessionStartedAt_ = 0;  // SDL ticks
    std::uint64_t windowSeenAt_ = 0;      // 0: no window yet
    std::uint64_t windowCheckedAt_ = 0;
    std::uint64_t countedUntil_ = 0;      // counted up to here; 0: nothing yet
    bool sessionCounted_ = false;         // this session is in the session count
    ScanResult result_;
    bool scanned_ = false;
    bool rescanWanted_ = false;
    bool quietScan_ = false;          // the running scan is a quiet one (see StartScan)
    FolderWatch folderWatch_;
    bool foldersChanged_ = false;     // something that matters changed since the last scan
    std::uint64_t foldersChangedAt_ = 0;  // SDL ticks of the latest such change
    std::optional<Message> message_;
    // TV mode: on, and how much larger than the screen's own scale.
    bool tvOn_ = false;           // what the window shows now; settings_.tvMode is what is kept
    float baseScale_ = 1.0f;      // the screen's own scale; scale_ is this times the TV zoom
    bool focusTile_ = false;      // put the pad (or the keys) on the Home row's selected game in the next frame
    bool openTvKeyboard_ = false;
    bool openTvMenu_ = false;     // open the quick menu
    bool openProfileMenu_ = false;  // and the profile's, from there
    bool tvFieldOpen_ = false;    // the keyboard types into a field, since the last frame
    int tvKeyRow_ = 1;            // the key the pad is on
    int tvKeyColumn_ = 0;         // its place on the row, in key widths
    bool tvShift_ = false;
    bool tvSymbols_ = false;
    std::vector<HomeSpot> homeSpots_;  // drawn in this frame
    ImGuiID homeTarget_ = 0;      // the spot that gets the pad when it is drawn next
    HomeRow homeRow_ = HomeRow::None;  // the row the pad was on in the last frame
    bool focusSettingsPage_ = false;   // put the pad on the list of Settings' pages, on the one shown
    bool enterSettingsPage_ = false;   // and here, on the first setting of the page
    bool settingsListHad_ = false;     // the list of pages had the focus in the last frame
    bool settingsPageHad_ = false;     // the page beside it had the pad in the last frame
    bool padCaptured_ = false;    // Controls was waiting for a key in the last frame
    bool padTaken_ = false;       // the pad's buttons belong to Controls or the keyboard now
    bool tvKeyboardOpen_ = false; // the keyboard was on screen in the last frame
    ImVec2 menuAt_;               // under the status line's segment whose menu is open

    std::unique_ptr<OverlayWindow> overlay_;
    int overlayCard_ = 0;           // the focused card
    int overlayPanel_ = 0;          // 0: the bar; 1: trophies; 2: controllers; 3: "Quit the game?"
    int overlayRow_ = 0;            // the focused row in a panel
    float overlayScroll_ = 0.0f;
    std::optional<TrophySet> overlayTrophies_;  // with what is earned, read when the overlay opens
    bool overlayBackground_ = false; // pads reach the launcher while the game is in front
    bool overlayHotkey_ = false;     // Shift+F1 is ours (Windows)
    bool launcherPads_ = true;       // the main window's ImGui reads the pads
    std::uint64_t padsRefreshedAt_ = 0;
    std::uint64_t screenshotAt_ = 0; // SDL ticks: press the screenshot key then, in the game
    bool screenshotDown_ = false;
    std::string overlayShotKey_;     // ScreenshotKeyName() when the overlay opened
    float tvTop_ = 0.0f;          // where the tab bar ends and the hints begin: dialogs fit between them
    float tvBottom_ = 0.0f;
};

}  // namespace app
