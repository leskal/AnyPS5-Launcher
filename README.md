<p align="center"><img src="assets/icon.svg" width="128" height="128" alt="AnyPS5 Launcher icon: a play button in an open ring"></p>

<h1 align="center">AnyPS5 Launcher</h1>

A desktop frontend for [AnyPS5](https://github.com/boykopovar/AnyPS5): a game list that finds your PS5 games, converts them with the AnyPS5 relinker and launches them, with saves, trophies and settings kept per profile.

![The Home view: the status bar, a row of games and the selected game over its artwork](docs/screenshots/home.png)

| | |
|:---:|:---:|
| ![Grid view with the details panel](docs/screenshots/grid.png) | ![Trophies with grade counts and dates](docs/screenshots/trophies.png) |
| Grid view and details | Trophies |
| ![Controls editor with PlayStation button symbols](docs/screenshots/controls.png) | ![Per-game settings](docs/screenshots/game-settings.png) |
| Controls | Game settings |
| ![TV mode: tabs, the Home row and the pad's buttons along the bottom](docs/screenshots/tv-mode.png) | ![AnyPS5 versions: download a release or add your own build](docs/screenshots/versions.png) |
| TV mode | AnyPS5 versions |

<sub>The games in the screenshots are made-up placeholders with generated artwork.</sub>

**Status:** early, but the main loop works:

- **Library:** game folders and `.zar` archives as a cover grid, with search, status badges and a details panel for the selected game. Covers keep the size you choose, whatever the window's size (Ctrl + mouse wheel over the grid, or **Settings > Appearance > Cover size**); the look follows Windows' light or dark setting, or a choice in Settings. The list keeps itself current: games copied in, renamed or deleted show up a couple of seconds later without a rescan, and what was read from each game is kept in `library\cache\scan\`, so later starts only read the games that changed.
- **Install with AnyPS5** (right-click): sets the game's own folder up for AnyPS5 and runs the relinker with the game's flags from AnyPS5's `tools\titles.json`. No links of any kind are made.
  - Folder game `Games\Foo\`: its files are moved (renamed) into `Games\Foo\app0\`, and the exe goes into `Games\Foo\`. Run Convert SELF to ELF first if it still has SELF files: for such a folder the main button (in the details panel, on the Home row and in TV mode) is Convert SELF to ELF instead of Install.
  - `.zar` game `Games\Foo.zar`: the archive is moved unchanged to `Games\Foo\app0.zar`, and only eboot, `sce_sys` and the modules are extracted into `Games\Foo\app0\` (SELF files unwrapped on the way). The game reads the rest from the archive.
  - The exe loads AnyPS5's libraries from AnyPS5's own folder (`--rpath`), so nothing is copied per game. **Remove install** puts everything back.
  - A game that is already an `app0` folder or `app0.zar` in a folder of its own is set up where it is, without moving it, even with other files beside it. One in the games folder itself goes into a folder named after its serial.
  - A dump repacked for ampr_emu (`ampr_assets.index` and `ampr_assets-*.pak` in `app0`) misses the files its packs hold, and a Unity game then stops at start-up. The game shows "Repacked for ampr_emu", and Install puts the missing files back from the packs first (no Python or ampr_emu tools needed). The `.pak` files stay as they are.
  - On an Intel CPU the relinker gets AnyPS5's Intel flag (`--to-intel`); the first-start setup says so. **Settings > Converting games** turns it on or off for later installs, and the same for the Windows flag (`--windows`: on in the Windows launcher, off in the Linux one).
- **Play** (double-click): moves the profile's saves, trophies, `data` and `download0` beside the exe, starts the game, and moves them back when it exits (or at the next start if the launcher was closed). The game's `temp0` goes in and out the same way, and its `devlog` is collected into its logs after each run, so nothing is left in the game's folder. Input mapping and screenshots go to the profile. **Stop** ends it.
- **Profiles:** each has its own saves, trophies, input mapping, screenshots and console language. Pick one from the profile button in the top bar; **Edit** there renames it, sets its console language or deletes it (to the Recycle Bin, and not while a game still has its saves).
- **Install from a package** (the box button in the top bar): a fake (homebrew) PS4 or PS5 `.pkg` is written out as `<serial>\app0` or `<serial>\app0.zar` in the games folder (or the PS4 games folder, for PS4 games), ready to install like any dump. An add-on (DLC) package of an installed game is written beside the game as `addcont0`, `addcont1`, ..., and the game is told about it at each start (in AnyPS5 0.1.7 or newer; whether it is used is up to AnyPS5 and the game). Remove install keeps the add-ons for the next install. A copy of each add-on's package is kept in `<userdata>\dlc-packages\<serial>\` too (a checkbox when you install it, on by default), so one you removed, or lost with the game's folder, can be installed again from the DLC window. The **DLC** card on the home view (or **DLC...** in a game's actions) lists the installed ones with their size, removes one, and installs more. Update packages aren't supported. Retail packages can't be opened.
- **Check files** (right-click): a `.zar` is checked against the SHA-256 in its own footer. A game folder is read to the end, and a fingerprint of its files (size and SHA-256) is kept in `library\originals\<serial>\`, never in the game, so the next check lists what changed. Conversions check their own result the same way.
- **Conversions** (right-click): SELF to ELF, `.zar` to folder, folder to `.zar`.
  SELF to ELF first stores the originals in `<library>\originals\<serial>-<version>.originals.zip` (for example `PPSA21567-01.018.000.originals.zip`, named from the game's `param.json`), with an `MD5SUMS` list, and checks the zip; then it replaces `eboot.bin`, each SELF `.prx`/`.sprx` in `sce_module`, `sce_modules`, `prx` and the game's other module folders (the game's own folder when modules sit beside `eboot.bin`, as in PPSA03671, and any folder up to four levels deep that holds `.prx`/`.sprx` modules, such as a Unity game's `Media/Modules` and `Media/Plugins`; each is also given to the relinker as `--module-dir`, the game's own folder as `--module-dir .`), and extra executables with their ELF. Files that can't be unwrapped (encrypted) are left as they are and listed. **Restore original SELF files** puts them back, each checked against its MD5.
- **Store info** in the details panel: region (from the game's content ID), the game's own change notes under "What's new" (`sce_sys/changeinfo/changeinfo.xml`; shown only when the dump has it), and the publisher and the update list from [PROSPEROPatches](https://prosperopatches.com) for PS5 games or [ORBISPatches](https://orbispatches.com) for PS4 games, so you see "Update available: 01.015.000" or "Up to date", with every update listed and yours highlighted. For PS4 games each update also shows its notes (the newest under the status, the rest in a Notes column; long ones are cut by the site). Only the title ID is sent; answers are cached for a day in `library\cache\prosperopatches\`; it can be switched off in Settings. Whole changelogs sit behind a CAPTCHA on both sites, so **View on PROSPEROPatches** / **View on ORBISPatches** opens the page in your browser for those.
- The list shows each game's modules by kind, for example `modules: 12 ELF, 3 SELF`.
- **Settings** in `anyps5-launcher.json` next to the `.exe`. The window opens where you left it, at the same size.

- **AnyPS5 versions** (the AnyPS5 menu in the status bar under the top bar: switch between installed versions, or **Manage versions...**): download any release of `boykopovar/AnyPS5` or of a fork that publishes releases, or add a local relinker or AnyPS5 build; pick which one relinks games. If none is set up, the launcher offers to download the latest release at start. When a newer release of the one you use comes out, a green **AnyPS5 v… is out** chip shows on the right of the status bar; clicking it downloads that version and uses it (nothing downloads by itself).

- **Trophies**: the list, texts and icons from the game's own `sce_sys/trophy2`, with what the profile earned (dates, progress, grade counts and the console's percentage). Hidden trophies stay hidden until earned, unless you choose to see them. While you play, each trophy the game earns slides in as a card at the top of the game's window, with a short chime (both can be turned off in Settings). The card has three styles: **Classic**, **Glint** (its edge lights up in the trophy's colour, with climbing bells) and **Medal** (a spinning medal lands and opens the card, with each metal's own sound); bronze, silver, gold and platinum each sound different in all three, and look different in the last two. PS4 games keep theirs in `sce_sys/trophy/trophyNN.trp`, whose texts are encrypted: enter your console's own PS4 trophy key (32 hex digits) in **Settings > Games** to read them; the launcher doesn't include one. Without it, the list shows how many trophies there are. A collection of several games shows each game's trophies on its own, picked from a column on the left.
- **Play time**: how long each profile has played each game, counted from when the game's window shows until it closes and saved every minute. The game's status shows it with the date you last played; hover it for the number of sessions.
- **PS5 / PS4 tag**: each game's tile shows "PS5" or "PS4" (from its title ID) like the console's home screen. Put the Phatboy Slim font (by TracerTong Fontworks, [dafont.com/phatboy-slim.font](https://www.dafont.com/phatboy-slim.font)) in a `fonts` folder next to the launcher's exe to write it in that font; it isn't included with the launcher.
- **Controls**: keyboard and mouse for the pad: every game of the profile in Settings, and one game's own changes under Controls in its details, written as AnyPS5's `anyps5-input.ini` / `anyps5-input.<serial>.ini`. Click Set and press a key; keys used twice are flagged. Also stick dead zones and mouse-as-stick tuning.
- **Artwork**: the game's `pic0.png` behind the details panel.
- **Game settings** (details panel): window or full screen, display, the resolution class the game sees, vertical sync, a frame rate limit, FSR 1 upscaling, the picture shape (stretched over an ultrawide screen), the graphics card, the performance overlay, volume, vibration and the game's language, each passed to AnyPS5 as its documented environment variable only when changed. **Launch options** add arguments for the game and AnyPS5 variables the launcher has no control for (`ANYPS5_GPU_INDEX=1`, `--aps5-report=off`); Settings > While playing has the same for every game, and **Play with options...** in the game's menu starts it once with other arguments. Also the shader cache (on/off, clear), save backups and **Export/Import** of the game's settings and controls as one `.anyps5game` file.
- **Saves**: the **Saves** card on the home view (or **Saves...** in a game's actions) lists the game's saves one by one, with the name, line, picture and time the game gave each. **Copy to** puts one in another profile, **Export** writes one to a zip to keep or give to someone, **Import a save** takes such a zip back (on this PC or another), and **Delete** removes one; whatever gets replaced or deleted is zipped into the game's backups first, and the **Backups** tab puts any backup back. **Settings > Saves** lists every game with saves, how much and when, and opens each. The game's own backups of its saves (`_sd_backup`) are kept with the profile like the saves. **Back up now** in the Saves window zips the profile's saves and trophies of a game into `userdata\backups\<profile>\<serial>\`; **Restore** puts one back after backing up what is there now. **Settings > Saves > Back up to a zip** puts every game's saves and trophies of this profile, or of all profiles, in one zip you choose the place of, in a folder per profile and title ID.
- **Why it stopped**: after each run the details say why in plain words (missing module, a system function AnyPS5 lacks, GPU stopped, out of memory, a crash with its exception), from the run report and the end of the log. **Make a report** writes one text file for a GitHub issue to `library\reports\`, with your user name and home folder removed.
- **Log viewer**: **Open log** (after a run that went wrong, or **Open last log** in a game's actions) shows the game's logs inside the launcher: every run's log and `install.log`, colored by level (errors red, warnings amber), with a search that marks its matches, All / Warnings / Errors with their counts, and **Follow**, which reads what a running game writes and stays at the end. Click a line to select it (Shift+click for a range) and **Copy** it. Ctrl + mouse wheel over the lines makes the text larger or smaller, and Ctrl+0 sets it back; the console uses the same size, and the last one is kept for the next start. **Settings > About > Built-in log viewer** turns it off, so logs open in the app that opens `.log` files instead.
- **Console**: the **Console** button at the bottom right shows the running game's log live, as the game writes it, in a panel under the games (drag its top edge to resize it). **Own window** moves it to a window you can keep beside the game or on another screen, where it stays when the launcher is minimized; closing that window brings it back to the panel. It has the log viewer's colors, search, All / Warnings / Errors, **Follow**, **Copy** and text size (Ctrl + mouse wheel), and **Clear** empties it without touching the log file. It is kept open or closed, where you left it, for the next start.
- **Screenshots**: the game's F12 shots in a grid and one at a time; open or delete them.
- **Controllers** (Settings): connected pads with type, USB or Bluetooth and battery, a live button and stick test, vibration, and warnings about Steam Input, DS4Windows, DualSenseX and HidHide. The launcher can be used with a pad: the d-pad moves, ✕ plays, △ opens a game's actions, ○ (or Esc) closes the dialog in front, Options opens Settings (a quick menu in TV mode).
- **Starting a game** shows a start screen until its window appears (with the console open, its log instead); Settings can minimize the launcher while you play. Closing the launcher ends the game, so it asks first.
- **This PC** (Settings > While playing): what AnyPS5 should use for every game on this PC: the graphics card, the microphone, whether a short vibration shows which pad is which player, and how games write dates and the clock (like the system unless you choose). One game can run on another card in its Game settings.
- **Storage** (Settings > Storage): what each game takes on disk (its files, the originals kept by Convert SELF to ELF, the kept DLC packages, shader cache, logs, saves), sorted by any column, also for games no longer in the library. **Free up...** deletes a game's shader cache, logs, originals or DLC packages after saying what each one costs you; the game and its saves are never touched there.
- **In-game overlay**: while a game runs, the pad's PS or Guide button (or Share and Options together; Shift+F1 on Windows) lays a bar of cards over it, as on the console: **Trophies** (what is earned so far, with the whole list), **Screenshot** (back to the game and its Screenshot key pressed for you, F12 unless you changed it; on Linux press it yourself), **Controllers** (type, connection, battery, vibrate), **Play time** and **Quit game** (asks first). ○ or Esc, or the same button again, goes back to the game. **Settings > While playing > In-game overlay** turns it off.
- **First start**: a short setup (appearance and view, games folder, AnyPS5, trophy cards and the optional PS4 trophy key, profile name).
- **Status bar** (under the top bar): one rounded strip with the number of games and installs, the AnyPS5 version in use (a menu to switch versions or manage them), anything that needs you (problems, games to reinstall, AnyPS5 not set up) and **Folders**, a menu that opens each games folder. A new AnyPS5 release (**AnyPS5 v… is out**) and a new launcher (**Update ready**) show as green chips on the right. At the bottom, the running task (its progress and Cancel) and the last message (done, failed) take one row of the same look, with tips in between.
- **Home view**: a row of game tiles with the selected one large over its artwork, beside the grid (the row-or-grid icon in the top bar switches). The view itself never scrolls: the mouse wheel and the pad only move between games; in a window too short for the Trophies, Screenshots, Controls, Game settings, Saves and DLC cards they are left out ("..." has them too). Like the console's home screen, it plays the selected game's own music (`sce_sys/snd0.at9`, when the dump has it), fading in a moment after you stop on a game and out when you move on, start a game or switch to another window. **Settings > Appearance > Game music on Home** sets its volume; its speaker mutes it.
- **TV mode**: the launcher full screen and larger, for a controller from the couch. The Home row sits under tabs (Games and Settings; L1 / R1 move between them), and the pad's buttons that do something are named along the bottom, with the pad's own marks (✕ ○ △ □, A B X Y, or keys when no pad is plugged in). The d-pad or the left stick reaches every button, and the right stick scrolls. △ opens the game's actions as a sheet on the right, □ searches with a keyboard on screen (a real keyboard types into it too), ○ goes back. The same keyboard opens for any other text field. L2 / R2 jump through the games, and through Settings' pages. **Options** (☰, +) opens a menu to search, switch profile, see the controllers, open Settings, leave TV mode or close the launcher. Trophies, Screenshots and Settings are the usual dialogs, made larger. **F11**, the TV button in the top bar or **Settings > Appearance > TV mode** switch it on and off; it is kept for the next start.
- **AnyPS5 version per game**: Game settings can pin a game to another installed AnyPS5 version. **Reinstall all** (AnyPS5 versions, or "games to reinstall" in the status bar) converts every outdated game again, one after another.
- **Save sync** (Settings): a folder your PCs share (OneDrive, Dropbox, USB, network); newer saves come in before a game starts and go out after it ends, a save you delete stays deleted, and whatever is replaced is backed up first (the last 10 of those backups are kept for each game).
- **Links**: `anyps5://play/<title ID>` starts a game and `anyps5://game/<title ID>` shows it, from a browser or Steam (**Copy link** in a game's actions). **Create shortcut** there puts the game on the desktop or in the Start menu (Linux: the applications menu) with its own name and icon; it starts through the launcher too. A launcher that is already open takes the request.
- **Updates**: the launcher checks its GitHub releases at start (Settings → About) and downloads a new one in the background. "Update ready" at the right of the status bar shows what's new; **Restart now** reopens it in a second, in the same place and on the same game, and otherwise it goes in place when you close the launcher. Releases are built by `.github/workflows/release.yml` for each `v*` tag, with the commit titles since the last tag as their notes.
- **Open an issue**: after a run that went wrong, opens a new issue on AnyPS5's GitHub with the facts filled in, for you to check and submit.
- **Languages**: English and Greek are built in. The launcher follows the Windows display language, or the one chosen in **Settings > Appearance > Launcher language** or the first-time setup. Reports and GitHub issues stay in English.

This is a separate project. It needs no changes to AnyPS5 and talks to it only through its documented command line, runtime layout, environment variables and run report.

## Building on Windows

Requirements: Git, CMake 3.25 or newer, Ninja, and [WinLibs](https://winlibs.com/) GCC 15 (the toolchain AnyPS5 uses), with its `bin` folder on `PATH`.

First time only, from PowerShell in the repository folder:

```powershell
powershell -ExecutionPolicy Bypass -File tools\bootstrap.ps1
```

This runs `git init` if needed and adds the dependencies as pinned, shallow submodules under `3rdparty\`: SDL 3.4.20, Dear ImGui 1.93.0, nlohmann/json 3.12.0, zstd 1.5.7, ZArchive, stb and LibAtrac9.

Then:

```powershell
cmake --preset release
cmake --build --preset release
ctest --preset release
build\release\anyps5-launcher.exe
```

On first start a short setup asks for the appearance, your games folder, AnyPS5, how trophy cards show while you play (with a sample card to try, and the optional PS4 trophy key) and a profile name. Settings > Library has a second, optional folder for PS4 games; both folders show in one library. If no AnyPS5 version is set up, the launcher offers to download the latest release; you can also add your own build (for example `C:\dev\AnyPS5`) under "AnyPS5 versions" and give it a name of your own (**Rename**); the launcher shows that name, not the folder's path. Downloaded versions go to `anyps5\` beside the launcher. Logs and shader caches go to `library\` and profiles to `userdata\` beside the launcher unless you choose other folders; converted games stay in their own folders in your games folder; keep userdata on the same drive as your games so saves are renamed, not copied, for each run. The AnyPS5 version's folder path must be plain ASCII (the relinker's `--rpath` needs it). Settings are stored next to the `.exe`, so keep the launcher in a folder you can write to. The `tests` preset builds only the core library and its tests, without SDL or ImGui.

After cloning an existing copy, use `git submodule update --init` instead of the bootstrap script.

## Building on Linux

Requirements: Git, CMake 3.25 or newer, Ninja, GCC 12 or newer, and the development packages SDL needs for X11, Wayland and audio. On Debian or Ubuntu:

```sh
sudo apt install build-essential cmake ninja-build pkg-config libx11-dev libxext-dev libxrandr-dev libxcursor-dev \
  libxfixes-dev libxi-dev libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev \
  libegl1-mesa-dev libgl1-mesa-dev libdrm-dev libgbm-dev libasound2-dev libpulse-dev libudev-dev libdbus-1-dev
git submodule update --init
cmake --preset release
cmake --build --preset release
ctest --preset release
build/release/anyps5-launcher
```

## Requirements to run

- **Windows:** Windows 10 or newer. The launcher is a single `.exe` with no runtime to install: no Python, no Visual C++ redistributable, no DLLs beside it.
- **Linux:** an x86-64 distribution from 2022 or later (glibc 2.35, as in Ubuntu 22.04), with `curl` and `tar`, which nearly every distribution has. Unpack `anyps5-launcher-<tag>-linux-x64.tar.gz` into a folder you can write to and run `anyps5-launcher`; it keeps its settings beside itself and updates itself like the Windows one. On first start it adds itself to the applications menu and takes `anyps5://` links (with `xdg-utils`). Games are converted for Linux and run with AnyPS5's Linux release. Deleting a profile removes it for good instead of using the trash.

## Layout

| Path | Contents |
|---|---|
| `src/core/` | Scanner, metadata parsers, executable check, folder and `.zar` readers. No UI. |
| `src/app/` | SDL3 + Dear ImGui window: `LauncherApp` and one file per view (`SettingsView.cpp`, `TrophiesView.cpp`, ...) |
| `tests/` | Core tests; they build real `.zar` files with ZArchive's writer |
| `docs/DESIGN.md` | The full plan: folders, launching, saves, trophies, conversion, updates |
| `lang/` | The texts for translation: `launcher.pot` and a `.po` per language |
| `tools/texts/` | Finds the texts in `src` and writes `lang/launcher.pot` (the `update-texts` target) |
| `tools/compare_unwrap_self.py` | Developer check that the built-in SELF unwrapper still matches AnyPS5's `tools/unwrap_self.py` |

## The built-in SELF unwrapper

`src/core/SelfUnwrap.cpp` is a C++ port of AnyPS5's `tools/unwrap_self.py`, so users don't need Python. It must keep producing the same bytes and the same refusal messages as the script. When AnyPS5 changes the script, port the change and run the comparison, which needs Python and an AnyPS5 checkout:

```powershell
cmake --build --preset release --target unwrap_self_cli
python tools\compare_unwrap_self.py --anyps5 C:\dev\AnyPS5 --cli build\release\unwrap_self_cli.exe
```

It runs both on the containers AnyPS5's own `tools/tests/test_unwrap_self.py` builds, plus thousands of mutated variants, and fails on any difference. `tests/UnwrapGolden.hpp` keeps a few of those containers with the SHA-256 of the script's output for the regular test suite.

## Translating

The texts are standard gettext files in `lang/`, which translation tools and sites such as Crowdin, Weblate or Poedit read as they are:

- `lang/launcher.pot` lists every text in English. It is made from the `T("...")` and `N("...")` texts in `src`: after changing texts, run `cmake --build --preset release --target update-texts`. A test fails while it is out of date.
- `lang/<code>.po` is a translation (`el.po` is Greek). Every `.po` in `lang/` is built into the launcher. Its `language name` entry is the name shown in the language list, written in the language itself.
- To try a translation without building, put it next to the exe as `lang\<code>.po`. It adds the language, or changes texts of a built-in one.

Keep the placeholders as they are: `%s`, `%d` and the like in the same order, and `{0}`, `{1}` in any order. A test checks this for every built-in language.

## Licence

GPL-2.0, the same as AnyPS5. See [LICENSE](LICENSE).
