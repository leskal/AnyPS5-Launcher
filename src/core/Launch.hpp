#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/AnyPS5.hpp"
#include "core/GameSettings.hpp"
#include "core/Install.hpp"
#include "core/Session.hpp"
#include "core/Profiles.hpp"
#include "core/Scanner.hpp"

namespace launcher {

struct RunPlan {
    std::filesystem::path executable;
    std::vector<std::string> arguments;  // after the exe's own name
    std::filesystem::path workingDirectory;
    std::filesystem::path logFile;
    std::filesystem::path reportSource;
    std::filesystem::path reportTarget;
    std::vector<std::pair<std::string, std::string>> environment;
};

// Creates the profile's folders, moves the ones AnyPS5 keeps beside the exe into
// the game's folder, and describes how to start the game:
//   profiles/<profile>/saves/<serial>/_sd      -> <game>/_sd
//   profiles/<profile>/saves/<serial>/_sd_mem  -> <game>/_sd_mem
//   profiles/<profile>/saves/<serial>/_sd_backup, _sd_transaction, ... -> <game>/... (when there)
//   profiles/<profile>/_trophy/<serial>        -> <game>/_trophy
//   games/<serial>/data, download0             -> <game>/data, download0
//   games/<serial>/temp0                       -> <game>/temp0
//   library/logs/<serial>/devlog               <- <game>/devlog
// Nothing is linked. FinishRun moves them back. devlog only goes out: it starts
// empty beside the exe and its files are added to the logs' devlog after the run.
// The game's own settings come last, so they win over the profile's language and pc.
RunPlan PrepareRun(const GameEntry& game, const Layout& layout, const ProfileSettings& profile, const TitleEntry* title, const GameSettings& settings = {},
                   const PcSettings& pc = {});

// Adds the launch options: every game's variables, then the game's own (a name
// set twice keeps the game's value), over what PrepareRun set, except the variables
// the launcher keeps for itself. The arguments are every game's followed by the
// game's own, or, for one start with "Play with options...", thisTime instead of both.
void AddLaunchOptions(RunPlan& plan, const LaunchOptions& everyGame, const LaunchOptions& game, const std::string* thisTime = nullptr);

// Every folder that is moved beside the exe for a run: saves, trophies and data, with
// the two lists below.
std::vector<SessionItem> RunFolders(const Layout& layout, std::string_view serial);

// The folders AnyPS5 makes beside the exe for the game itself rather than for a
// profile: devlog (the game's /devlog/app, collected after each run) and temp0 (its
// temporary storage, which it may clear). Kept between runs like data, so nothing
// is left beside the exe.
std::vector<SessionItem> GameRunFolders(const Layout& layout, std::string_view serial);

// The folders AnyPS5 makes now and then beside the exe for the profile's saves:
// _sd_backup (the game's own backups of its saves), _sd_transaction (a save being
// written, to finish after a crash) and the short-lived _sd_backup_tmp, _sd_backup_old,
// _sd_restore_tmp and _sd_restore_old. Kept in profiles/<profile>/saves/<serial> with
// _sd and _sd_mem; optional items, so nothing is made for a game that never needs them.
std::vector<SessionItem> SaveRunFolders(const Layout& layout, std::string_view serial);

// devlog and temp0 that a run left beside the exe before the launcher kept them
// (0.2.x and older) are moved to where they are kept now: devlog's files are added
// to the logs' devlog; temp0 only when nothing is there yet, otherwise it's left.
// The same for the SaveRunFolders that older launchers left there: they
// go to the profile that plays now, the best guess of whose they are.
// Nothing happens while a session is open. Returns the names it moved.
std::vector<std::string> PutAwayRunFolders(const std::filesystem::path& home, const Layout& layout, std::string_view serial);

struct RunReport {
    std::string exit;
    std::string stage;
    double seconds = 0;
    std::string stopKind;
    std::string stopMessage;
    std::string missingFunction;  // "libSceFoo::sceFooBar", the first one the run called
    std::string summary;
};

// After the game exits: moves the profile's folders back, then collects the report.
std::optional<RunReport> FinishRun(const RunPlan& plan);

// How many runs' logs are kept for each game.
inline constexpr std::size_t KeptRunLogs = 10;

// Deletes the logs, reports and recipes (<stamp>.log, .report.json, .recipe.json) beside
// latest of all but the newest keep runs, never latest's own. Other files there
// (install.log, devlog) are left alone; so is one that can't be deleted now.
void PruneRunLogs(const std::filesystem::path& latest, std::size_t keep);

// Moves anyps5-report.json next to the run's log and reads it.
std::optional<RunReport> CollectRunReport(const RunPlan& plan);

std::optional<RunReport> ReadRunReport(const std::filesystem::path& file);

// The newest run report of a game, if any.
std::optional<RunReport> LatestRunReport(const Layout& layout, std::string_view serial);

}
