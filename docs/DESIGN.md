# AnyPS5 Launcher design

A desktop frontend for [AnyPS5](https://github.com/boykopovar/AnyPS5): it lists the user's PS5 games, converts each one with the AnyPS5 relinker, launches it, and keeps the player's saves, trophies and settings in one place.

Status: implemented are the game scanner (a main games folder and an optional PS4 one), the settings file, profiles, installing games with the relinker, launching them in their profile's run folder, the right-click conversions (SELF to ELF, `.zar` to folder, folder to `.zar`), the AnyPS5 version manager with per-game pins, the trophy viewer with in-game trophy cards, the in-game overlay, controls, game settings, store info, save backups and sync, and the launcher's own updater on Windows and Linux. What is still open is listed under "Not done" in each section and under "Still to verify on Windows".

## Principles

- **No changes to AnyPS5 are required.** The launcher uses AnyPS5 only through documented interfaces: the relinker command line and exit codes, the runtime layout, environment variables and the run report. The one feature that needs an upstream change (player name) is left out until the change exists.
- **Separate repository.** AnyPS5 is the relinker and runtime. Its rules (no code comments, every dependency a submodule built from source, a C++20-standard-library-only relinker, CI gates) and its release schedule don't fit a GUI app.
- **The player's data is precious; everything else can be rebuilt.** Converted games, caches and logs can be deleted at any time. Saves, trophies and settings live in one folder the user backs up.
- **Refuse rather than guess.** Damaged archives, unknown executables, name collisions and the like are reported with the reason, never worked around silently.

## Stack

C++20, CMake 3.25+, Ninja, WinLibs GCC 15 (the same toolchain as AnyPS5 on Windows). SDL3 for windowing and controllers, Dear ImGui with the SDL renderer backend, nlohmann/json, ZArchive with zstd, stb_image, LibAtrac9 (decodes `snd0.at9` for the Home view's music). The Windows build links statically into one `.exe`, which the self-updater relies on. Licence GPL-2.0, the same as AnyPS5 and KytyPS5.

## Interfaces relied on in AnyPS5

Designed against upstream `514a52b` (23 Nov 2026). Re-check these when upstream changes `docs/user/USAGE.md`.

| Interface | Where it's defined |
|---|---|
| `relinker --windows [flags] <eboot.elf> <out.exe>`, exit codes 0 (ok), 1 (bad arguments), 2 (conversion failed), `FAIL:` lines on stderr | `docs/user/USAGE.md`, `core/relinker/main.cpp` |
| Runtime layout: `app0/` and the state folders relative to the working directory; `libs/` beside the `.exe` | `docs/user/USAGE.md` |
| `app0.zar` found at the path of `/app0` plus `.zar` | `core/libs/prx/libc/src/AppArchive.cpp` |
| `anyps5-report.json`, schema version 1 | `docs/run-report.schema.json` |
| Environment variables `ANYPS5_INPUT_CONFIG`, `ANYPS5_SCREENSHOTS`, `ANYPS5_LANGUAGE`, `ANYPS5_LOG_FILE`, `ANYPS5_SHADER_CACHE_DIR`, `ANYPS5_ENTITLEMENTS` | `docs/dev/ENVIRONMENT.md` |
| Release assets `relinker-<tag>.exe`, `prx-windows-<tag>.zip` (files under `libs/`), each with a `sha256:` digest | `.github/workflows/release.yml` |
| SELF magic numbers and the decrypted-or-encrypted test | `tools/unwrap_self.py`, `core/relinker/cli/src/NativeModules.cpp` |
| Trophy files `_trophy/<user id>_<label>.txt` and `.stats.txt`; `trophyNN.ucp` container | `core/libs/prx/libSceNpTrophy2` |
| PS4 trophy files `_trophy/trophyNN.<user id>` (a trophy id a line, no time); `trophyNN.trp` container | `core/libs/prx/libSceNpTrophy/Export.cpp` |
| `tools/titles.json` per-title relink flags | `tools/title_run.py` |
| Patch suggestions, `tools/suggest_patches.py --json`, `schemaVersion` 1 | `tools/suggest_patches.py` |

The relinker's ordinary stdout is human text with no stability promise: show it in logs, don't parse it.

## Folders

```
<launcher folder>\anyps5-launcher.json     settings, next to the .exe (portable)
<userdata>\                                one setting; this is what gets backed up
  profiles\<profile>\
    profile.json                           name, language
    saves\<serial>\_sd\  _sd_mem\  _sd_backup\  _sd_transaction\  (the last two only once the game made them)
    _trophy\<serial>\
    input\anyps5-input.ini, anyps5-input.<serial>.ini
    screenshots\<serial>\
  games\<serial>\
    data\  download0\  temp0\  anyps5-entitlements.ini  anyps5-entitlements.run.ini (made at each start of a game with add-ons)
    meta\                                  trophyNN.ucp, icon0.png, param.json copies
  dlc-packages\<serial>\                  <content ID>.pkg: copies of installed add-ons' packages
<library>\                                 one setting; rebuildable
  logs\<serial>\                          install.log, <time>.log, <time>.report.json, devlog\
  shader-cache\<serial>\
  shortcuts\<serial>.ico                 the icon of a game's shortcuts (.png on Linux)
  cache\scan\                             scan.json and icons\<hash>.png: what the last scan read (see "Game discovery")
  cache\prosperopatches\<titleId>.json     store info, kept a day
<games>\<game>\                            a game set up for AnyPS5 (see "Installing a game")
  anyps5-launcher-install.json            marks the folder as set up
  <serial>.exe                            the relinker's output (+ its other outputs)
  app0\                                   the game's files, or the extracted part of a .zar
  app0.zar                                .zar games: the archive, moved here unchanged
  anyps5-launcher-session.json            only while a game runs: where the save folders came from
  _sd\ _sd_mem\ _sd_backup\ _trophy\ data\ download0\  only while a game runs: the profile's folders, moved in (and _sd_transaction, ... when there)
  temp0\ devlog\                           only while a game runs: the game's; temp0 moved in from userdata, devlog made empty and collected into the logs after
```

The launcher makes no links of any kind: no hard links, junctions or symbolic links. Files are only moved (renamed, or across drives copied with their dates and then deleted) or extracted. On Windows `std::filesystem` can neither delete a read-only file nor set its date: use `RemoveTree` and `CopyDate` (`src/core/FileOps.cpp`) for saves.

Both default to folders beside the launcher (`library\`, `userdata\`), so a fresh launcher folder is self-contained. AnyPS5 versions the launcher downloads itself go to `anyps5\<owner>\<repo>\<tag>\` beside the launcher (see "AnyPS5 versions").

Settings live in `anyps5-launcher.json` next to the launcher's `.exe`, so the launcher is portable. That folder must be writable: don't install the launcher under `Program Files`. Today the file holds:

| Key | Meaning |
|---|---|
| `anyps5Folder` | AnyPS5 clone with a full build, or an extracted release (see "Finding AnyPS5") |
| `gamesFolder` | the main folder scanned for games |
| `ps4GamesFolder` | optional second folder for PS4 games; empty means none |
| `anyps5Version` | the chosen AnyPS5 version (see "AnyPS5 versions") |
| `ps4TrophyKey` | the user's own PS4 trophy key, for PS4 trophy texts; absent when not set |
| `syncFolder` | the save sync folder; empty means no sync |
| `libraryFolder` | empty means `library\` beside the launcher |
| `userdataFolder` | empty means `userdata\` beside the launcher |
| `profile` | the current profile |
| `version` | file format version, currently 1 |

It also keeps the launcher's own preferences: `theme`, `language`, `view`, `coverSize`, `window`, `console`, `consoleHeight`, `consoleWindow`, `keepDlcPackages`, `logTextSize`, `onlineInfo`, `trophyPopups`, `trophySound`, `trophyPosition`, `trophyAnimation`, `trophyStyle`, `hideWhilePlaying`, `checkUpdates`, `graphicsCard`, `microphone`, `padIdentify`, `dateFormat`, `timeFormat`, `launchArguments`, `launchVariables`, `intelFlag`, `windowsFlag`, `lastBackupFile` and `lastBackupTime`.

A profile's own settings are in `profiles\<profile>\profile.json`: `name` and `language` (empty, `auto` or 0 to 30, passed as `ANYPS5_LANGUAGE`). Profile names become folder names, so characters Windows forbids are refused; non-Latin names are fine.

Saving rewrites the file atomically (temporary file, then rename) and keeps keys it doesn't know. An unreadable file is reported at the top of the window and replaced on the next save.

There are two games folders: `gamesFolder` and the optional `ps4GamesFolder` (Settings > Library), both shown in one library (`GameFolders` in `src/core/Settings.cpp`). When one lies inside the other, only the wider one is scanned. Packages installed from a `.pkg` go to the PS4 folder for PS4 games when it is set, and to the main folder otherwise. Scans never write to games folders; only the conversions below do, and only when the user asks.

Rules:

- The library and userdata folders must not be inside either games folder (Settings refuses to save that), and scans skip them anyway: a converted game's `app0\` holds both `eboot.bin` and `sce_sys\param.json` and would be listed again.
- Keep userdata on the same drive as the games, so saves are renamed in and out for each run rather than copied.

## Who owns what

| Data | Owner | How it's redirected |
|---|---|---|
| Saves (`_sd`, `_sd_mem`) | player | moved beside the exe for the run, moved back after |
| The game's own save backups (`_sd_backup`, from `sceSaveDataBackup`) and a save being written (`_sd_transaction`; `_sd_backup_tmp`, `_sd_backup_old`, `_sd_restore_tmp`, `_sd_restore_old` while AnyPS5 works) | player | the same, kept in `saves\<serial>` beside `_sd`; nothing is made for them until the game does (`optional` in the session file) |
| Trophies (`_trophy`) | player | moved in and back |
| Input mapping | player | `ANYPS5_INPUT_CONFIG`; the runtime also reads `anyps5-input.<TITLEID>.ini` beside it |
| Screenshots | player | `ANYPS5_SCREENSHOTS` |
| Language | player | `ANYPS5_LANGUAGE` |
| Player name | player | not possible yet: `"Player"` is hard-coded in `libSceUserService` |
| `data`, `download0` | game | moved in and back |
| `temp0` (temporary storage, `/temp0`) | game | moved in and back, from `games\<serial>\temp0`; the game may clear it |
| `devlog\app` (the game's own `/devlog/app`) | game | starts empty beside the exe; after the run its files are added to `logs\<serial>\devlog`, replacing same-named ones (so a file there held open can't stop the start); AnyPS5 makes it at every start, at a fixed place |
| Owned add-ons | game | `ANYPS5_ENTITLEMENTS`; the files of installed ones are in `<game>\addcontN` (see "Add-ons") |
| Shader cache | machine | `ANYPS5_SHADER_CACHE_DIR` |
| Log | machine | `ANYPS5_LOG_FILE`; the launcher builds the file name, `{date}` isn't expanded |
| Run report | machine | always beside the `.exe`; moved into the logs folder after exit |

Save paths are `_sd\<save dir name>` with no title ID, and trophy files are named `<user id>_<label>.txt` with no title ID. So every game needs its own working directory and its own trophy folder: a shared one would mix games' data.

## Launching

Implemented in `src/core/Launch.cpp` and `src/app/Processes.cpp`.

1. Create missing target folders and `anyps5-input.ini`. The game stops if `ANYPS5_INPUT_CONFIG` names a file that doesn't exist; an empty file or one with only comments keeps the default bindings (`LoadInputMapping` in AnyPS5's `InputMapping.cpp`). The launcher writes a short comment header.
2. Move the profile's folders beside the exe. The converted exe makes its own folder the current directory at start (`SetCurrentDirectoryW` in the relinker's Windows entry stub), and AnyPS5 keeps these relative to it:
   - `profiles\<profile>\saves\<serial>\_sd`, `_sd_mem` → `<game>\_sd`, `_sd_mem`
   - `profiles\<profile>\saves\<serial>\_sd_backup`, `_sd_transaction` (and AnyPS5's short-lived `_sd_backup_tmp`, `_sd_backup_old`, `_sd_restore_tmp`, `_sd_restore_old`) → `<game>\...`, only those that are there (`SaveRunFolders`). They are listed in the session file all the same, so one the game makes during the run is moved back after it.
   - `profiles\<profile>\_trophy\<serial>` → `<game>\_trophy`
   - `games\<serial>\data`, `download0`, `temp0` → `<game>\data`, `download0`, `temp0`
   - an empty `<game>\devlog`; after the run its files are added to `logs\<serial>\devlog` (`collect` in the session file, `MergeTree`). The logs' `devlog` itself is never moved, so an editor, Explorer window or antivirus holding one of its files open can't stop the start (it did: Windows refuses to move a folder with an open file in it).
   `devlog` and `temp0` left beside the exe by an older launcher are first put in those places (`PutAwayRunFolders`; Remove install does the same): `devlog`'s files are added to the logs' one, `temp0` is moved only when nothing is there yet. The same for `_sd_backup` and the other save folders above, which launchers before the save manager left beside the exe: they go to the profile that plays (or removes the install) next, the best guess of whose they are, when it has none yet. So Remove install leaves the game's folder as it was.
   `anyps5-launcher-session.json` is written first and lists where each came from. A folder with files already at one of those places is never touched; the start is refused and names it. The moves, and the ones back after the run, happen in the background (`runStarter_`, `runFinisher_`), since they copy when the saves are on another drive than the game; `session_` is there the whole time, so everything that waits for a game waits for them too. **Stop** while they are being moved in puts them back without starting the game.
3. Start `<game>\<serial>.exe` in its own folder, with `CREATE_NO_WINDOW`, the environment variables above plus the title's `env` from `tools\titles.json`, the game settings' variables and the launch options (below), and inside a Job Object. The game counts as running while any process in the job is alive, so a title that restarts itself is still tracked, and Stop ends all of them. Output goes to the log through `ANYPS5_LOG_FILE`; `ANYPS5_ENTITLEMENTS` is set only when `games\<serial>\anyps5-entitlements.ini` exists or the game has add-ons installed (see "Add-ons"), because AnyPS5 stops the game when the variable names a file it can't read.
4. After exit, move the folders back to the profile (`FinishRun`), then move `anyps5-report.json` to the logs folder and read it for the list's status column. No report means the game crashed or was killed. If the launcher or the PC stopped during a game, the next scan finds the session file and moves the folders back. The end of a game is handled in `LauncherApp::Update`, which runs every loop, so also while the launcher is minimized.

Closing the launcher ends a running game, so it asks first (`DrawCloseConfirm`, the same question as for a running task). **End game and close** stops the game and closes once its saves are back in the profile and synced.

Safety rules:

- Install and Remove install are refused while a session file exists, so saves are never deleted or moved with the game.
- Reinstalling replaces the `.exe` and the relinker's other outputs; a `.zar` game's extracted files are extracted again.
- Install, conversions, profile switches and Settings are blocked while a game runs; one game runs at a time.
- A folder with files where a profile folder goes is never deleted: the launch is refused with a message naming it. An empty folder there is removed.

Never pass `--autorun` (it waits for Enter). Don't use `--windows-gui` for now: a console build with redirected output gives a per-game log.

## Game discovery

Implemented in `src/core/Scanner.cpp`.

A **folder** is a game when it holds `sce_sys/param.json` (or `param.sfo`) and `eboot.bin`. The scan doesn't descend into a game folder, doesn't follow symlinks, and skips excluded folders.

A **`.zar`** (any case) is opened with ZArchive and checked for `sce_sys/param.json` or `param.sfo`:

- at the archive root: **app0 at root**, usable directly as `app0.zar`;
- inside exactly one top-level folder: **nested folder**, listed but needs repacking or extraction before it can run;
- neither, or several candidates: reported as a problem.

A `.zar` without `eboot.bin` is listed with the executable marked missing. Only a few kilobytes are read per game, even from very large archives.

Metadata, matching AnyPS5's own parsers:

| Field | Source |
|---|---|
| Serial | `titleId`, accepted only as `[A-Z]{4}[0-9]{5}` (the `title_run.py` rule) |
| Name | `localizedParameters[<locale>].titleName`, trying the profile's locale, then `defaultLanguage`, then `en-US`, then the first entry with a name, then the serial |
| Version | `contentVersion` |
| Fallback | `param.sfo`: `TITLE_ID`, `TITLE`, `APP_VER` or `VERSION`; same header layout as `ParamSfoParser.cpp` |
| Icon | `sce_sys/icon0.png`, up to 8 MiB |

Any read or parse failure becomes a problem entry for that path and the scan continues. Entries with the same serial (a folder and a `.zar`, or two versions) are grouped, and the user picks which one to use.

**Scan cache** (`ScanOptions::cacheFolder`, `<library>/cache/scan/`). `scan.json` keeps what was read from each game by its path, with a fingerprint; icons are kept beside it as `icons/<hash of the path>.png`. A game whose entry JSON can't hold (text that isn't UTF-8) is left out and read again each time; `param.sfo` texts are made UTF-8 when read (`ReadableText`). The next scan still walks the folders and checks each game's `param.json`/`param.sfo` and `eboot.bin` are there, but reads nothing more when the fingerprint matches:

- a folder game: size and modification time of `sce_sys/param.json`, `param.sfo`, `icon0.png`, `changeinfo/changeinfo.xml`, `eboot.bin`, `eboot.elf` and `ampr_assets.index`, and of every file in `sce_module`, `sce_modules`, `prx`, `Media/Modules` and `Media/Plugins` and every `.prx`/`.sprx`/`.suprx` beside `eboot.bin` (a few stats and folder listings instead of opening files);
- a `.zar`: its size and modification time (opening the archive is the slow part).

The index records the launcher version (`cacheTag`) and the locale; a cache from another version is ignored, since its parsers may have read games differently. Each scan rewrites the index with only the games it found, and deletes icons nobody uses. Problems aren't cached, so a game that failed to read is tried again. A broken or missing index or icon just means reading those games again; the cache can be deleted at any time.

**Folder watching** (`src/core/FolderWatch.cpp`). After each scan the launcher watches the games folders: on Windows each root with everything under it (`ReadDirectoryChangesW`), on Linux each folder in `ScanResult::folders` (inotify watches one folder at a time): the roots and the folders between them and the games, and each game's own folder, `sce_sys`, module folders and set-up folder. Nothing runs in the background; `LauncherApp::WatchGameFolders` takes the changes about four times a second. `AffectsScan` drops changes the scan wouldn't see: inside a game, anything but `eboot.*`, `sce_sys`, `ampr_assets.index` and the module folders (so a game's data and the saves moved beside its exe while it runs don't count), and anything in the library or userdata folders. Once the rest have been still for two seconds (a game being copied in keeps changing), and no task, scan or game is running, a quiet scan starts; if it finds the same games (`SameScan`), the list, icons and selection stay as they are. A task rescans when it ends anyway, and changes made before a scan starts are dropped, since the scan sees them.

Open question: MinGW's `recursive_directory_iterator` may follow NTFS junctions without reporting them as symlinks. The exclusion list covers the launcher's own folders; check the behaviour on Windows.

## Executable check

Implemented in `src/core/Executable.cpp`.

| First bytes | Result |
|---|---|
| `7F 45 4C 46` with class 64-bit, little-endian, machine 62 | ELF, ready for the relinker |
| `7F 45 4C 46` otherwise | ELF, unsupported (with the reason) |
| `4F 15 3D 1D` or `54 14 F5 EE` | SELF |
| anything else | unknown (shows the first four bytes) |

An ELF can still be encrypted: some dumps carry a readable ELF header over segments that were never decrypted, and the relinker then fails with errors such as "Unterminated dynamic segment". `src/core/Encryption.cpp` applies `unwrap_self.py`'s test to the ELF's own load segments: a segment counts as encrypted when 64 KiB samples at its start, middle and end are all at or above 7.5 bits per byte, and the file is refused when every load segment looks encrypted, or when an executable load segment looks encrypted and the large ones that do (0x1000 bytes and up) hold more than half of the loaded bytes. Without an encrypted-looking executable segment, high-entropy bytes are taken for compressed data. The scan runs it on `eboot.bin` and `eboot.elf` (a few 64 KiB reads per segment) and the list shows "ELF, still encrypted" with the segments. Install runs it on every ELF it would relink (eboot, modules, extra executables) and refuses before moving anything. The decrypted eboot.bin and libc.prx of PPSA21567 measure 0 to 6.3 bits per byte per segment, well below the limit.

## Right-click conversions (implemented)

All three write next to the source, keep the source, run as a background job (one at a time) and rescan when they finish. The menu shows why an action is unavailable.

| Action | Available for | Result |
|---|---|---|
| Convert SELF to ELF | folder games whose `eboot.bin` or any module is a SELF | In place, with the originals kept in `<serial>-<version>.originals.zip` (from `param.json`, so folder names don't matter) in `<library>/originals/` (`src/core/Unwrap.cpp`, `src/core/ZipStore.cpp`). 1. Each SELF among `eboot.bin`, the files directly inside `sce_module`, `sce_modules`, `prx`, the title's `--module-dir` folders and the other folders that hold modules (`FindModuleDirectories`; beside `eboot.bin` only files named `.prx`, `.sprx` or `.suprx`), and the extra executables is unwrapped by the built-in port of `tools/unwrap_self.py` (see below) into `<name>.elf.tmp`; one that is refused (encrypted) is left alone and listed with the script's message. 2. The originals are added to the zip (stored, uncompressed; ZIP64 past 4 GiB) with an `MD5SUMS` list in `md5sum` format; the new zip is written as `.partial`, every new entry's MD5 is checked against the original's, and only then it replaces the old zip. 3. Each original is replaced by its ELF. `<name>.self` files from the launcher's earlier converter go into the zip the same way, and an `eboot.elf` beside a converted `eboot.bin` is deleted. A file already in the zip is refused until the originals are restored. |
| Restore original SELF files | folder games with their `<serial>-<version>.originals.zip` | Each entry is extracted to `<name>.restore.tmp` and checked against its CRC-32 and its MD5 in `MD5SUMS`; only when all match are the files replaced, then the zip is deleted. |
| Convert .zar to folder | `.zar` games | `<name>` beside `<name>.zar`; for a nested archive the top folder is dropped, so the result is a normal game folder |
| Convert folder to .zar | folder games | `<folder>.zar` beside the folder, with the game at the archive root; checked by reopening it (every folder present, every file's size) before the rename |

Pack and extract have progress and Cancel. They work in `<output>.partial` and remove it on failure or cancel. A leftover `.partial` from a crash is reported rather than deleted. The scanner ignores `*.partial`.

SELF to ELF for a `.zar` game isn't offered: convert it to a folder first.

## Built-in SELF unwrapper

The launcher has no runtime requirements, so it doesn't call Python. `src/core/SelfUnwrap.cpp` is a line-by-line port of `tools/unwrap_self.py` (AnyPS5 `b9cb12f`, 11 Dec 2026; `UnwrapSelfReference` in `src/core/SelfUnwrap.hpp` names the commit). Python semantics that matter are reproduced:

- unbounded integers (128-bit arithmetic);
- Python's non-negative `%`;
- slice clamping;
- the order of byte counts in the entropy sum, with the compensated float summation CPython 3.12+ uses, so the 7.5 bits-per-byte threshold is decided identically.

Python 3.11 and older sum entropy terms without compensation, which can differ in the last bit; that only matters for a segment at exactly 7.5.

Checked by `tools/compare_unwrap_self.py`. On 23 Nov 2026 it ran about 30,000 containers twice with different seeds, and every result matched under AddressSanitizer and UBSan: about 3,700 identical ELFs and 26,000 identical refusals. The inputs were the 33 distinct containers from AnyPS5's `test_unwrap_self.py` plus mutations of their records, ELF headers and program headers, encrypted-looking payloads and random containers. `tests/UnwrapGolden.hpp` pins three successful conversions and one refusal for the normal test run. On 11 Dec 2026, after porting `b9cb12f` (truncated trailing and unrecorded segments refused; compressed data beside plain code accepted), it ran 9,955 containers with no mismatch, and the golden outputs still match the script. Re-run the comparison whenever AnyPS5 changes the script.

## Finding AnyPS5

Implemented in `src/core/AnyPS5.cpp`. The AnyPS5 folder can be:

- **A clone with a full build** (`build\core\relinker\relinker.exe` and `build\core\libs\libs\*.prx`). The runtime is every `.prx` there plus `mimalloc.dll` and `mimalloc-redirect.dll` when present. The three MinGW DLLs come from `libs` if they're there, otherwise from the folder of the compiler recorded in `build\CMakeCache.txt`, as `windows_runtime()` in AnyPS5's `tools/package_release.py` does. A relinker-only build is reported as such.
- **An extracted release**: one `relinker.exe` or `relinker-<tag>.exe` at the top, and the release's `libs\` folder beside it (everything in it is used).

`tools\titles.json`, when present, gives per-title `relink` flags, `fixed_base`, `executables` and `env`, read the way `load_titles()` in `tools/title_run.py` reads them. `relinker --version` is run once per settings change; its revision is stored with each install.

## Installing a game (implemented)

`src/core/Install.cpp`. AnyPS5 fixes where things are: `/app0` is the `app0` folder beside the exe, the archive is `<that folder>.zar`, and the save folders are beside the exe. Without links, the game has to be beside its exe, so Install sets up the game's own folder:

1. **Folder game** `Games\Foo\`: `eboot.elf` (or `eboot.bin` itself), every module directly inside `sce_module`, `sce_modules`, `prx`, the title's `--module-dir` folders and the other folders that hold modules (`FindModuleDirectories`: up to four levels deep, and the game's own folder for `.prx`/`.sprx`/`.suprx` files beside `eboot.bin`, as PPSA03671 has), and every extra executable must be ELF; anything still SELF stops the install before anything moves, with the list of files (run Convert SELF to ELF). The launcher doesn't offer Install for such a folder (`NeedsSelfConversion`: `eboot.bin` SELF, even one that unwraps, or a SELF module): the main button on the details panel, the Home row and TV mode is Convert SELF to ELF, and ✕ / Enter / double-click convert. Then every top-level entry is renamed into `Games\Foo\app0\`, which is instant and copies nothing. A game with an `app0` entry of its own is refused.
   A game folder that is itself named `app0`, where the parent isn't the games folder, already has AnyPS5's layout: the parent becomes the set-up folder and nothing is moved (`keptApp0` in the manifest, so Remove install leaves the files in `app0`). Other files in the parent (the player's own, or `devlog` and `temp0` from an older launcher) stay where they are; an exe of the relinker's name that is already there stops the install. Only a second `app0` or `app0.zar` in the parent, or the parent being the games folder, makes `app0` itself the game's folder, with its files moved into `app0\app0` as for any folder. Names are matched in any letter case on Windows (`App0`), exactly elsewhere, as the file system does (`IsApp0Name`, `IsApp0ZarName`).
2. **.zar game** `Games\Foo.zar` (archive root = the game; a game inside a top folder must be converted to a folder first): `Games\Foo\` is created (refused if it exists), and only these are extracted into `app0\`: `eboot.bin` as `eboot.elf`, all of `sce_sys\`, the module files of the module folders and the extra executables, SELF files unwrapped on the way (an encrypted one stops the install and nothing is left behind). Then the `.zar` is moved, unchanged and still compressed, to `Games\Foo\app0.zar`. The game reads everything else from it.
   A `.zar` that is itself named `app0.zar` follows the same rule as an `app0` folder: its parent becomes the set-up folder and the `.zar` stays where it is (`keptApp0`), whatever else is in the parent. It is never moved into a folder named `app0`: when it can't stay (it's in the games folder itself, or an `app0` is beside it), the new folder is named after its serial, `Games\<serial>\app0.zar`.
3. **libs:** the exe loads AnyPS5's libraries from AnyPS5's own libs folder (`build\core\libs\libs` or the release's `libs\`) through `--rpath <absolute path>`. The relinker takes only ASCII there on Windows (`normalizeRunPath`), so a non-ASCII AnyPS5 path is refused. The runtime loads DLLs only from that folder, the exe's folder and System32 (`LoadLibraryExW` with `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS`), so with an AnyPS5 build the MinGW DLLs from the compiler's folder are copied into that libs folder once.
4. **Relink:** `relinker [--windows] [title flags] [--to-intel: on by default for Intel CPUs (from CPUID), set in Settings > Converting games] [--windows-fixed-base X] [--executable Y]... [--module-dir F]... --rpath <libs> app0\eboot.elf <game>\<serial>.exe`, with `--module-dir` for each module folder found that the title doesn't name, `--module-dir .` for modules beside `eboot.bin` (then `--exclude-sce-module` for every other ELF there, such as `eboot.bin` when `eboot.elf` is the input, since the relinker takes every ELF of a module folder; left out when an extra executable sits beside `eboot.bin`, which the relinker refuses), and `--skip-sce-module` when there are no module folders, run in the game's folder. The relinker writes each module's `<name>.guest.prx` beside it in `app0\`. New top-level files after the run are recorded as its outputs. Output goes to `logs\<serial>\install.log`. A non-zero exit fails the install with the log's first `FAIL:` line; the folder stays set up, not installed, and Install can be run again.
5. **Manifest** `anyps5-launcher-install.json`: format, original name, whether relinking finished, content version, AnyPS5 folder and layout, relinker revision, arguments, outputs, module counts, and `amprPack` (the files packed for ampr_emu were put back).

**Dumps repacked for ampr_emu** (`src/core/AmprPack.cpp`). [ampr_emu](https://github.com/drakmor/ampr_emu)'s packer can move a game's asset files into `ampr_assets-NNN.pak` volumes listed by `ampr_assets.index` in `app0`, and the originals are usually deleted. AnyPS5 doesn't read those packs, so the game misses files, and a Unity game stops at start-up (the AnyPS5 guide's "Dumps repacked for ampr_emu"). The guide's fix is ampr_emu's `tools/ampr_pack.py unpack`; the launcher runs no Python, so it reads the format itself, written from ampr_emu's `docs/ASSET_PACKS.md` (no code taken from it): the AMPRPAK4 index (header, file, chunk and pack records, string table, CRC-32 of the header and of the rest) and AMPRDAT3 volumes (a 64-byte header with pack id, build id and payload range), whose chunks are raw LZ4 blocks or stored bytes of the file's block size (16 KiB to 1 MiB, the last one shorter). The scan reads only the index's header and file records and shows the count and size of the packed files on the game ("Repacked for ampr_emu: ..."). Install (step 1, both formats) then checks the whole index and every volume's header, and writes each packed file that isn't in the game into `app0\`, as its own step with progress ("putting back the files packed for ampr_emu"): neighbouring chunks are read together, LZ4 is decoded by the launcher's own decoder (`DecodeLz4Block`), and each decoded chunk is checked against `ampr_assets.index.crc` when that file is there and belongs to the index (it is optional, and `ampr_pack.py unpack` refuses to work without it). A file is written as `<name>.ampr-partial` and renamed when complete; on any failure the files and folders written so far are deleted and the install fails as any other. Files that are there already are kept as they are, and the packs and index are never changed. For a folder game the files become part of the game and stay after Remove install; for a `.zar` game they are extracted files beside `app0.zar`, deleted by Remove install and written again by Reinstall.

**Remove install** undoes it: the exe and outputs are deleted; a folder game's `.guest.prx` files are deleted and its files renamed back out of `app0\`; a `.zar` is moved back to its old name and the extracted files are deleted. Files the launcher didn't make are left and listed.

**Packages** (`src/core/PkgInstall.cpp`). `InspectPackage` tells the platform, whether it can be opened, and what it holds; `InstallPackage` writes it as a folder or a `.zar`, with the metadata the game image doesn't have itself under `sce_sys`. PS4 packages are opened with the zero passcode's or the known fake keys. PS5 ones (`src/core/Ps5Pkg.cpp`, ported from SharpEmu's GPL-2.0-or-later readers) have an outer file system that is plain (its seed is `PPRPLAIN-NOAUTH!`) or encrypted with the key of the publishing tools' default passcode, all zeros (the key derivation of PS4 packages with SHA3-256; AES-XTS with each 64 KiB block as a sector, whose number has the header's value at 0x68 added for every block that isn't the game image's own). That part isn't from SharpEmu, which refuses those: it was worked out from three add-on packages with one block of game image each, so the numbering of the block lists of a larger one is an assumption. A retail package, or one with a passcode of its own, is refused. Their game image is stored in blocks of up to 256 KiB, whose places and kinds are in `naps_pkg_layout.dat`; `src/core/Kraken.cpp` unpacks the compressed ones. Its code is the launcher's own, as SharpEmu's decoder is GPL-3.0, which doesn't fit this licence; it was compared with ooz's output while it was made. Every array and bit stream must end exactly where its size says and every block must fill exactly, so damaged data is an error. One form (long lengths in a part of their own) hasn't been seen in a package: the decoder's reading of it is an assumption, with an error of its own. A `param.json` without `applicationCategoryType` is an add-on's; a game's image without `eboot.bin` isn't a whole game. The tests make their own packages and compressed blocks (`tests/Ps5PkgFixture.hpp`, `tests/KrakenFixture.hpp`).

**Add-ons** (DLC, `src/core/Dlc.cpp`). A fake package of one (a PS4 `param.sfo` with the CATEGORY `ac`, or a PS5 `param.json` without `applicationCategoryType`) is installed for the set-up game with its title ID: its files go into the first free `<game>\addcont0`, `addcont1`, ... beside `app0`, and `anyps5-launcher-dlc.json` there lists each one's folder, entitlement label (the last part of its content ID), content ID, title and version. AnyPS5 looks for an add-on's files in that very place (`sceAppContentAddcontMount`), so nothing is moved for a run, however large the add-on is. An `addcont` folder that isn't in the list is the player's and is never touched; installing the same label again replaces it once the new one is complete. When the old folder can't be deleted then (a file in it is in use), the list keeps its name under `leftovers`, and the next install or removal of an add-on deletes it. An add-on without a game image or with an empty one (it only unlocks what the game has) gets its `sce_sys` alone. Unless `settings.keepDlcPackages` is off (the checkbox in the install window), `KeepDlcPackage` then copies the package to `<userdata>/dlc-packages/<serial>/<content ID>.pkg`: written as `.partial`, read back and compared by SHA-256, then put in place of an older copy. It is in userdata because the library can be deleted at any time. When that fails or is cancelled, the add-on stays installed and the result says so. The DLC window lists the kept packages of add-ons that aren't installed (`ListKeptDlc`), each with an Install button that opens the package like a picked one.
At each start `PrepareRun` writes `games\<serial>\anyps5-entitlements.run.ini` for `ANYPS5_ENTITLEMENTS`: the lines of the player's own `anyps5-entitlements.ini` (there, or beside the exe), then `LABEL=/addcontN` for each installed add-on. AnyPS5 gives a line without a folder `/addcont<its place in the file>`, so those lines get that folder written out, or one that doesn't exist when an installed add-on has it. A line that gives an installed add-on's label a folder is used only while that folder is there and isn't another add-on's. The player's file is never changed. Remove install keeps the add-ons, and setting up a folder game again leaves them beside `app0`.

The list shows "Reinstall" with a reason when the game's content version changed, when AnyPS5's relinker revision differs from the one that converted it, or when the game was repacked for ampr_emu and was installed without its packed files being put back (before the launcher did that).

Not done yet: an "extract fully" switch for `.zar` games. Pinning a game to an AnyPS5 version is done (see "Version pins" under "Around the launcher").

Some games won't run from an archive: listing a folder that exists both on disk and in the archive is still unsupported. Each game gets an "extract fully" switch, and the list remembers which mode last worked. AnyPS5's `fix/libc-app0-zar-reads` branch extends archive reads to `fopen`, `access`, APR and `sceNgs2ParseWaveformFile`.

## Folder ↔ `.zar` conversion

The archive's root is always the game's `app0`, so a packed game is both a storage format and directly usable as `app0.zar`.

Packing:

- Walk the folder in sorted order: `MakeDir` for every folder, `StartNewFile` plus `AppendData` in chunks, then `Finalize`.
- Write `<name>.zar.partial` beside the folder and rename it once finished.
- Refuse case-only name collisions, links inside the dump, and non-ASCII names (until the runtime's matching is checked). ZArchive compares names case-insensitively for a–z only.
- Verify by reopening: quick (tree and sizes) or full (SHA-256 of every file). The reader doesn't verify the stored hash by itself.
- Keep the source folder unless the user deletes it after a full verify.

Extracting:

- Walk with `GetDirEntryCount` and `GetDirEntry`, read in chunks with `ReadFromFile`, write into `<name>.partial\`, then rename.
- Reject `..`, `:`, absolute paths, reserved names (`CON`, `NUL`, `AUX`, `COM1`…) and names ending in a dot or space.
- Offer "remove the top folder" for nested archives.
- A short read means the archive is damaged: stop and delete the partial output.

Both:

- Run as background jobs with progress and cancel; one job per drive.
- Check free space first.
- The writer compresses at a fixed zstd level 6 on one thread, so packing is the slow part.
- `ZarWriter` (`src/core/ZarWriter.cpp`) writes the archives instead of `ZArchiveWriter`, which compresses on one thread: the same file byte for byte (a test compares them; zstd level 6, 64 KiB blocks), with 1 MiB batches compressed on all CPU cores but one (at most 16) and hashed and written in order by one more thread. At most two batches a core, and two more, wait in memory.

ZArchive's `LookUp` ignores its "files only / folders only" flags; `src/core/Package.cpp` checks the node type itself.

## Trophies (implemented)

`src/core/Trophies.cpp`; "Trophies" in the details panel and its window.

The list comes straight from the game files, folder or `.zar`: every `sce_sys/trophy2/trophyNN.ucp` (NN is the service label; `00` may be missing). What was earned comes from the profile: `profiles\<profile>\_trophy\<serial>\<user id>_<label>.txt` (`<id> <tick>` per line) and `.stats.txt` (`<stat id> <value>`, progress of progressive trophies). While the game runs those files sit beside its exe (Play moves `_trophy` in), and the launcher reads them there. They are re-read when a run ends and whenever the window opens. The format is AnyPS5's own (`core/libs/prx/libSceNpTrophy2/src/TrophyStore.cpp`), the same one the AnyPS5-ARM launcher reads.

`.ucp` container: everything big-endian.

| Offset | Field |
|---|---|
| `0x00` | magic `0xB228C60A` |
| `0x04` | version `1` |
| `0x08` | total size |
| `0x10` | number of files |
| `0x14` | file-table offset |

Each file entry is `0x40` bytes from `table + 0x20`: a 32-byte name, then an 8-byte offset and an 8-byte length.

Files inside:

- **`tropconf.json`**: `defaultLanguage` and `trophies[]`, each with `id` (number or `"0007"`), `grade` (`P`, `G`, `S` or `B`), `hidden` and `unlockCondition` (`progressive`, `udsStatId`, `targetValue`).
- **`tropmeta_<locale>.json`**: `metadata.titleMetadata.name` and `trophyMetadata[]` with `name` and `detail`.
- **`tropNNNN.png`**: one icon per trophy; `icon0*.png` for the set.

Text language: the profile's console language mapped as AnyPS5 maps it (0 `ja-JP`, 1 `en-US`, 2 `fr-FR`, ... 30 `uk-UA`), then `en-US`, `en-GB`, `defaultLanguage`.

- Unlock ticks are microseconds since 0001-01-01 UTC; subtract `62135596800000000` to get Unix microseconds. The earliest unlock of a trophy among all user files counts.
- The percentage is weighted as on the console and in AnyPS5: gold 90, silver 30, bronze 15; the platinum doesn't count.
- Locked hidden trophies show "Hidden trophy" unless "Show hidden trophies" is ticked.
- A collection (several trophy packages that each have trophies, such as a PS4 collection's `trophy01`..`trophy03.trp`) keeps each package's game in `TrophySet::games` (label, title, icon). The Trophies window then lists those games down its left side (icon in its own shape, a PS4 set's being 320x176, name, earned/total and percentage, `DrawTrophyGames`), and the bar, grade counts and list beside them are the chosen game's only (`Count(label)`, `Percent(label)`). The home card, details panel and overlay count the whole collection. A game with one package has no `games` and looks as before.
- The launcher never writes the unlock files: AnyPS5 stops a game on a damaged line.

**While playing** (Settings → "Trophies while playing", on by default): the launcher polls the running game's `_trophy` folder twice a second. That file is AnyPS5's documented record (`docs/user/USAGE.md`, "unlock is stored in `_trophy/<user id>_<service label>.txt`"), written at the moment of the unlock. Each unlock that wasn't there when the game started gets a card: a small borderless, always-on-top window that can't take focus (`SDL_WINDOW_NOT_FOCUSABLE`, shown without activation), shown at the top centre of the game's largest window by default (found through the job object on Windows; the primary display otherwise) for six seconds, with the trophy's icon, grade cup, name and description, and an optional sound made in code (`src/core/TrophyChime.cpp`), which starts when its card does. Settings chooses the corner or edge (`trophyPosition`: top or bottom, left, centre or right), how it comes and goes (`trophyAnimation`: slide, fade or none) and its look and sound (`trophyStyle`). `classic`, the default, is the plain card, which looks the same for every trophy, with a short chime for each grade: two notes for bronze, three for silver, four for gold, a run into a chord for platinum. `glint` lights the card's edge in the grade's colour, sends a gleam across it (two from gold up) and rings 2, 3, 5 or 8 climbing bells; platinum's light keeps circling. `medal` drops a spinning medal (one turn for bronze, four for platinum) that lands after half a second (`MedalLands`, shared with the sound) and rolls the card out, with a clunk, a ring, a bouncing ring or a gong; it has its own way in, so `trophyAnimation` only sets how it leaves. Both are functions of the time since the card came, drawn with ImGui shapes and one soft spot texture for the glows. They draw around the card, so their window is larger than the card on the sides away from the screen's edge; where the window can't be see-through, it stays the card's size and only what fits on the card is drawn. The mouse goes through the window (`win::LetMouseThrough`; an empty input shape on Linux). Several unlocks queue; pressing the sample button again replaces the sample instead, with the next grade. The card has its own SDL renderer and ImGui context. It shows over windowed and borderless full-screen games (AnyPS5's full screen is `SDL_WINDOW_FULLSCREEN_DESKTOP`).

**In-game overlay** (`src/app/GameOverlayView.cpp`, `src/app/OverlayWindow.hpp`; `settings.gameOverlay`, on by default, Settings > While playing). While a game runs the launcher asks SDL for the pads' presses even when another window is in front (`SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS`), so the PS or Guide button, or Back and Start (Share and Options) together, reach `OverlayEvent`; on Windows Shift+F1 is also registered (`RegisterHotKey`, seen through `SDL_SetWindowsMessageHook`) for keyboard players. The stick and touchpad motion events are switched off meanwhile (their state is still read), and `QuietEvent` keeps the remaining pad events from waking or redrawing the launcher's window, which also stops reading the pads (`ImGui_ImplSDL3_GamepadMode_Manual`) while it isn't in front. The overlay is a borderless, always-on-top window over the game's window (the trophy card's way of finding it; the primary display otherwise), see-through where the system allows (else dark at 92% opacity), with its own renderer and ImGui context, drawn from `Tick()`. Unlike the trophy card it takes the focus (`SDL_HINT_FORCE_RAISEWINDOW`), so the game, which reads pads only while it is in front, doesn't act on the presses meant for the overlay. It is laid out for 720 points of height, scaled to the game's window: the game's name, this session's and the total play time, the clock, and five cards: Trophies (the running game's list with the records read when it opens: earned, progress, hidden ones as "Hidden trophy"), Screenshot, Controllers, Play time (shown only; focus skips it) and Quit game ("Quit ...?", Cancel chosen first; `GameSession::Stop`). Screenshot closes the overlay, gives the game the focus back (`GameSession::Focus`, `FocusJobWindow`) and, 350 ms later, presses the profile's Screenshot key (`EffectiveBindings`, F12 by default) with `SendInput` by its scan code; on Linux the card says which key to press. Its own focus handling (arrows, d-pad, left stick; Enter or ✕, Esc or ○; the mouse) leaves ImGui's navigation off. Clicking another window, Alt+F4, the button again or the game ending closes it. The pad marks in the hints are TV mode's (`PadGlyphs.hpp`).

**PS4 games** keep their list in `sce_sys/trophy/trophyNN.trp` (`ReadTrp`, `ParsePs4TrophyXml`): PNG icons and encrypted XML (`.ESFM`). The XML's key comes from the user's own PS4 trophy key (`ps4TrophyKey`, 32 hex digits, Settings > Games); the launcher doesn't include one. The file key also needs the package's NP communication ID from `sce_sys/npbind.dat`; it lists one a package, but not by service label (a collection's `trophy01`..`trophy03.trp`, with no `trophy00`, has its IDs at 0..2), so each one is tried, the label's place first, and the one whose XML reads is used. Without the key the list shows only how many trophies there are. What a PS4 game earned is in a different file: AnyPS5's `libSceNpTrophy` writes `_trophy/trophyNN.<user id>` (NN is the service label), one trophy id a line and no unlock time. `ReadTrophyRecords` reads it beside the PS5 records, so the PS4 list and the cards while playing see those unlocks too; the file's last write stands in for the unlock time, so every trophy in it shows the date of the latest unlock.

## Artwork

The selected game's `sce_sys/pic0.png` is read, decoded and halved down to the screen's width in the background (`DecodePicture`), and drawn faded behind the top of the details panel and behind the Home view. The ones shown last are kept, up to 64 MiB of them; an older one is read again when its game is selected.

**Home view music** (`src/app/HomeMusic.cpp`, `src/core/Atrac9.cpp`). On the Home view only (TV mode included), the selected game's `sce_sys/snd0.at9` plays as on the console. The file is RIFF WAVE, `WAVE_FORMAT_EXTENSIBLE` with the ATRAC9 subformat GUID; the codec configuration is the 4 bytes at `fmt` +0x2C, `fact` gives the length and (at +0x08) the encoder delay that is dropped, and a `smpl` loop (+0x2C start, +0x30 inclusive end) is the part that repeats (else the whole track). LibAtrac9 decodes it to 16-bit PCM in a background thread (at most 5 minutes kept), 600 ms after the selection stops moving, so scrolling past games decodes nothing. An SDL audio stream plays it with a gain that fades over 0.6 s, kept 2 s ahead by `Tick`. It plays only while the view is Home (or TV mode, which shows the Home row), the window has focus and isn't minimized, and no game is starting or running; `settings.homeMusicVolume` (0-100, default 50, 0 off) sets the gain; Settings shows it with `VolumeSlider` (a speaker that mutes and unmutes, a slim accent track and knob, the wheel, arrow keys and d-pad). A game without the file, or one that fails to decode, stays silent and isn't tried again until another game is selected.

## Controls (implemented)

`src/core/InputMapping.cpp`; "Controls" in the details panel and in Settings.

AnyPS5 reads `anyps5-input.ini` (`ANYPS5_INPUT_CONFIG`, the profile's `input\anyps5-input.ini`) and then `anyps5-input.<serial>.ini` beside it for that title only (upstream `docs/user/INPUT_MAPPING.md`, "Per-game profiles"). "Controls" in a game's details edits only that game's file; the profile's file (keys for every game) is edited from Settings → Controls → "Controls for all games", drawn over Settings.

- Each action lists its keys as they apply (built-in, from the profile, or from the game file). **Set** waits for one key, mouse button or wheel turn and replaces the action's keys; **Add** adds another; a key chip removes that key; **Reset** drops the file's line so the level below applies. A key given to one action leaves any other action that has more keys than that one. Emulator hotkeys (full screen, screenshot, ...) take keyboard keys only, as AnyPS5 requires.
- Keys are written as SDL scancode names (`KEY:Left Shift`), which AnyPS5 reads with `SDL_GetScancodeFromName`; mouse as `MOUSE:Left|Middle|Right|X1|X2`, wheel as `WHEEL:Up|Down|Left|Right`.
- A key that two actions share is shown in amber with the other action named.
- **Sticks and mouse**: dead zones, mouse-as-stick tuning, slow-stick tilt and key ramps (AnyPS5's `Setting = value` lines), each inherited until changed.
- Lines the window doesn't edit (`SDLButton:` swaps, `ToggleActions`, comments) are kept as written. A game file left with nothing in it is deleted.
- AnyPS5 has no way to leave an action without a key, so the last key of an action can't be removed; Reset brings back the one below.

## AnyPS5 versions (implemented)

`src/core/Versions.cpp`, `src/core/Http.cpp`; the window is "AnyPS5 versions", opened from the status bar's AnyPS5 menu (**Manage versions...**); the same menu lists the installed versions, the one in use ticked, and choosing another uses it as **Use** does (`SelectVersion`).

A version is a relinker **and** the runtime libraries of the same release: a relinker and a runtime from different releases aren't guaranteed to fit each other, so the two always travel together. Every version is a folder that `ProbeAnyPS5` accepts:

- **Downloaded:** `<launcher>\anyps5\<owner>\<repo>\<tag>\` holding `relinker-<tag>.exe`, `libs\` and, when the tag has one, `tools\titles.json`.
- **Local:** a folder of the user's, added by picking a relinker or a folder: an AnyPS5 clone with a build (`build\core\relinker\relinker.exe` is mapped to the clone), or a release extracted by hand with `libs\` beside the relinker. A fork you build yourself is added this way. Local folders are never deleted, only forgotten.

The list is `<launcher>\anyps5\versions.json` (downloaded folders stored relative to it, so the launcher folder can move) together with the custom repositories. The chosen one is `anyps5Version` in the settings file; `anyps5Folder` keeps its folder, and a folder set by hand or by an older launcher is adopted as a local version at start. Folders are compared as paths (separators, `.` parts and a trailing slash don't count, nor letter case on Windows), so a folder is listed once: a downloaded release wins over a local version of the same folder, which hands it its pins. Launchers up to 0.2.5 compared the text, so a release downloaded and chosen showed up a second time as a local version after a restart; those pairs are merged at start. A `versions.json` that is there but can't be read (another program holds it) is reported and never written over until the launcher restarts (`VersionStore::unread`).

Releases come from `GET https://api.github.com/repos/<owner>/<repo>/releases?per_page=30` (`src/core/Http.cpp`: WinHTTP on Windows; on Linux the `curl` program, whose output, headers and error message are read through pipes, so progress, Cancel and errors work the same). Drafts are dropped. A release is offered when it has the two files AnyPS5's release workflow (`tools/package_release.py`) publishes for this system: `relinker-<tag>.exe` and `prx-windows-<tag>.zip` (Linux: `relinker-<tag>` and `prx-linux-<tag>.tar.gz`). "Latest" is the newest by publish date that isn't a pre-release. A fork works the same way when it publishes releases; one without releases is built and added as local.

Download:

1. Both files go into `<tag>.partial\`; each is checked against the size and, when GitHub lists one, the `sha256` digest of the release asset.
2. The runtime archive is unpacked with the system's `tar` (`%SystemRoot%\System32\tar.exe`, part of Windows 10 1803 and later, which reads `.zip`), so no unzip library is needed. The archive holds `libs\…`.
3. `tools/titles.json` of the tag is fetched from `raw.githubusercontent.com` when present (per-title relink flags); without it titles relink with defaults.
4. The folder must pass `ProbeAnyPS5`, then `<tag>.partial` is renamed to `<tag>`. A failed or cancelled download leaves nothing behind.

At start, when no usable version is chosen, the launcher asks whether to download the latest official release, or to open the versions window. Selecting another version re-reads it (`relinker --version`, `titles.json`); games relinked with a different revision show "Reinstall" with the reason.

New releases: at start (with `checkUpdates`, and on Check for updates in Settings > Launcher) the launcher reads the releases of the repository the version in use came from (the official one for a local version or none). When the newest usable release that isn't a prerelease is not downloaded yet, a green "AnyPS5 v… is out" chip shows on the right of the status bar, left of the launcher's own update chip. Nothing is downloaded by itself: clicking the chip downloads and selects it (so games converted with another version show "Reinstall"). It can't be clicked while a game runs or another task is busy, and while its download runs it is dimmed. Errors are silent; the chip just doesn't show.

Not done: release lists beyond the first 30. Per-game pinning and the launcher's own updates are done (see "Around the launcher"). Anonymous GitHub API use is limited to 60 requests an hour per IP; the error says so when it's hit.

## Store info (implemented)

`src/core/PatchInfo.cpp`, `src/core/Metadata.cpp`; the "Store" and "What's new" parts of the details panel.

From the game itself: the content ID (`param.json` `contentId`, `param.sfo` `CONTENT_ID`), whose prefix gives the region (EP Europe, UP USA, JP Japan, HP Asia, KP Korea), and `sce_sys/changeinfo/changeinfo.xml` (`<changes app_ver="...">`), read by the scanner from folders and `.zar` alike. The note matching the game's version is shown, the rest folded.

From PROSPEROPatches.com for PS5 titles, or ORBISPatches.com for PS4 titles (where each update also carries its notes), for the selected game only and only when "Look up game updates online" is on (default):

1. `GET https://prosperopatches.com/<titleId>`: the page gives publisher, region, content ID and a per-title key (`#dynpatch data-key`). A 404 means the site doesn't list the title.
2. `POST https://prosperopatches.com/api/internal/loadpatches` with `{"titleid":..,"key":..}`: the update list (`content_ver`, `filesize`, `required_firmware`, `import_date`, `is_latest`).

This is the site's own internal endpoint, not a published API, so it may change; parsing failures only show "Can't look up updates". Answers (found or not) are cached per title for 24 hours in `<library>/cache/prosperopatches/<titleId>.json`; **Refresh** asks again. Changelogs on the site need a Cloudflare Turnstile check, so the launcher does not fetch them and links to the page instead.

## Game settings, saves, reports (implemented)

- **Game settings** (`src/core/GameSettings.cpp`): `<profile>/settings/<serial>.json`. Only values that differ from AnyPS5's defaults become environment variables at Play, after the title's own: `ANYPS5_FULLSCREEN`, `ANYPS5_DISPLAY_INDEX`, `APS5_OUTPUT_RESOLUTION`, `ANYPS5_PRESENT_MODE`, `ANYPS5_FPS_LIMIT`, `ANYPS5_UPSCALE`/`ANYPS5_FSR_SHARPNESS`, `ANYPS5_ASPECT`, `ANYPS5_GPU`, `ANYPS5_OVERLAY`/`ANYPS5_OVERLAY_POS`, `ANYPS5_LANGUAGE` (instead of the profile's), `ANYPS5_VOLUME`, `ANYPS5_MUTE_ON_FOCUS_LOSS`, `ANYPS5_RUMBLE`, `ANYPS5_NO_SHADER_CACHE` (upstream `docs/user/USAGE.md`). A value AnyPS5 would refuse at start is dropped when read. Export writes `{format: "anyps5-launcher-game", settings, controls}`; import fills the window and writes the game's `anyps5-input.<serial>.ini`. The graphics card isn't exported and an import keeps the one chosen here: AnyPS5 doesn't start on a PC without that card.
- **This PC** (`PcSettings` in `src/core/GameSettings.hpp`, in the launcher's settings file; Settings > While playing): `ANYPS5_GPU`, `ANYPS5_AUDIO_IN_DEVICE`, `ANYPS5_PAD_IDENTIFY`, `ANYPS5_DATE_FORMAT` and `ANYPS5_TIME_FORMAT` for every game (`RunSettingsEnvironment` puts them before the game's own). Date and time are passed as `auto` (the system's) unless chosen, since AnyPS5's own default is day/month/year and 24 hours. A game's `graphicsCard` is empty (as every game), `auto` (the card AnyPS5 picks, also when `titles.json` names one) or a name. The names come from the PC itself (`src/app/Devices.cpp`): the cards from Vulkan on a background thread, loading `vulkan-1.dll`/`libvulkan.so.1` when the page is open, the microphones from SDL; a microphone name found twice isn't offered, as AnyPS5 refuses it. A chosen device that isn't there stays chosen and is marked "not found now". Reports show that a microphone is set, not its name.
- **Launch options** (`src/core/LaunchOptions.cpp`, `AddLaunchOptions` in `Launch.cpp`): for AnyPS5 options the launcher has no control for, and arguments a game reads. Settings > While playing holds the ones for every game (`launchArguments`, `launchVariables` in the settings file), Game settings each game's own (`arguments`, `variables` in `<serial>.json`, so Export/Import carries them). The arguments line is split at spaces, `"..."` or `'...'` keeping spaces (no other escapes, so Windows paths keep their backslashes), and passed after the exe's name: every game's first, then the game's own. AnyPS5 reads a few itself (`--aps5-report=off`) and leaves them in the game's argv. Variables are `[{name, value}]`, set after the title's `env` and the game settings, every game's first, so a name set twice keeps the game's value. Names are letters, digits and `_`; `ANYPS5_INPUT_CONFIG`, `ANYPS5_SCREENSHOTS`, `ANYPS5_LOG_FILE`, `ANYPS5_SHADER_CACHE_DIR` and `ANYPS5_ENTITLEMENTS` (any case) stay the launcher's, since it relies on them for the log and the folders it moves; Save refuses those, a bad name, a name given twice or a value without a name, and anything like that in a file is dropped when read. **Play with options...** (the game's menu) starts once with an arguments line filled with what the game would get now; it replaces both saved lines for that start only, and the variables are used as saved. Make a report and Report on GitHub list both.
- **Save backups** (`src/core/SaveBackup.cpp`): `<userdata>/backups/<profile>/<serial>/<stamp>.zip` with `_sd/`, `_sd_mem/`, `_sd_backup/`, `_trophy/` entries, read back before it's kept. Restore unpacks into `<serial>.restoring` (CRC-checked, unsafe names refused), backs up the current state, then swaps the four folders (one the backup lacks is removed: zips made before `_sd_backup` was kept have none). Not while a game runs.
- **Saves window** (`src/core/SaveSlots.cpp`, `src/app/SavesView.cpp`; the home view's Saves card, the details panel's Saves tile, **Saves...** in the game menu, or **Open** in Settings > Saves). `ListSaveSlots` lists the profile's saves of a game one by one: each folder in `_sd` (its files, `<name>.param`, `<name>.blocks` and the game's own backup `_sd_backup/<name>`), and each memory save `_sd_mem/u<user>/slot<n>.bin` (with its `.param` and `.journal`). The `.param` is AnyPS5's `SaveDataParam` (title\[128\], sub_title\[128\], detail\[1024\], user_param, padding, int64 mtime, reserved\[32\]: 1328 bytes), which gives the name, line and time shown; without one, the folder name and the newest file's time. `sce_sys/icon0.png` in the save is its picture, drawn in a 16:9 box (PS4 and PS5 save pictures are 228x128) with its own shape kept. **Copy to** puts a save in another profile (its save of the same name zipped into that profile's backups first; files copied to `<serial>.restoring` and MD5-checked before anything is replaced). **Export** writes one save to a zip of its own: the files under the names above plus `anyps5-save.json` (`titleId`, `kind`, `name`, `title`), read back before it's kept. **Import** takes such a zip for the same title ID only, refuses any entry that isn't part of the save it names, unpacks and CRC-checks everything, zips the current saves first when it replaces one, then puts it in place. **Delete** zips all of the game's saves and trophies first (`BackUpSaves`), so a delete is undone by restoring that backup from the window's Backups tab, which lists the backups with Restore. Every change runs as a job and waits while a game runs. Settings > Saves lists every game the profile has saves of (`ListSavedGames`: count, size, last save, number of backups; trophies alone don't count), newest first, each opening its window over Settings.
- **Diagnosis** (`src/core/Diagnosis.cpp`): the run report's `stop.kind` (`missing-function` with the first `missing.functions` entry, unsupported shader or format, engine error), then the log's end: `dependency module not found`, `VK_ERROR_OUT_OF_DEVICE_MEMORY`, `VK_ERROR_DEVICE_LOST`, out of memory, `FATAL: unhandled exception 0x…` (named; `nvgpucomp64.dll` adds the driver hint from USAGE.md), then the exit code (NTSTATUS codes named). A clean report wins over log lines. After a scan every game's newest log is read again in the background (`UpdateLastRuns`); what was known stays shown until then.
- **Report**: `<library>/reports/<serial>-<time>.txt` with the system, versions, install arguments, settings, controllers, the diagnosis, the run report, both input files and the last 96 KiB of the log, through `RedactPersonal` (home folder, user and host names), like upstream's `tools/bug_report.py`.
- **Originals** zips of Convert SELF to ELF go to `<library>/originals/`; zips earlier launchers left beside game folders are not looked at (move them there by hand to restore from them).
- **Storage** (`src/core/Storage.cpp`, `src/app/StorageView.cpp`; Settings > Storage): `MeasureStorage` adds up, on a background thread and without following links inside them, each game's folder or `.zar` (once set up, its whole folder, with the converted game; the saves and logs moved in for a run count as saves and logs), its originals zips, `dlc-packages/<serial>`, `shader-cache/<serial>`, `logs/<serial>`, and its saves (every profile's `saves`, `_trophy` and `screenshots`, `backups` and `games/<serial>`). Title IDs with files but no game in the library get a line of their own. It measures when the page opens and after each job. `FreeStorage` deletes for good what was ticked, only for a valid title ID: the shader cache, the logs, the originals zips, or the kept DLC packages; the folder fingerprints in `originals/<serial>/` stay. Not while a game runs.
- **Not done: Add update.** Upstream AnyPS5 runs `/app0` only and has no way to read an update dump in place of the game's files (AnyPS5-ARM's engine does). Merging an update into the game would rewrite the dump, and a `.zar` can't be changed without unpacking it, so this waits for upstream support.

## Around the launcher (implemented)

- **Version pins** (`versions.json` `pins`: title ID → version id). Install, Play's per-title flags, the Reinstall check and reports use the pinned version (read once with `LoadAnyPS5`); removing a version drops its pins. **Reinstall all** queues every installed game whose `relinkerVersion` differs from its version's, and installs them one per job.
- **DLC window** (`src/app/DlcView.cpp`; the home view's DLC card, the details panel's DLC tile, or **DLC...** in the game menu). `ListDlc` reads each installed add-on's size, picture (`addcontN/sce_sys/icon0.png`) and whether it has files besides `sce_sys` in the background, again after every task. **Remove** deletes the add-on's folder, then takes it off `anyps5-launcher-dlc.json`, so one that couldn't be deleted whole stays listed. **Install DLC** picks a package for the same dialog as the top bar's box button, drawn over the window; the window's game is preferred when several have the package's title ID. The card's count is `GameEntry::dlc`, read at every scan and not cached; `AffectsScan` lets the list and the `addcont` folders cause a scan.
- **Save sync** (`src/core/SaveSync.cpp`): `<sync folder>/<profile>/<serial>/_sd|_sd_mem|_sd_backup|_trophy` (the folders of `SaveRoots`). After each sync the launcher notes both sides' files, sizes and times in `<userdata>/profiles/<profile>/sync/<serial>.json`; the side that differs from that note wins, so a save deleted here stays deleted (`RememberSync` makes the note before **Delete** in the Saves window when there is none yet). Push also leaves the list of what it wrote in the sync folder (`anyps5-sync.json`): changes there, deletions included, are taken only when the folder matches it, so a cloud that is still downloading doesn't look like deleted saves. When both sides changed, that list doesn't match, or there is no note yet, the side whose newest file is newer (by more than 2 s, for FAT and network shares) wins. A profile with no save folders of the game at all takes what the sync folder has. A folder that can't be read stops the sync. Pull runs as a job before Play, after saves a crashed run left beside the exe are moved back (`PutSavesBack`, in the same job); push after the run. What is replaced is zipped first: the local saves as `<stamp>-before-sync.zip`, the folder's as `<stamp>-sync-folder.zip`, both in the profile's save backups; the newest 10 of these two kinds are kept for each game (`PruneSyncBackups`, run by the push or pull that made one), other backups are never deleted. Copies keep file times and go through `<folder>.partial`.
- **Links** (`src/core/LaunchLinks.cpp`): `anyps5://play/<ID>`, `anyps5://game/<ID>`, and `--play <ID>` / `--game <ID>`. At start the launcher registers the scheme for the current user (`HKCU\Software\Classes\anyps5`, only when it doesn't already point at this exe). A named mutex per launcher folder keeps one launcher: a second one writes `anyps5-launcher.request` beside the exe, brings the first to the front and exits; the first reads the file twice a second.
- **Shortcuts** (`src/app/Shortcuts.cpp`, `src/core/Shortcut.cpp`; **Create shortcut** in the game menu): a `.lnk` on the desktop or in the Start menu's programs (Linux: a `.desktop` file on the desktop or in `~/.local/share/applications`) that runs this launcher with `--play <ID>`. It is named after the game without the characters file names refuse; making it again replaces it (known by the launcher's file name and the ID, so also after the launcher moved), and when that name belongs to another shortcut the title ID is added. The icon is the game's `icon0.png` in 256 to 16 pixels in `<library>/shortcuts/<serial>.ico`. A launcher moved to another folder needs its shortcuts made again.
- **Self-update** (`src/core/SelfUpdate.cpp`, checked at start unless Settings > About turns `checkUpdates` off): releases of `leskal/AnyPS5-Launcher` with `anyps5-launcher-<tag>-windows-x64.zip` (Linux: `anyps5-launcher-<tag>-linux-x64.tar.gz`). The zip is checked against GitHub's size and SHA-256, unpacked with the system `tar` into `<launcher>/update/<tag>/` in the background as soon as the check finds it (its own thread, not the job queue). The update window shows the release's notes (Markdown made plain by `ReleaseNoteLines`). **Restart now**, or closing the launcher, renames the running exe to `.old` (Windows allows that) and copies the new one in; on restart the new one gets `--updated`, `--window=x,y,w,h[,max]` and `--game <serial>`, waits for the old one to release the single-instance mutex, and opens in the same place on the same game. The next start deletes the `.old` and the update folder. `.github/workflows/release.yml` builds the zip with WinLibs GCC 15 (and the Linux archive on Ubuntu 22.04) for each `v*` tag whose number matches `project(... VERSION)`, runs the tests and publishes the release.
- **Log viewer** (`src/app/LogViewerView.cpp`, `src/app/LogPane.cpp`, `src/core/LogView.cpp`; `settings.logViewer`, on by default, else **Open log** opens the file in the system's app). After a run `PruneRunLogs` deletes all but the last 10 runs' `<stamp>.log`, `.report.json` and `.recipe.json` there. `ListGameLogs` lists `<library>/logs/<serial>/`: run logs newest first, then `install.log`. `ReadLog` keeps the last 16 MiB from a line start; `RefreshLog` appends what was written since (a last line without its newline is split again), and reads a file that got shorter from the start. Past the limit it lets the oldest lines go, down to three quarters of it, and counts them in `dropped`, so a line keeps its number. The last line always stays, as it may still be being written; of one longer than the limit only the end is kept. It takes the size from the opened file, since Windows updates the size in the folder late while the game has the log open. `LogPane` is a log on screen (levels, search, selection, following), shared with the console. Ctrl + mouse wheel over its lines changes `settings.logTextSize` (50 to 300 percent of 13 points, one size for both, kept for the next start; Ctrl+0 is 100 again), keeping the line under the mouse in place; `ConsoleTick` saves it once it stops changing. `ClassifyLogLine` sorts lines by words (`error`, `fatal`, `fail`, `unhandled exception`, `missing`, `not found`... are errors; `warn` a warning; `debug`/`trace` details), since AnyPS5's log has no fixed level field. While **Follow** is on, the viewer reads the log again every 500 ms and, on the newest run, switches to a newer run's log when one starts; scrolling up, by the mouse or the keys, stops following. Lines are drawn with `ImGuiListClipper` in `MonoFont` (Cascadia Mono or Consolas on Windows, fontconfig's monospace on Linux).
- **Console** (`src/app/ConsoleView.cpp`, `src/app/ConsoleWindow.hpp`; `settings.console`: `panel`, `window` or empty). The running game's log, live: `ConsoleTick` runs every loop, also while the launcher is minimized, takes over the run's `RunPlan::logFile` when a game starts, and reads it every 250 ms while the console is open and for 3 s after the game ends (the last 2 MiB are kept). The panel sits between the games and the footer (`ConsolePanelHeight`; not in TV mode); `ConsoleMostHeight` keeps room for the games. The own window is an ordinary SDL window with its own ImGui context, renderer and fonts, drawn only when lines came, while a mouse button is held in it, or for a moment after input; closing it goes back to the panel. With the console open the "Starting" screen isn't shown, so Play turns into Stop at once: `JustLaunched` ignores Stop for the first 1.5 s, or a double-click on Play would stop the game.
- **TV mode** (`src/app/TvModeView.cpp`; `settings.tvMode`, kept for the next start; F11, the top bar's TV button or Settings > Appearance). The window goes full screen (`SDL_SetWindowFullscreen`, borderless desktop) and everything is laid out larger: `scale_` becomes the screen's own scale times a zoom that makes the window 720 points tall (1 to 3, in steps of 5%), and the style is built again at that scale, so every size written as `n * scale_` grows with it. The main window shows a tab bar (`DrawTvTopBar`: Games and Settings; the first pad's name and battery, the time, the profile, a button to leave), the Home row, and the hints (`DrawTvHints`, on the foreground draw list so they stay over dialogs): the buttons that do something now, worked out from ImGui's popup stack, drawn as the first pad names them (`SDL_GetGamepadType`: PlayStation shapes, Xbox or Nintendo letters, key names without a pad). Trophies and Screenshots open from the cards under the game. They and Settings are the usual dialogs (`TvTab` sees on the popup stack when Settings is in front); `FollowWindow` fits dialogs between the tab bar and the hints, and `BeginGameMenu` makes the game menu a sheet on the right. R1 opens Settings, and L1 there closes it through `CloseFrontDialog()` (as if back was pressed); in Settings L2 / R2 move between its pages, and on the Home row they jump 6 games. Options (the pad's Start) opens `DrawTvQuickMenu`: search, the profile, Controllers, Settings, leaving TV mode, closing the launcher. □ (or Ctrl+F) opens `DrawTvKeyboard`, a keyboard on screen (letters with shift, digits, symbols) that edits the search: the Home row filters as you type and keeps a matching game selected; while it is open the real keyboard types into it (`PlatformImeData.WantTextInput` asks SDL for text) instead of moving between keys. The same keys open over any text field entered with the pad (`DrawTvFieldKeyboard`, above or below the field); Done is Enter, ○ closes it and keeps the text. When nothing has the pad (a dialog closed, Escape let go, back left the view), it goes back to the selected game (`focusTile_`, `FocusLastItem`).
- **Moving with a pad or the arrow keys**. Buttons the launcher draws itself (`InvisibleButton`) need `ImGuiButtonFlags_EnableNav`, or ImGui skips them; they draw their own ring when focused. On the Home view (both modes) the launcher moves the focus itself: each item registers with `HomeSpotHere(row)` as it is drawn, and `MoveHomeFocus` goes along its row or to the nearest one in the next (tabs, games, Play and "...", cards, footer). Left and right on the games are the row's own: ImGui's moves found nothing in a row that slides. A dialog's scrolling part is a `BeginPadBody` / `EndPadBody` child (`src/app/PadBody.hpp`): moves stay in it, scrolling, while there is somewhere to go; a new press at its edge goes on to what is around it; coming back finds the item it was left on, or the first one when that is gone. In TV mode `ReadTvPads` makes every pad's left stick move like its d-pad (ImGui only scrolls with it) and the right stick scroll the list or page the pad is in. While Settings tests a pad, its presses only show in the test; back ends it (`padTesting_`).
- **Back** (`BackPressed()` in `src/app/Ui.hpp`): Escape, or ○ (the pad's east button), closes the dialog in front, through `DialogHeader` or the dialog's Cancel. `BackAllowed()` is worked out before each frame from ImGui's state: not while something is typed or dragged, nor while a menu or list is open over the dialog (ImGui closes that with the same press). The Screenshots dialog goes back from one picture to all of them first.
- **Issues**: `https://github.com/boykopovar/AnyPS5/issues/new?title=…&body=…` with the game, version, system, changed settings and the diagnosis, redacted; the report file is for the log.
- **Status bar** (end of `DrawTopBar`): one rounded strip of segments, drawn by hand (an icon, text runs in their colours, a chevron where a menu opens, dividers, a lighter segment under the mouse): the counts; AnyPS5 (its menu, `anyps5-menu`); problems (red, a list), games to reinstall (amber, Reinstall all), more to reinstall; Folders (`folders`: a row per games folder that opens it, then Settings) or "No games folder set". Update chips sit on the right: a new AnyPS5 ("AnyPS5 v… is out", see "AnyPS5 versions"), then the launcher's update ("Update ready · v…", downloading, failed); both go under the strip when there is no room beside it. The top bar has no AnyPS5 versions button any more.
- **Messages** (`DrawMessageRow`, in `DrawFooter`): the last message (`message_`: done, failed, a warning) is drawn like the running task's row (`DrawJobRow`): the same rounded panel and height, a ring in the message's colour where the spinner goes (a tick, or "!"), the title where the task's name goes, a divider, the text cut to fit (whole in a tooltip), and a round close button the height of Cancel. The running task and "Playing" take the footer first; with neither and no message it shows the tips. The footer's first line is always as tall as the task's row (`FooterHeight`), so the footer never changes height when a task, a message or the tips take it.
- **First-start setup** replaces opening Settings when there was no settings file. Five steps: look, games folder, AnyPS5, trophies (the same card rows as Settings > Playing, from `DrawTrophyCardSettings`, plus the PS4 trophy key), profile. **Home view** is `settings.view = "home"`. `DrawHome` never scrolls (`NoScrollWithMouse`, scroll held at 0): the wheel moves the selection along the row, and the six cards (Trophies, Screenshots, Controls, Game settings, Saves, DLC; narrower in a narrow window) are left out when even their smallest height doesn't fit below the status (the game's "..." menu has the same entries).

## Upstream wishlist (none required)

- An environment variable for the player name (`libSceUserService`); until then the setting is hidden.
- Environment variables for the save, trophy, `data`, `download0`, `temp0` and `devlog` roots, so profiles' folders wouldn't need moving for each run.
- A way to name the archive (for example an environment variable for `app0.zar`), so a `.zar` could stay where it is.
- A machine-readable conversion summary from the relinker.
- A documented trophy-unlock event.

## Still to verify on Windows

The install and launch flow was tested end to end on Linux with a stand-in relinker and games. On Windows these are still to be confirmed with a real AnyPS5 build and real games:

- `--rpath` with an absolute path to AnyPS5's libs folder.
- A `.zar` game with only the essentials extracted. AnyPS5 doesn't support listing a folder that exists both on disk and in `app0.zar` (`/app0` itself, `sce_module`), so a game that does stops with "not implemented"; such games need full extraction for now.
- Moving save folders across drives when userdata and the games are on different drives.
- The in-game overlay over a real game: the PS / Guide button seen while the game is in front (Xbox Game Bar and Steam may take Guide; Share and Options together is the fallback), the overlay taking the focus and handing it back, and the Screenshot card's key reaching the game.
