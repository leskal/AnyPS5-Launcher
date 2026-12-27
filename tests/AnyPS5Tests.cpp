#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "AmprFixture.hpp"
#include "DlcFixture.hpp"
#include "Fixtures.hpp"
#include "Framework.hpp"
#include "UnwrapGolden.hpp"

#include "core/AmprPack.hpp"
#include "core/AnyPS5.hpp"
#include "core/Install.hpp"
#include "core/Launch.hpp"
#include "core/Encryption.hpp"
#include "core/Links.hpp"
#include "core/Dlc.hpp"
#include "core/FileOps.hpp"
#include "core/Session.hpp"
#include "core/Modules.hpp"
#include "core/Profiles.hpp"
#include "core/SaveBackup.hpp"
#include "core/Unwrap.hpp"
#include "core/Utf8.hpp"
#include "core/ZipStore.hpp"

using namespace launcher;

namespace {

std::vector<std::uint8_t> FromHex(std::string_view hex) {
    std::vector<std::uint8_t> bytes(hex.size() / 2);
    for (std::size_t index = 0; index < bytes.size(); ++index) bytes[index] = static_cast<std::uint8_t>(std::stoi(std::string(hex.substr(index * 2, 2)), nullptr, 16));
    return bytes;
}

std::string ReadText(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

bool Same(const std::filesystem::path& left, const std::filesystem::path& right) {
    std::error_code error;
    return std::filesystem::equivalent(left, right, error);
}

AnyPS5Runtime FakeRuntime(const std::filesystem::path& root) {
    fixture::WriteFolder(root, {{"libs/libkernel.prx", fixture::Bytes("kernel")}, {"libs/libc.prx", fixture::Bytes("libc")},
                                {"compiler/libextra.dll", fixture::Bytes("extra")}});
    AnyPS5Runtime runtime;
    runtime.root = root;
    runtime.layout = "build";
    runtime.relinker = root / "relinker";
    runtime.libsFolder = root / "libs";
    runtime.libraries = {root / "libs" / "libc.prx", root / "libs" / "libkernel.prx", root / "compiler" / "libextra.dll"};
    return runtime;
}

// Stands in for the relinker: reads the modules the way it does and writes each
// <module>.guest.prx under <output folder>/app0/<module folder>.
struct FakeRelinker {
    int exitCode = 0;
    std::vector<std::string> arguments;
    std::filesystem::path workingDirectory;
    std::vector<std::string> modules;

    ProcessRunner Runner() {
        return [this](const std::vector<std::string>& args, const std::filesystem::path& cwd, const std::filesystem::path& output, JobControl&) {
            arguments = args;
            workingDirectory = cwd;
            const auto input = FromUtf8(args[args.size() - 2]);
            const auto executable = FromUtf8(args.back());
            std::vector<std::string> folders{"sce_module", "sce_modules", "prx"};
            std::set<std::string> excluded;
            for (std::size_t index = 0; index + 1 < args.size(); ++index) {
                if (args[index] == "--module-dir") folders.push_back(args[index + 1]);
                if (args[index] == "--exclude-sce-module") excluded.insert(args[index + 1]);
            }
            modules.clear();
            std::vector<std::string> guests;
            for (const auto& folder : folders) {
                const auto directory = input.parent_path() / folder;
                if (!std::filesystem::is_directory(directory)) continue;
                // As the relinker does: every ELF of the folder but the input and the excluded.
                for (const auto& entry : std::filesystem::directory_iterator(directory)) {
                    const auto name = ToUtf8(entry.path().filename());
                    if (!entry.is_regular_file() || name.ends_with(".guest.prx") || excluded.count(name)) continue;
                    if (std::filesystem::equivalent(entry.path(), input)) continue;
                    const auto head = ReadText(entry.path()).substr(0, 4);
                    if (head == "\x7f" "ELF") {
                        modules.push_back(folder == "." ? name : folder + "/" + name);
                        guests.push_back(modules.back());
                    }
                }
            }
            std::sort(modules.begin(), modules.end());
            std::ofstream(output) << "relinking\n" << (exitCode == 0 ? "Conversion complete\n" : "FAIL: missing symbol sceFooBar\nInput: x\n");
            if (exitCode == 0) {
                fixture::Tree tree{{ToUtf8(executable.filename()), fixture::Bytes("converted")}, {"relink.registry.json", fixture::Bytes("{}")}};
                for (const auto& module : guests) tree["app0/" + module + ".guest.prx"] = fixture::Elf64();
                fixture::WriteFolder(executable.parent_path(), tree);
            } else {
                std::ofstream(executable) << "half written";
            }
            return exitCode;
        };
    }
};

std::vector<std::uint8_t> ReadBytes(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

fixture::Tree SelfGame(const std::string& titleId) {
    auto tree = fixture::Game(titleId, "Installable");
    tree["eboot.bin"] = FromHex(golden::cases[0].selfHex);
    tree["sce_module/libGame.prx"] = fixture::Elf64();
    tree["sce_module/libSelf.sprx"] = FromHex(golden::cases[1].selfHex);
    tree["sce_module/readme.txt"] = fixture::Bytes("not a module");
    tree["Media/Modules/plugin.prx"] = FromHex(golden::cases[2].selfHex);
    return tree;
}

struct InstallFixture {
    fixture::TempDir temp;
    Layout layout;
    AnyPS5Runtime runtime;
    TitleEntry title;

    InstallFixture() {
        layout.userdata = temp.Path() / "userdata";
        layout.library = temp.Path() / "library";
        layout.profile = "Player";
        runtime = FakeRuntime(temp.Path() / "anyps5");
        title.relink = {"--module-dir", "Media/Modules"};
    }

    GameEntry Scan(const std::string& name = "games") {
        const auto result = launcher::Scan({.roots = {temp.Path() / name}});
        if (result.games.size() != 1) throw std::runtime_error("expected one game, found " + std::to_string(result.games.size()));
        return result.games.front();
    }

    // A SelfGame after Convert SELF to ELF.
    std::filesystem::path WriteConvertedGame(const std::string& titleId) {
        const auto folder = temp.Path() / "games" / "Game";
        fixture::WriteFolder(folder, SelfGame(titleId));
        JobControl control;
        const auto result = ConvertGameSelfFiles(folder, folder.parent_path() / "Game.originals.zip", ModuleFolders(ModuleDirectories(title)), {}, control);
        if (!result.refused.empty()) throw std::runtime_error(result.refused.front());
        return folder;
    }

    InstallManifest Install(const GameEntry& game, FakeRelinker& relinker) {
        JobControl control;
        return InstallGame({game, runtime, layout, &title, "abc123", true, false}, relinker.Runner(), control);
    }
};

}

TEST(ProfileNamesAndLayout) {
    CHECK(IsValidProfileName("Player"));
    CHECK(IsValidProfileName("Νίκος"));
    CHECK(IsValidProfileName("Player 2"));
    CHECK(!IsValidProfileName(""));
    CHECK(!IsValidProfileName("a/b"));
    CHECK(!IsValidProfileName("con"));
    CHECK(!IsValidProfileName("trailing."));
    CHECK(!IsValidProfileName(" lead"));
    Layout layout{"U", "L", "Player"};
    CHECK(layout.Saves("PPSA00001") == std::filesystem::path("U") / "profiles" / "Player" / "saves" / "PPSA00001");
    CHECK(layout.Trophies("PPSA00001") == std::filesystem::path("U") / "profiles" / "Player" / "_trophy" / "PPSA00001");
    layout.profile = "../x";
    CHECK_THROWS(layout.Profile());
}

TEST(ProfilesAreCreatedListedAndKeepTheirLanguage) {
    fixture::TempDir temp;
    Layout layout{temp.Path(), temp.Path() / "library", "Player"};
    CreateProfile(layout);
    CHECK_EQ(LoadProfile(layout).language, std::string("launcher"));  // games follow the launcher's language unless set
    layout.profile = "Δεύτερος";
    CreateProfile(layout);
    SaveProfile(layout, {"25"});
    CHECK_EQ(LoadProfile(layout).language, std::string("25"));
    CHECK_THROWS(SaveProfile(layout, {"31"}));
    CHECK_THROWS(SaveProfile(layout, {"english"}));
    SaveProfile(layout, {"AUTO"});
    SaveProfile(layout, {"launcher"});  // Same as launcher
    CHECK_EQ(LoadProfile(layout).language, std::string("launcher"));
    const auto names = ListProfiles(temp.Path());
    CHECK_EQ(names.size(), std::size_t{2});
    CHECK_EQ(names[0], std::string("Player"));
    CHECK_EQ(ConsoleLanguages().size(), std::size_t{31});
    CHECK_EQ(std::string(ConsoleLanguages()[25].name), std::string("Greek"));
}

TEST(ProfilesAreRenamedWithTheirData) {
    fixture::TempDir temp;
    Layout layout{temp.Path(), temp.Path() / "library", "Player"};
    CreateProfile(layout);
    SaveProfile(layout, {"8"});
    std::filesystem::create_directories(layout.Saves("PPSA00001") / "_sd");
    layout.profile = "Other";
    CreateProfile(layout);
    layout.profile = "Player";
    CHECK_THROWS(RenameProfile(layout, "Other"));
    CHECK_THROWS(RenameProfile(layout, "bad/name"));
    RenameProfile(layout, "player");  // case only
    layout.profile = "player";
    CHECK(std::filesystem::is_directory(layout.Saves("PPSA00001") / "_sd"));
    RenameProfile(layout, "Leska");
    layout.profile = "Leska";
    CHECK(std::filesystem::is_directory(layout.Saves("PPSA00001") / "_sd"));
    CHECK_EQ(LoadProfile(layout).language, std::string("8"));
    const auto names = ListProfiles(temp.Path());
    CHECK_EQ(names.size(), std::size_t{2});
    CHECK_EQ(names[0], std::string("Leska"));
}

TEST(FindsAnAnyPS5BuildOrRelease) {
    fixture::TempDir temp;
    CHECK(!ProbeAnyPS5("").runtime);
    const auto clone = temp.Path() / "clone";
    const char* relinker = TargetIsWindows ? "build/core/relinker/relinker.exe" : "build/core/relinker/relinker";
    fixture::WriteFolder(clone, {{"CMakeLists.txt", {}}, {relinker, {}}});
    auto probe = ProbeAnyPS5(ToUtf8(clone));
    CHECK(!probe.runtime);
    CHECK(probe.problem.find("only the relinker") != std::string::npos);
    fixture::WriteFolder(clone, {{"build/core/libs/libs/libkernel.prx", {}}, {"build/core/libs/libs/libc.prx", {}}, {"tools/titles.json", fixture::Bytes("{}")}});
    if (!TargetIsWindows) {
        probe = ProbeAnyPS5(ToUtf8(clone));
        CHECK(probe.runtime.has_value());
        CHECK_EQ(probe.runtime->layout, std::string("build"));
        CHECK_EQ(probe.runtime->libraries.size(), std::size_t{2});
        CHECK(probe.runtime->titleCatalog.has_value());
    }
    const auto release = temp.Path() / "release";
    fixture::WriteFolder(release, {{TargetIsWindows ? "relinker-v0.1.6.exe" : "relinker-v0.1.6", {}}, {"libs/libkernel.prx", {}}});
    if (TargetIsWindows) fixture::WriteFolder(release, {{"libs/libgcc_s_seh-1.dll", {}}, {"libs/libstdc++-6.dll", {}}, {"libs/libwinpthread-1.dll", {}}});
    probe = ProbeAnyPS5(ToUtf8(release));
    CHECK(probe.runtime.has_value());
    CHECK_EQ(probe.runtime->layout, std::string("release"));
    CHECK_EQ(ToUtf8(probe.runtime->relinker.filename()), std::string(TargetIsWindows ? "relinker-v0.1.6.exe" : "relinker-v0.1.6"));
}

TEST(TitleCatalogGivesTitleRunsRelinkArguments) {
    fixture::TempDir temp;
    fixture::WriteFolder(temp.Path(), {{"titles.json", fixture::Bytes(R"({
        "PPSA28319": {"relink": ["--module-dir", "Media/Modules", "--module-dir", "Media/Plugins"]},
        "PPSA68091": {"relink": ["--registry"], "fixed_base": "0x400000", "executables": ["other.bin"], "env": {"APS5_X": "1"}, "seconds": 30}
    })")}});
    const auto catalog = LoadTitleCatalog(temp.Path() / "titles.json");
    CHECK_EQ(catalog.size(), std::size_t{2});
    const auto& unity = catalog.at("PPSA28319");
    CHECK(ModuleDirectories(unity) == (std::vector<std::string>{"Media/Modules", "Media/Plugins"}));
    CHECK(RelinkArguments(unity, true, false) == (std::vector<std::string>{"--windows", "--module-dir", "Media/Modules", "--module-dir", "Media/Plugins"}));
    CHECK(RelinkArguments(unity, true, true).back() == "--to-intel");
    const auto& ruffle = catalog.at("PPSA68091");
    CHECK(RelinkArguments(ruffle, true, false) ==
          (std::vector<std::string>{"--windows", "--registry", "--windows-fixed-base", "0x400000", "--executable", "other.bin"}));
    CHECK_EQ(ruffle.env.at("APS5_X"), std::string("1"));
    TitleEntry avx;
    avx.relink = {"--to-avx"};
    CHECK(RelinkArguments(avx, false, true) == (std::vector<std::string>{"--to-avx"}));
    fixture::WriteFolder(temp.Path(), {{"bad.json", fixture::Bytes(R"({"PPSA00001": {"relink": "--x"}})")}});
    CHECK_THROWS(LoadTitleCatalog(temp.Path() / "bad.json"));
}

TEST(DirectoryLinksAreReplacedButFilesNeverDeleted) {
    fixture::TempDir temp;
    const auto a = temp.Path() / "a";
    const auto b = temp.Path() / "b";
    const auto link = temp.Path() / "run" / "_sd";
    fixture::WriteFolder(a, {{"save.dat", fixture::Bytes("precious")}});
    EnsureDirectoryLink(link, a);
    CHECK(IsDirectoryLink(link));
    CHECK(Same(link, a));
    EnsureDirectoryLink(link, a);
    EnsureDirectoryLink(link, b);
    CHECK(Same(link, b));
    CHECK_EQ(ReadText(a / "save.dat"), std::string("precious"));
    RemoveDirectoryLink(link);
    std::filesystem::create_directories(link);
    EnsureDirectoryLink(link, a);
    CHECK(IsDirectoryLink(link));
    RemoveDirectoryLink(link);
    fixture::WriteFolder(link, {{"stray.dat", fixture::Bytes("x")}});
    CHECK_THROWS(EnsureDirectoryLink(link, a));
    CHECK_THROWS(RemoveDirectoryLink(link));
    CHECK_EQ(ReadText(link / "stray.dat"), std::string("x"));

    const auto tree = temp.Path() / "own";
    fixture::WriteFolder(tree, {{"x/y.txt", fixture::Bytes("y")}});
    EnsureDirectoryLink(tree / "x" / "link", a);
    RemoveOwnTree(tree);
    CHECK(!std::filesystem::exists(tree));
    CHECK_EQ(ReadText(a / "save.dat"), std::string("precious"));
}

// An x86-64 ELF with one load segment holding payload.
std::vector<std::uint8_t> ElfWithSegment(const std::vector<std::uint8_t>& payload) {
    auto file = fixture::Elf64();
    file.resize(64 + 56, 0);
    const auto put = [&](std::size_t offset, std::uint64_t value, int bytes) {
        for (int index = 0; index < bytes; ++index) file[offset + static_cast<std::size_t>(index)] = static_cast<std::uint8_t>(value >> (8 * index));
    };
    put(0x10, 0xFE10, 2);
    put(0x20, 64, 8);
    put(0x36, 56, 2);
    put(0x38, 1, 2);
    put(64, 1, 4);
    put(64 + 0x08, 64 + 56, 8);
    put(64 + 0x20, payload.size(), 8);
    file.insert(file.end(), payload.begin(), payload.end());
    return file;
}

// An ELF with one load segment per {flags, payload}, laid out one after another.
std::vector<std::uint8_t> ElfWithSegments(const std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>>& segments) {
    auto file = fixture::Elf64();
    const std::size_t table = 64, count = segments.size();
    file.resize(table + 56 * count, 0);
    const auto put = [&](std::size_t offset, std::uint64_t value, int bytes) {
        for (int index = 0; index < bytes; ++index) file[offset + static_cast<std::size_t>(index)] = static_cast<std::uint8_t>(value >> (8 * index));
    };
    put(0x10, 0xFE10, 2);
    put(0x20, table, 8);
    put(0x36, 56, 2);
    put(0x38, count, 2);
    for (std::size_t index = 0; index < count; ++index) {
        const auto entry = table + 56 * index;
        put(entry, 1, 4);
        put(entry + 0x04, segments[index].first, 4);
        put(entry + 0x08, file.size(), 8);
        put(entry + 0x20, segments[index].second.size(), 8);
        file.insert(file.end(), segments[index].second.begin(), segments[index].second.end());
    }
    return file;
}

std::vector<std::uint8_t> RandomBytes(std::size_t size) {
    std::vector<std::uint8_t> bytes(size);
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    for (auto& byte : bytes) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        byte = static_cast<std::uint8_t>(state >> 24);
    }
    return bytes;
}

bool HasAnyLink(const std::filesystem::path& root) {
    for (std::filesystem::recursive_directory_iterator it(root), end; it != end; ++it) {
        if (it->is_symlink()) return true;
        if (it->is_regular_file() && std::filesystem::hard_link_count(it->path()) > 1) return true;
    }
    return false;
}

bool Has(const std::vector<std::string>& list, const std::string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

TEST(FolderInstallMovesTheGameIntoApp0AndRelinks) {
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00100");
    const auto game = fixture.Scan();
    CHECK(game.home.empty());
    FakeRelinker relinker;
    const auto manifest = fixture.Install(game, relinker);
    const auto app0 = home / "app0";

    CHECK(std::filesystem::is_regular_file(app0 / "eboot.bin"));
    CHECK(std::filesystem::is_regular_file(app0 / "sce_sys" / "param.json"));
    CHECK(std::filesystem::is_regular_file(app0 / "Media" / "data.bin"));
    CHECK(!std::filesystem::exists(home / "eboot.bin"));
    CHECK(FromUtf8(relinker.arguments[relinker.arguments.size() - 2]) == app0 / "eboot.bin");
    CHECK(FromUtf8(relinker.arguments.back()) == ExecutableIn(home, "PPSA00100"));
    CHECK(relinker.workingDirectory == home);
    CHECK_EQ(relinker.arguments[1], std::string("--windows"));
    const auto rpath = std::find(relinker.arguments.begin(), relinker.arguments.end(), "--rpath");
    CHECK(rpath != relinker.arguments.end() && FromUtf8(*std::next(rpath)) == std::filesystem::absolute(fixture.runtime.libsFolder).lexically_normal());
    CHECK(relinker.modules == (std::vector<std::string>{"Media/Modules/plugin.prx", "sce_module/libGame.prx", "sce_module/libSelf.sprx"}));
    CHECK_EQ(manifest.modules, 3);
    CHECK(manifest.complete);
    CHECK(manifest.addedLibraries == std::vector<std::string>{"libextra.dll"});
    CHECK(std::filesystem::is_regular_file(fixture.runtime.libsFolder / "libextra.dll"));
    CHECK(Has(manifest.outputs, ToUtf8(ExecutableIn(home, "PPSA00100").filename())) && Has(manifest.outputs, "relink.registry.json"));
    CHECK(std::filesystem::is_regular_file(app0 / "sce_module" / "libGame.prx.guest.prx"));
    CHECK(std::filesystem::is_regular_file(app0 / "Media" / "Modules" / "plugin.prx.guest.prx"));
    CHECK(!HasAnyLink(fixture.temp.Path()));

    const auto installed = fixture.Scan();
    CHECK(installed.home == home);
    CHECK(installed.location == app0);
    CHECK(installed.format == PackageFormat::Folder);
    CHECK_EQ(installed.modules.elf, 3);  // sce_module and the Media/Modules the scan found; .guest.prx and .self aren't counted
    CHECK(installed.moduleDirs == (std::vector<std::string>{"Media/Modules"}));
    CHECK_EQ(installed.modules.self, 0);
    CHECK(ReadInstallManifest(home).has_value());
    CHECK(ReinstallReason(installed, *ReadInstallManifest(home), "abc123").empty());
    CHECK(!ReinstallReason(installed, *ReadInstallManifest(home), "def456").empty());

    const auto again = fixture.Install(installed, relinker);
    CHECK(again.complete);
    CHECK(std::filesystem::is_regular_file(app0 / "eboot.bin"));
    CHECK(!std::filesystem::exists(app0 / "app0"));
}

TEST(AnApp0FolderAloneInItsParentIsUsedWhereItIs) {
    InstallFixture fixture;
    const auto parent = fixture.temp.Path() / "games" / "PPSA00130-dump";
    const auto app0 = parent / "app0";
    auto tree = fixture::Game("PPSA00130", "In app0");
    tree["sce_module/libGame.prx"] = fixture::Elf64();
    fixture::WriteFolder(app0, tree);
    fixture::WriteFolder(parent, {{"desktop.ini", fixture::Bytes("[.ShellClassInfo]")}});
    const auto game = fixture.Scan();
    CHECK(game.location == app0);
    CHECK(game.app0Parent == parent);
    CHECK(HomeFor(game) == parent);
    CHECK(OriginalsZipFor(game, fixture.temp.Path() / "library") == fixture.temp.Path() / "library" / "originals" / "PPSA00130-01.000.000.originals.zip");

    FakeRelinker relinker;
    const auto manifest = fixture.Install(game, relinker);
    CHECK(manifest.keptApp0);
    CHECK(FromUtf8(relinker.arguments.back()) == ExecutableIn(parent, "PPSA00130"));
    CHECK(std::filesystem::is_regular_file(app0 / "eboot.bin"));
    CHECK(!std::filesystem::exists(app0 / "app0"));
    const auto installed = fixture.Scan();
    CHECK(installed.home == parent);
    CHECK(installed.location == app0);

    const auto removed = RemoveInstall(installed);
    CHECK(removed.restored == app0);
    CHECK(std::filesystem::is_regular_file(app0 / "eboot.bin"));
    CHECK(!std::filesystem::exists(ExecutableIn(parent, "PPSA00130")));
    CHECK(!std::filesystem::exists(parent / InstallManifestName));
    CHECK(!std::filesystem::exists(app0 / "sce_module" / "libGame.prx.guest.prx"));
    CHECK(fixture.Scan().app0Parent == parent);

    // Other files beside app0 don't change that: they stay where they are.
    fixture::WriteFolder(parent, {{"notes.txt", fixture::Bytes("mine")}});
    CHECK(fixture.Scan().app0Parent == parent);

    // A second app0.zar beside it would share the folder: then app0 is the game's folder.
    fixture::WriteFolder(parent, {{"app0.zar", fixture::Bytes("not a game")}});
    const auto crowded = fixture.Scan();
    CHECK(crowded.app0Parent.empty());
    CHECK(HomeFor(crowded) == app0);

    // An app0 directly in the games folder never makes the games folder a game's folder.
    InstallFixture top;
    fixture::WriteFolder(top.temp.Path() / "games" / "app0", fixture::Game("PPSA00131", "Top"));
    CHECK(top.Scan().app0Parent.empty());
}

TEST(FolderInstallRefusesSelfFilesWithoutMovingAnything) {
    InstallFixture fixture;
    const auto home = fixture.temp.Path() / "games" / "Game";
    fixture::WriteFolder(home, SelfGame("PPSA00102"));
    FakeRelinker relinker;
    std::string message;
    try {
        fixture.Install(fixture.Scan(), relinker);
    } catch (const std::exception& failure) {
        message = failure.what();
    }
    CHECK(message.find("eboot.bin, sce_module/libSelf.sprx, Media/Modules/plugin.prx") != std::string::npos);
    CHECK(message.find("Convert SELF to ELF") != std::string::npos);
    CHECK(relinker.arguments.empty());
    CHECK(std::filesystem::is_regular_file(home / "eboot.bin"));
    CHECK(!std::filesystem::exists(home / "app0"));
    CHECK(!std::filesystem::exists(home / InstallManifestName));
}

TEST(ZarInstallMovesTheArchiveAndExtractsOnlyWhatIsNeeded) {
    InstallFixture fixture;
    const auto archive = fixture.temp.Path() / "games" / "Game.zar";
    fixture::WriteZar(archive, SelfGame("PPSA00103"));
    const auto original = ReadBytes(archive);
    const auto game = fixture.Scan();
    FakeRelinker relinker;
    const auto manifest = fixture.Install(game, relinker);
    const auto home = fixture.temp.Path() / "games" / "Game";
    const auto app0 = home / "app0";

    CHECK(!std::filesystem::exists(archive));
    CHECK(ReadBytes(home / "app0.zar") == original);
    CHECK(launcher::ModuleKindOf(ReadBytes(app0 / "eboot.elf")) == launcher::ModuleKind::Elf);
    CHECK(!std::filesystem::exists(app0 / "eboot.bin"));
    CHECK(std::filesystem::is_regular_file(app0 / "sce_sys" / "param.json"));
    CHECK(std::filesystem::is_regular_file(app0 / "sce_sys" / "icon0.png"));
    CHECK(launcher::ModuleKindOf(ReadBytes(app0 / "sce_module" / "libSelf.sprx")) == launcher::ModuleKind::Elf);
    CHECK(launcher::ModuleKindOf(ReadBytes(app0 / "Media" / "Modules" / "plugin.prx")) == launcher::ModuleKind::Elf);
    CHECK(!std::filesystem::exists(app0 / "sce_module" / "readme.txt"));
    CHECK(!std::filesystem::exists(app0 / "Media" / "data.bin"));
    CHECK_EQ(manifest.modules, 3);
    CHECK_EQ(manifest.unwrapped, 3);
    CHECK_EQ(manifest.originalName, std::string("Game.zar"));
    CHECK(FromUtf8(relinker.arguments[relinker.arguments.size() - 2]) == app0 / "eboot.elf");
    CHECK(std::filesystem::is_regular_file(app0 / "sce_module" / "libSelf.sprx.guest.prx"));
    CHECK(!HasAnyLink(fixture.temp.Path()));

    const auto installed = fixture.Scan();
    CHECK(installed.format == PackageFormat::Zar);
    CHECK(installed.home == home);
    CHECK(installed.location == home / "app0.zar");
    CHECK(ReadInstallManifest(home).has_value());
    CHECK(fixture.Install(installed, relinker).complete);
    CHECK(ReadBytes(home / "app0.zar") == original);

    fixture::WriteZar(fixture.temp.Path() / "nested" / "Nested.zar", fixture::Prefixed(SelfGame("PPSA00104"), "Inner/"));
    CHECK_THROWS(fixture.Install(fixture.Scan("nested"), relinker));
    CHECK(std::filesystem::exists(fixture.temp.Path() / "nested" / "Nested.zar"));
}

TEST(InstallPutsBackTheFilesOfADumpRepackedForAmprEmu) {
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00140");
    const auto assets = amprfixture::Assets();
    amprfixture::WritePack(home, assets);
    const auto game = fixture.Scan();
    CHECK(game.amprPack && game.amprPack->files == 3);
    FakeRelinker relinker;
    const auto manifest = fixture.Install(game, relinker);
    const auto app0 = home / "app0";
    CHECK(manifest.amprPack);
    CHECK_EQ(manifest.restoredFiles, 3);
    for (const auto& [path, bytes] : assets) CHECK(ReadBytes(app0 / FromUtf8(path)) == bytes);
    CHECK(std::filesystem::is_regular_file(app0 / "ampr_assets-000.pak"));  // left as it was
    CHECK(std::filesystem::is_regular_file(app0 / AmprIndexName));
    const auto installed = fixture.Scan();
    CHECK(ReinstallReason(installed, *ReadInstallManifest(home), "abc123").empty());
    // Installed before the launcher knew of the packs: Reinstall.
    auto old = *ReadInstallManifest(home);
    old.amprPack = false;
    CHECK(!ReinstallReason(installed, old, "abc123").empty());
    CHECK_EQ(fixture.Install(installed, relinker).restoredFiles, 0);  // all there already

    // Remove install: the files put back stay with the game, which is now complete.
    const auto removed = RemoveInstall(fixture.Scan());
    CHECK(removed.restored == home);
    for (const auto& [path, bytes] : assets) CHECK(ReadBytes(home / FromUtf8(path)) == bytes);
}

TEST(AZarRepackedForAmprEmuGetsItsFilesBesideIt) {
    InstallFixture fixture;
    const auto staging = fixture.temp.Path() / "staging";
    const auto assets = amprfixture::Assets();
    amprfixture::WritePack(staging, assets);
    auto tree = SelfGame("PPSA00141");
    for (const auto& entry : std::filesystem::directory_iterator(staging)) tree[ToUtf8(entry.path().filename())] = ReadBytes(entry.path());
    const auto archive = fixture.temp.Path() / "games" / "Game.zar";
    fixture::WriteZar(archive, tree);
    const auto original = ReadBytes(archive);
    FakeRelinker relinker;
    const auto manifest = fixture.Install(fixture.Scan(), relinker);
    const auto home = fixture.temp.Path() / "games" / "Game";
    CHECK(manifest.amprPack);
    CHECK_EQ(manifest.restoredFiles, 3);
    for (const auto& [path, bytes] : assets) CHECK(ReadBytes(home / "app0" / FromUtf8(path)) == bytes);
    CHECK(ReadBytes(home / "app0.zar") == original);
    CHECK(!std::filesystem::exists(home / "app0" / "ampr_assets-000.pak"));  // read from the .zar, not extracted

    // Remove install takes them away with the other extracted files.
    RemoveInstall(fixture.Scan());
    CHECK(!std::filesystem::exists(home));
    CHECK(ReadBytes(archive) == original);
}

TEST(AFirstInstallWithADamagedPackPutsTheGameBack) {
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00142");
    amprfixture::WritePack(home, amprfixture::Assets());
    auto volume = ReadBytes(home / "ampr_assets-000.pak");
    volume[volume.size() - 5000] ^= 0x40;
    fixture::WriteFolder(home, {{"ampr_assets-000.pak", volume}});
    FakeRelinker relinker;
    std::string message;
    try {
        fixture.Install(fixture.Scan(), relinker);
    } catch (const std::exception& failure) {
        message = failure.what();
    }
    CHECK(message.find("damaged") != std::string::npos);
    CHECK(relinker.arguments.empty());
    CHECK(!std::filesystem::exists(home / "app0"));
    CHECK(!std::filesystem::exists(home / InstallManifestName));
    CHECK(!std::filesystem::exists(home / "Media" / "sharedassets0.assets"));
    CHECK(std::filesystem::is_regular_file(home / "eboot.bin"));
}

TEST(AnApp0ZarAloneInItsParentIsUsedWhereItIs) {
    InstallFixture fixture;
    const auto parent = fixture.temp.Path() / "games" / "PPSA00132";
    const auto archive = parent / "app0.zar";
    fixture::WriteZar(archive, SelfGame("PPSA00132"));
    const auto original = ReadBytes(archive);
    const auto game = fixture.Scan();
    CHECK(game.location == archive);
    CHECK(game.app0Parent == parent);
    CHECK(HomeFor(game) == parent);

    // A first install that fails leaves only the .zar.
    FakeRelinker relinker;
    relinker.exitCode = 2;
    CHECK_THROWS(fixture.Install(game, relinker));
    CHECK(ReadBytes(archive) == original);
    CHECK(!std::filesystem::exists(parent / "app0"));
    CHECK(!std::filesystem::exists(parent / InstallManifestName));

    relinker.exitCode = 0;
    const auto manifest = fixture.Install(fixture.Scan(), relinker);
    CHECK(manifest.keptApp0);
    CHECK(ReadBytes(archive) == original);
    CHECK(launcher::ModuleKindOf(ReadBytes(parent / "app0" / "eboot.elf")) == launcher::ModuleKind::Elf);
    CHECK(FromUtf8(relinker.arguments.back()) == ExecutableIn(parent, "PPSA00132"));
    const auto installed = fixture.Scan();
    CHECK(installed.home == parent);
    CHECK(installed.location == archive);
    CHECK(fixture.Install(installed, relinker).complete);

    const auto removed = RemoveInstall(fixture.Scan());
    CHECK(removed.restored == archive);
    CHECK(ReadBytes(archive) == original);
    CHECK(!std::filesystem::exists(parent / "app0"));
    CHECK(!std::filesystem::exists(parent / InstallManifestName));
    CHECK(!std::filesystem::exists(ExecutableIn(parent, "PPSA00132")));
    CHECK(fixture.Scan().app0Parent == parent);

    // Other files beside it don't change that.
    fixture::WriteFolder(parent, {{"notes.txt", fixture::Bytes("mine")}});
    CHECK(fixture.Scan().app0Parent == parent);

    // An app0 folder beside it is in the way: the .zar gets a folder named after its serial.
    fixture::WriteFolder(parent, {{"app0/stray.txt", fixture::Bytes("x")}});
    const auto crowded = fixture.Scan();
    CHECK(crowded.app0Parent.empty());
    CHECK(HomeFor(crowded) == parent / "PPSA00132");
}

// "Install with AnyPS5" must never turn Games\Foo\app0.zar into Games\Foo\app0\app0.zar.
TEST(AnApp0ZarIsNeverMovedIntoAnApp0Folder) {
    FakeRelinker relinker;

    // Letter case: on Windows App0.zar is app0.zar and stays where it is. Elsewhere it
    // isn't the name AnyPS5 looks for, so it's moved, but into a folder named after its serial.
    {
        InstallFixture fixture;
        const auto parent = fixture.temp.Path() / "games" / "Dump";
        const auto archive = parent / "App0.zar";
        fixture::WriteZar(archive, SelfGame("PPSA00133"));
        const auto original = ReadBytes(archive);
        const auto game = fixture.Scan();
        const auto home = TargetIsWindows ? parent : parent / "PPSA00133";
        CHECK(game.app0Parent == (TargetIsWindows ? parent : std::filesystem::path{}));
        CHECK(HomeFor(game) == home);
        CHECK_EQ(fixture.Install(game, relinker).keptApp0, TargetIsWindows);
        CHECK(ReadBytes(home / "app0.zar") == original);
        // Not moved into an app0 folder. (On Windows the install's own app0 folder, for the
        // extracted executables, is there beside it and answers to "App0" too.)
        CHECK(!std::filesystem::exists(parent / "App0" / "App0.zar"));
        CHECK(!std::filesystem::exists(parent / "app0" / "app0.zar"));
        if (!TargetIsWindows) {
            CHECK(!std::filesystem::exists(parent / "App0"));
        }
        const auto installed = fixture.Scan();
        CHECK(installed.home == home);
        const auto removed = RemoveInstall(installed);
        CHECK(removed.leftovers.empty());
        CHECK(ReadBytes(archive) == original);
        CHECK(fixture.Scan().home.empty());
    }

    // Other files beside it (the player's own, or a run's devlog and temp0) stay where they are.
    {
        InstallFixture fixture;
        const auto parent = fixture.temp.Path() / "games" / "PPSA00134";
        const auto archive = parent / "app0.zar";
        fixture::WriteZar(archive, SelfGame("PPSA00134"));
        fixture::WriteFolder(parent, {{"notes.txt", fixture::Bytes("mine")}, {"devlog/run.txt", fixture::Bytes("log")}, {"temp0/cache.bin", fixture::Bytes("tmp")}});
        const auto original = ReadBytes(archive);
        const auto game = fixture.Scan();
        CHECK(game.app0Parent == parent);
        CHECK(HomeFor(game) == parent);
        CHECK(fixture.Install(game, relinker).keptApp0);
        CHECK(ReadBytes(archive) == original);
        CHECK(!std::filesystem::exists(parent / "app0" / "app0.zar"));
        CHECK_EQ(ReadText(parent / "notes.txt"), std::string("mine"));
        const auto removed = RemoveInstall(fixture.Scan());
        CHECK(removed.restored == archive);
        CHECK(removed.leftovers == (std::vector<std::string>{"devlog", "notes.txt", "temp0"}));
        CHECK(ReadBytes(archive) == original);
        CHECK_EQ(ReadText(parent / "notes.txt"), std::string("mine"));
        // And installing again after that removal keeps it in place too.
        CHECK(fixture.Install(fixture.Scan(), relinker).keptApp0);
        CHECK(ReadBytes(archive) == original);

        // An exe of that name that isn't the launcher's is never overwritten.
        RemoveInstall(fixture.Scan());
        fixture::WriteFolder(parent, {{ToUtf8(ExecutableIn(parent, "PPSA00134").filename()), fixture::Bytes("theirs")}});
        CHECK_THROWS(fixture.Install(fixture.Scan(), relinker));
        CHECK_EQ(ReadText(ExecutableIn(parent, "PPSA00134")), std::string("theirs"));
        CHECK(ReadBytes(archive) == original);
        CHECK(!std::filesystem::exists(parent / "app0"));
    }

    // Directly in the games folder: moved into a folder named after its serial, not app0.
    {
        InstallFixture fixture;
        const auto archive = fixture.temp.Path() / "games" / "app0.zar";
        fixture::WriteZar(archive, SelfGame("PPSA00135"));
        const auto original = ReadBytes(archive);
        const auto game = fixture.Scan();
        const auto home = fixture.temp.Path() / "games" / "PPSA00135";
        CHECK(game.app0Parent.empty());
        CHECK(HomeFor(game) == home);
        CHECK(!fixture.Install(game, relinker).keptApp0);
        CHECK(!std::filesystem::exists(archive));
        CHECK(ReadBytes(home / "app0.zar") == original);
        CHECK(!std::filesystem::exists(fixture.temp.Path() / "games" / "app0"));
        CHECK(RemoveInstall(fixture.Scan()).restored == archive);
        CHECK(ReadBytes(archive) == original);
    }
}

TEST(ZarInstallFailureLeavesTheArchiveWhereItWas) {
    InstallFixture fixture;
    auto tree = SelfGame("PPSA00106");
    tree["sce_module/libLocked.sprx"] = FromHex(golden::encrypted_load_hex);
    const auto archive = fixture.temp.Path() / "games" / "Locked.zar";
    fixture::WriteZar(archive, tree);
    FakeRelinker relinker;
    std::string message;
    try {
        fixture.Install(fixture.Scan(), relinker);
    } catch (const std::exception& failure) {
        message = failure.what();
    }
    CHECK(message.find("sce_module/libLocked.sprx") != std::string::npos);
    CHECK(message.find("looks encrypted") != std::string::npos);
    CHECK(std::filesystem::is_regular_file(archive));
    CHECK(!std::filesystem::exists(fixture.temp.Path() / "games" / "Locked"));
}

TEST(AFailedFirstInstallPutsTheFolderBack) {
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00101");
    FakeRelinker relinker;
    relinker.exitCode = 2;
    std::string message;
    try {
        fixture.Install(fixture.Scan(), relinker);
    } catch (const std::exception& failure) {
        message = failure.what();
    }
    CHECK(message.find("missing symbol sceFooBar") != std::string::npos);
    // As before the install: the files out of app0, nothing of the launcher's left.
    CHECK(std::filesystem::is_regular_file(home / "eboot.bin"));
    CHECK(!std::filesystem::exists(home / "app0"));
    CHECK(!std::filesystem::exists(home / InstallManifestName));
    CHECK(!std::filesystem::exists(ExecutableIn(home, "PPSA00101")));
    const auto game = fixture.Scan();
    CHECK(game.home.empty());
    relinker.exitCode = 0;
    CHECK(fixture.Install(game, relinker).complete);
}

TEST(AFailedFirstZarInstallPutsTheArchiveBack) {
    InstallFixture fixture;
    const auto archive = fixture.temp.Path() / "games" / "Game.zar";
    fixture::WriteZar(archive, SelfGame("PPSA00108"));
    const auto original = ReadBytes(archive);
    FakeRelinker relinker;
    relinker.exitCode = 2;
    CHECK_THROWS(fixture.Install(fixture.Scan(), relinker));
    CHECK(ReadBytes(archive) == original);
    CHECK(!std::filesystem::exists(fixture.temp.Path() / "games" / "Game"));
    relinker.exitCode = 0;
    CHECK(fixture.Install(fixture.Scan(), relinker).complete);
}

TEST(AFailedReinstallStaysSetUpAndCanBeRemoved) {
    InstallFixture fixture;
    const auto archive = fixture.temp.Path() / "games" / "Game.zar";
    fixture::WriteZar(archive, SelfGame("PPSA00109"));
    const auto original = ReadBytes(archive);
    const auto home = fixture.temp.Path() / "games" / "Game";
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    relinker.exitCode = 2;
    CHECK_THROWS(fixture.Install(fixture.Scan(), relinker));
    CHECK(!ReadInstallManifest(home).has_value());
    CHECK(ReadHomeManifest(home).has_value());
    const auto game = fixture.Scan();
    CHECK(game.home == home);
    RemoveInstall(game);
    CHECK(ReadBytes(archive) == original);
    CHECK(!std::filesystem::exists(home));
}

TEST(RunFilesDoNotBlockRemovingAnInstall) {
    // A run's anyps5-recipe.json beside the exe, and one an older set-up moved into app0.
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00107");
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    fixture::WriteFolder(home, {{"anyps5-recipe.json", fixture::Bytes("{}")}, {"anyps5-report.json", fixture::Bytes("{}")}});
    fixture::WriteFolder(home / "app0", {{"anyps5-recipe.json", fixture::Bytes("{}")}});
    const auto removed = RemoveInstall(fixture.Scan());
    CHECK(removed.restored == home);
    CHECK(removed.leftovers.empty());
    CHECK(!std::filesystem::exists(home / "anyps5-recipe.json"));
    CHECK(!std::filesystem::exists(home / "anyps5-report.json"));
    CHECK(!std::filesystem::exists(home / "app0"));

    // Set up again with a run file still beside the game: it isn't moved into app0.
    fixture::WriteFolder(home, {{"anyps5-recipe.json", fixture::Bytes("{}")}});
    fixture.Install(fixture.Scan(), relinker);
    CHECK(!std::filesystem::exists(home / "app0" / "anyps5-recipe.json"));
    CHECK(!std::filesystem::exists(home / "anyps5-recipe.json"));
}

TEST(ARunsTemp0DoesNotBlockRemovingAnInstall) {
    // The game's files came with a temp0 (from running them before they were set up), and
    // a run of the installed game made another beside app0: that one gives way.
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00111");
    fixture::WriteFolder(home, {{"temp0/old.bin", fixture::Bytes("before")}});
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    CHECK(std::filesystem::exists(home / "app0" / "temp0" / "old.bin"));
    fixture::WriteFolder(home, {{"temp0/new.bin", fixture::Bytes("run")}});
    const auto removed = RemoveInstall(fixture.Scan());
    CHECK(removed.leftovers.empty());
    CHECK(std::filesystem::exists(home / "temp0" / "old.bin"));
    CHECK(!std::filesystem::exists(home / "temp0" / "new.bin"));
    CHECK(!std::filesystem::exists(home / "app0"));
}

TEST(OtherFilesInTheWayStopRemovingAnInstall) {
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00112");
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    fixture::WriteFolder(home, {{"sce_sys/extra.bin", fixture::Bytes("mine")}});
    CHECK_THROWS(RemoveInstall(fixture.Scan()));
    CHECK(std::filesystem::exists(home / "app0" / "eboot.bin"));  // nothing moved
}

TEST(RemoveInstallPutsEverythingBack) {
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00107");
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    fixture::WriteFolder(home, {{"notes.txt", fixture::Bytes("mine")}});
    const auto removed = RemoveInstall(fixture.Scan());
    CHECK(removed.restored == home);
    CHECK(removed.leftovers == std::vector<std::string>{"notes.txt"});
    CHECK(launcher::ModuleKindOf(ReadBytes(home / "eboot.bin")) == launcher::ModuleKind::Elf);
    CHECK(std::filesystem::is_regular_file(home.parent_path() / "Game.originals.zip"));
    CHECK(!std::filesystem::exists(home / "sce_module" / "libGame.prx.guest.prx"));
    CHECK(!std::filesystem::exists(home / "app0"));
    CHECK(!std::filesystem::exists(ExecutableIn(home, "PPSA00107")));
    CHECK(!std::filesystem::exists(home / "relink.registry.json"));
    CHECK(!std::filesystem::exists(home / InstallManifestName));
    CHECK(fixture.Scan().home.empty());

    InstallFixture zar;
    const auto archive = zar.temp.Path() / "games" / "Game.zar";
    fixture::WriteZar(archive, SelfGame("PPSA00108"));
    const auto original = ReadBytes(archive);
    zar.Install(zar.Scan(), relinker);
    const auto restored = RemoveInstall(zar.Scan());
    CHECK(restored.restored == archive);
    CHECK(ReadBytes(archive) == original);
    CHECK(!std::filesystem::exists(zar.temp.Path() / "games" / "Game"));

    // The game made devlog and temp0 beside the exe: removal leaves the folder for them,
    // and installing again uses that folder instead of stopping on it.
    zar.Install(zar.Scan(), relinker);
    const auto zarHome = zar.temp.Path() / "games" / "Game";
    fixture::WriteFolder(zarHome, {{"devlog/run.txt", fixture::Bytes("log")}, {"temp0/cache.bin", fixture::Bytes("tmp")}});
    const auto kept = RemoveInstall(zar.Scan());
    CHECK(kept.leftovers == (std::vector<std::string>{"devlog", "temp0"}));
    CHECK(ReadBytes(archive) == original);
    const auto again = zar.Scan();
    CHECK(launcher::LeftoverHome(again));
    CHECK(zar.Install(again, relinker).complete);
    CHECK(ReadBytes(zarHome / "app0.zar") == original);
    CHECK_EQ(ReadText(zarHome / "devlog" / "run.txt"), std::string("log"));
    CHECK(zar.Scan().home == zarHome);

    // A folder holding something an install makes is still in the way.
    const auto removedAgain = RemoveInstall(zar.Scan());
    CHECK(removedAgain.restored == archive);
    fixture::WriteFolder(zarHome, {{"app0/stray.txt", fixture::Bytes("x")}});
    CHECK(!launcher::LeftoverHome(zar.Scan()));
    CHECK_THROWS(zar.Install(zar.Scan(), relinker));
    CHECK(std::filesystem::is_regular_file(archive));
}

// AnyPS5 makes devlog (the game's /devlog/app) and temp0 beside the exe: they're kept
// in the logs and the game's data between runs, so nothing is left in the game's folder.
TEST(DevlogAndTemp0AreNotLeftBesideTheGame) {
    InstallFixture fixture;
    const auto parent = fixture.temp.Path() / "games" / "PPSA00136";
    const auto archive = parent / "app0.zar";
    fixture::WriteZar(archive, SelfGame("PPSA00136"));
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    const auto& layout = fixture.layout;
    const auto devlog = layout.Logs("PPSA00136") / "devlog";
    const auto temp0 = layout.GameData("PPSA00136") / "temp0";

    // Left beside the exe by a run of an older launcher: moved away before the next run.
    // devlog only goes out: the run gets an empty one, and the logs' devlog stays where
    // it is (something holding a file in it open can't stop the start).
    fixture::WriteFolder(parent, {{"devlog/app/debug.log", fixture::Bytes("old log")}, {"temp0/cache.bin", fixture::Bytes("old cache")}});
    const auto plan = PrepareRun(fixture.Scan(), layout, {}, nullptr);
    CHECK(std::filesystem::is_directory(parent / "devlog"));
    CHECK(std::filesystem::is_empty(parent / "devlog"));
    CHECK_EQ(ReadText(devlog / "app" / "debug.log"), std::string("old log"));
    CHECK_EQ(ReadText(parent / "temp0" / "cache.bin"), std::string("old cache"));
    fixture::WriteFolder(parent, {{"devlog/app/debug.log", fixture::Bytes("new log")}});
    FinishRun(plan);
    CHECK(!std::filesystem::exists(parent / "devlog"));
    CHECK(!std::filesystem::exists(parent / "temp0"));
    CHECK_EQ(ReadText(devlog / "app" / "debug.log"), std::string("new log"));
    CHECK_EQ(ReadText(temp0 / "cache.bin"), std::string("old cache"));

    // Remove install leaves the folder as it was: only the .zar.
    const auto removed = RemoveInstall(fixture.Scan());
    CHECK(removed.leftovers.empty());
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(parent)) names.push_back(ToUtf8(entry.path().filename()));
    CHECK(names == (std::vector<std::string>{"app0.zar"}));

    // Before Remove install, old ones go where they're kept: devlog's files join the logs'.
    fixture.Install(fixture.Scan(), relinker);
    fixture::WriteFolder(parent, {{"devlog/app/other.log", fixture::Bytes("x")}, {"temp0/other.bin", fixture::Bytes("y")}});
    std::filesystem::remove_all(temp0);
    CHECK(PutAwayRunFolders(parent, layout, "PPSA00136") == (std::vector<std::string>{"temp0", "devlog"}));
    CHECK_EQ(ReadText(temp0 / "other.bin"), std::string("y"));
    CHECK(!std::filesystem::exists(parent / "devlog"));
    CHECK_EQ(ReadText(devlog / "app" / "other.log"), std::string("x"));
    CHECK_EQ(ReadText(devlog / "app" / "debug.log"), std::string("new log"));
    // A temp0 with files where it's kept already stays...
    fixture::WriteFolder(parent, {{"temp0/other.bin", fixture::Bytes("z")}});
    CHECK(PutAwayRunFolders(parent, layout, "PPSA00136").empty());
    CHECK_EQ(ReadText(parent / "temp0" / "other.bin"), std::string("z"));
    // ...and then the next run stops on it rather than mixing them.
    CHECK_THROWS(PrepareRun(fixture.Scan(), layout, {}, nullptr));
    CHECK(!HasSession(parent));
    CHECK_EQ(ReadText(devlog / "app" / "other.log"), std::string("x"));
}

TEST(InstalledDlcIsGivenToTheRunAndOutlivesRemoveInstall) {
    InstallFixture fixture;
    const auto folder = fixture.WriteConvertedGame("PPSA00138");
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    const auto entitlements = [&]() -> std::string {
        const auto plan = PrepareRun(fixture.Scan(), fixture.layout, {}, nullptr);
        MoveOutSession(folder);
        for (const auto& [name, value] : plan.environment) {
            if (name == "ANYPS5_ENTITLEMENTS") return value;
        }
        return {};
    };
    CHECK_EQ(entitlements(), std::string());
    const auto data = fixture.layout.GameData("PPSA00138");
    fixture::WriteFolder(data, {{"anyps5-entitlements.ini", fixture::Bytes("MINE")}});
    CHECK_EQ(entitlements(), ToUtf8(data / "anyps5-entitlements.ini"));

    const auto package = fixture.temp.Path() / "dlc.pkg";
    fixture::WriteDlcPackage(package);
    JobControl control;
    InstallDlc(package, folder, control);
    CHECK_EQ(fixture.Scan().dlc, 1);
    launcher::ScanResult known;
    known.games.push_back(fixture.Scan());
    CHECK(launcher::AffectsScan(folder / DlcListName, known, {}));
    CHECK(launcher::AffectsScan(folder / "addcont0", known, {}));
    CHECK(!launcher::AffectsScan(folder / "addcont0" / "data", known, {}));
    known.games.front().home.clear();  // not set up: its folder is the home to be
    CHECK(launcher::AffectsScan(known.games.front().location / DlcListName, known, {}));
    CHECK(launcher::AffectsScan(known.games.front().location / "addcont0", known, {}));
    CHECK_EQ(entitlements(), ToUtf8(data / RunEntitlementsName));
    const auto list = ReadText(data / RunEntitlementsName);
    CHECK(list.find("\nMINE=/nofiles0\nTESTGAME00000001=/addcont0\n") != std::string::npos);
    CHECK_EQ(ReadText(data / "anyps5-entitlements.ini"), std::string("MINE"));

    // Remove install keeps it beside the game's files, and the next install doesn't take it for one.
    const auto removed = RemoveInstall(fixture.Scan());
    CHECK_EQ(removed.dlc, 1);
    CHECK(removed.leftovers.empty());
    CHECK(std::filesystem::is_directory(folder / "addcont0"));
    fixture.Install(fixture.Scan(), relinker);
    CHECK(!std::filesystem::exists(folder / "app0" / "addcont0"));
    CHECK(!std::filesystem::exists(folder / "app0" / DlcListName));
    CHECK_EQ(ReadDlc(folder).size(), std::size_t{1});
}

TEST(TheGamesOwnCardWinsOverTheTitleList) {
    InstallFixture fixture;
    fixture.WriteConvertedGame("PPSA00137");
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    launcher::TitleEntry title;
    title.env = {{"ANYPS5_GPU", "Card A"}};
    const auto card = [&](const launcher::PcSettings& pc, const std::string& own) {
        launcher::GameSettings settings;
        settings.graphicsCard = own;
        const auto plan = PrepareRun(fixture.Scan(), fixture.layout, {}, &title, settings, pc);
        FinishRun(plan);
        std::string found;
        for (const auto& [name, value] : plan.environment) {
            if (name == "ANYPS5_GPU") found += value + ";";
        }
        return found;
    };
    launcher::PcSettings pc;
    CHECK_EQ(card(pc, ""), std::string("Card A;"));
    pc.graphicsCard = "Card B";
    CHECK_EQ(card(pc, ""), std::string("Card B;"));
    CHECK_EQ(card(pc, "Card C"), std::string("Card C;"));
    CHECK_EQ(card(pc, launcher::AutomaticCard), std::string());
}

TEST(OnlyTheLastRunLogsAreKept) {
    fixture::TempDir temp;
    const auto logs = temp.Path() / "logs";
    fixture::Tree tree{{"install.log", fixture::Bytes("x")}, {"devlog/app/debug.log", fixture::Bytes("x")}, {"2026-01-01_10-00-00-notes.txt", fixture::Bytes("x")}};
    const auto stamp = [](int run) { return "2026-01-01_10-00-" + std::to_string(10 + run); };
    for (int run = 0; run < 14; ++run) {
        tree[stamp(run) + ".log"] = fixture::Bytes("x");
        if (run % 2 == 0) tree[stamp(run) + ".report.json"] = fixture::Bytes("{}");
        if (run % 3 == 0) tree[stamp(run) + ".recipe.json"] = fixture::Bytes("{}");
    }
    fixture::WriteFolder(logs, tree);
    PruneRunLogs(logs / (stamp(1) + ".log"), 10);  // the run just ended, on a PC whose clock went back
    for (const auto& [name, bytes] : tree) {
        const bool old = name.starts_with(stamp(0)) || name.starts_with(stamp(2)) || name.starts_with(stamp(3));
        CHECK_EQ(std::filesystem::exists(logs / name), !old);
    }
    PruneRunLogs(temp.Path() / "nowhere" / "x.log", 10);  // no folder: nothing happens
}

// AnyPS5 keeps a game's own backups of its saves in _sd_backup beside the exe, and a
// save being written in _sd_transaction: they belong to the profile like _sd.
TEST(TheGamesOwnSaveBackupsStayWithTheProfile) {
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00106");
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    const auto game = fixture.Scan();
    auto layout = fixture.layout;
    const auto saves = layout.Saves("PPSA00106");

    // Nothing is made for them while the game hasn't made them.
    const auto first = PrepareRun(game, layout, {}, nullptr);
    CHECK(!std::filesystem::exists(home / "_sd_backup"));
    fixture::WriteFolder(home, {{"_sd_backup/SAVE0/save/data", fixture::Bytes("backup")}, {"_sd_transaction/publication.lock", fixture::Bytes("")}});
    FinishRun(first);
    CHECK(!std::filesystem::exists(home / "_sd_backup"));
    CHECK(!std::filesystem::exists(home / "_sd_transaction"));
    CHECK_EQ(ReadText(saves / "_sd_backup" / "SAVE0" / "save" / "data"), std::string("backup"));
    CHECK(std::filesystem::exists(saves / "_sd_transaction" / "publication.lock"));
    CHECK(!std::filesystem::exists(saves / "_sd_backup_tmp"));

    // Another profile doesn't see them; the first gets them back.
    layout.profile = "Second";
    const auto second = PrepareRun(game, layout, {}, nullptr);
    CHECK(!std::filesystem::exists(home / "_sd_backup"));
    FinishRun(second);
    layout.profile = fixture.layout.profile;
    const auto third = PrepareRun(game, layout, {}, nullptr);
    CHECK_EQ(ReadText(home / "_sd_backup" / "SAVE0" / "save" / "data"), std::string("backup"));
    CHECK(!std::filesystem::exists(saves / "_sd_backup"));
    FinishRun(third);
    // Kept with the saves in their backups too.
    JobControl control;
    const auto zip = BackUpSaves(layout, "PPSA00106", control);
    CHECK(ZipReader(zip).Find("_sd_backup/SAVE0/save/data") != nullptr);

    // Left beside the exe by an older launcher: the profile that plays next takes it.
    std::filesystem::remove_all(saves / "_sd_backup");
    fixture::WriteFolder(home, {{"_sd_backup/SAVE1/save/data", fixture::Bytes("old")}});
    const auto fourth = PrepareRun(game, layout, {}, nullptr);
    FinishRun(fourth);
    CHECK_EQ(ReadText(saves / "_sd_backup" / "SAVE1" / "save" / "data"), std::string("old"));
    CHECK(!std::filesystem::exists(home / "_sd_backup"));
}

// MergeTree adds a folder's files to another, the newer file winning, and deletes the source.
TEST(MergeTreeAddsFilesAndReplacesOnes) {
    fixture::TempDir temp;
    const auto source = temp.Path() / "run" / "devlog";
    const auto target = temp.Path() / "logs" / "devlog";
    fixture::WriteFolder(target, {{"app/debug.log", fixture::Bytes("old")}, {"app/kept.log", fixture::Bytes("kept")}, {"crash", fixture::Bytes("folder now")}});
    std::filesystem::remove(target / "crash");
    std::filesystem::create_directories(target / "crash" / "inner");
    fixture::WriteFolder(source, {{"app/debug.log", fixture::Bytes("new")}, {"app/sub/deep.log", fixture::Bytes("deep")}, {"crash", fixture::Bytes("file")}});
    MergeTree(source, target);
    CHECK(!std::filesystem::exists(source));
    CHECK_EQ(ReadText(target / "app" / "debug.log"), std::string("new"));
    CHECK_EQ(ReadText(target / "app" / "kept.log"), std::string("kept"));
    CHECK_EQ(ReadText(target / "app" / "sub" / "deep.log"), std::string("deep"));
    CHECK_EQ(ReadText(target / "crash"), std::string("file"));
    // Into a folder that isn't there yet.
    fixture::WriteFolder(source, {{"a.log", fixture::Bytes("a")}});
    MergeTree(source, temp.Path() / "fresh");
    CHECK_EQ(ReadText(temp.Path() / "fresh" / "a.log"), std::string("a"));
}

// What a move to another drive does: the copies have the dates of the originals.
TEST(CopiesKeepTheDatesOfTheFiles) {
    fixture::TempDir temp;
    const auto source = temp.Path() / "saves";
    const auto target = temp.Path() / "copy";
    fixture::WriteFolder(source, {{"_trophy/trophy00.1", fixture::Bytes("1")}, {"_sd/SAVE0/data", fixture::Bytes("new")}});
    const auto trophy = std::filesystem::last_write_time(source / "_trophy" / "trophy00.1") - std::chrono::hours(48);
    const auto save = trophy - std::chrono::hours(24);
    const auto folder = trophy + std::chrono::hours(1);
    std::filesystem::last_write_time(source / "_trophy" / "trophy00.1", trophy);
    std::filesystem::last_write_time(source / "_sd" / "SAVE0" / "data", save);
    // CopyDate sets the folder's: on Windows last_write_time can't.
    fixture::WriteFolder(temp.Path(), {{"dated", fixture::Bytes("x")}});
    std::filesystem::last_write_time(temp.Path() / "dated", folder);
    CHECK(CopyDate(temp.Path() / "dated", source / "_sd" / "SAVE0"));
    CHECK(std::filesystem::last_write_time(source / "_sd" / "SAVE0") == folder);
    std::error_code error;
    CopyTree(source, target, error);
    CHECK(!error);
    CHECK(HoldsCopyOf(target, source));
    CHECK(std::filesystem::last_write_time(target / "_trophy" / "trophy00.1") == trophy);
    CHECK(std::filesystem::last_write_time(target / "_sd" / "SAVE0" / "data") == save);
    CHECK(std::filesystem::last_write_time(target / "_sd" / "SAVE0") == folder);
    // One file, over an older one.
    fixture::WriteFolder(target, {{"_sd/SAVE0/data", fixture::Bytes("old")}});
    CopyTree(source / "_sd" / "SAVE0" / "data", target / "_sd" / "SAVE0" / "data", error);
    CHECK(!error);
    CHECK_EQ(ReadText(target / "_sd" / "SAVE0" / "data"), std::string("new"));
    CHECK(std::filesystem::last_write_time(target / "_sd" / "SAVE0" / "data") == save);
    CopyTree(source / "missing", target / "missing", error);
    CHECK(static_cast<bool>(error));
    // A read-only file takes a date too.
    const auto locked = target / "_trophy" / "trophy00.1";
    std::filesystem::permissions(locked, std::filesystem::perms::owner_write, std::filesystem::perm_options::remove);
    CHECK(CopyDate(temp.Path() / "dated", locked));
    CHECK(std::filesystem::last_write_time(locked) == folder);
    std::filesystem::permissions(locked, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
    CHECK(!CopyDate(source / "missing", locked));
}

#ifndef _WIN32
// The same through the moves themselves, where /dev/shm is another drive.
TEST(MovesToAnotherDriveKeepTheDates) {
    fixture::TempDir temp;
    std::error_code error;
    const std::filesystem::path other = "/dev/shm/launcher-tests-" + std::to_string(::getpid());
    if (!std::filesystem::create_directory(other, error)) return;
    const auto source = temp.Path() / "saves";
    const auto file = std::filesystem::path("_trophy") / "trophy00.1";
    fixture::WriteFolder(source, {{"_trophy/trophy00.1", fixture::Bytes("1")}});
    const auto time = std::filesystem::last_write_time(source / file) - std::chrono::hours(48);
    std::filesystem::last_write_time(source / file, time);
    MoveTree(source, other / "in");
    CHECK(!std::filesystem::exists(source));
    CHECK(std::filesystem::last_write_time(other / "in" / file) == time);
    MergeTree(other / "in", source);
    CHECK(!std::filesystem::exists(other / "in"));
    CHECK(std::filesystem::last_write_time(source / file) == time);
    std::filesystem::remove_all(other, error);
}
#endif

TEST(PlayMovesTheProfilesFoldersInAndBack) {
    InstallFixture fixture;
    const auto home = fixture.WriteConvertedGame("PPSA00105");
    FakeRelinker relinker;
    fixture.Install(fixture.Scan(), relinker);
    const auto game = fixture.Scan();
    fixture.title.env = {{"APS5_TITLE_SETTING", "7"}};
    const auto layout = fixture.layout;
    std::filesystem::create_directories(layout.Saves("PPSA00105") / "_sd");
    std::ofstream(layout.Saves("PPSA00105") / "_sd" / "slot.dat") << "save";

    const auto plan = PrepareRun(game, layout, {"25"}, &fixture.title);
    CHECK(plan.workingDirectory == home);
    CHECK(plan.executable == ExecutableIn(home, "PPSA00105"));
    CHECK_EQ(ReadText(home / "_sd" / "slot.dat"), std::string("save"));
    CHECK(!std::filesystem::exists(layout.Saves("PPSA00105") / "_sd"));
    for (const char* name : {"_sd_mem", "_trophy", "data", "download0", "temp0", "devlog"}) CHECK(std::filesystem::is_directory(home / name));
    CHECK(HasSession(home));
    CHECK(!HasAnyLink(fixture.temp.Path()));
    const auto env = [&](const std::string& name) {
        for (const auto& [key, value] : plan.environment) {
            if (key == name) return value;
        }
        return std::string("(unset)");
    };
    CHECK_EQ(env("ANYPS5_INPUT_CONFIG"), ToUtf8(layout.InputConfig()));
    CHECK_EQ(env("ANYPS5_LANGUAGE"), std::string("25"));
    CHECK_EQ(env("ANYPS5_ENTITLEMENTS"), std::string("(unset)"));
    CHECK_EQ(env("APS5_TITLE_SETTING"), std::string("7"));
    CHECK(std::filesystem::is_regular_file(layout.InputConfig()));
    CHECK_THROWS(PrepareRun(game, layout, {}, nullptr));  // already running

    std::ofstream(home / "_sd" / "new.dat") << "progress";
    std::ofstream(home / "_trophy" / "268435456_0.txt", std::ios::binary) << "1 2\n";
    FinishRun(plan);
    CHECK(!HasSession(home));
    for (const char* name : {"_sd", "_sd_mem", "_trophy", "data", "download0", "temp0", "devlog"}) CHECK(!std::filesystem::exists(home / name));
    CHECK_EQ(ReadText(layout.Saves("PPSA00105") / "_sd" / "new.dat"), std::string("progress"));
    CHECK_EQ(ReadText(layout.Trophies("PPSA00105") / "268435456_0.txt"), std::string("1 2\n"));

    // Another profile gets its own folders.
    fixture.layout.profile = "Second";
    const auto second = PrepareRun(game, fixture.layout, {}, nullptr);
    CHECK(!std::filesystem::exists(home / "_sd" / "slot.dat"));
    // The launcher stopped during the game: the next start moves them back.
    CHECK(MoveOutSession(home).size() == 7);
    CHECK(std::filesystem::is_directory(fixture.layout.Saves("PPSA00105") / "_sd"));
    CHECK_EQ(ReadText(layout.Saves("PPSA00105") / "_sd" / "slot.dat"), std::string("save"));

    // A move back to another drive copied a folder but couldn't delete it beside the
    // exe (the crashed game held a file): the next try only deletes that copy.
    const auto again = PrepareRun(game, layout, {}, nullptr);
    std::ofstream(home / "_sd_mem" / "mem.dat") << "memory";
    std::filesystem::copy(home / "_sd_mem", layout.Saves("PPSA00105") / "_sd_mem", std::filesystem::copy_options::recursive);
    CHECK(MoveOutSession(home).size() == 7);
    CHECK(!HasSession(home));
    CHECK(!std::filesystem::exists(home / "_sd_mem"));
    CHECK_EQ(ReadText(layout.Saves("PPSA00105") / "_sd_mem" / "mem.dat"), std::string("memory"));
    // A different folder there still stops it, and nothing is lost.
    PrepareRun(game, layout, {}, nullptr);
    std::ofstream(home / "_sd_mem" / "mem.dat") << "newer";
    std::filesystem::create_directories(layout.Saves("PPSA00105") / "_sd_mem");
    std::ofstream(layout.Saves("PPSA00105") / "_sd_mem" / "mem.dat") << "older";
    CHECK_THROWS(MoveOutSession(home));
    CHECK(HasSession(home));
    CHECK_EQ(ReadText(home / "_sd_mem" / "mem.dat"), std::string("newer"));
    std::filesystem::remove_all(layout.Saves("PPSA00105") / "_sd_mem");
    CHECK(MoveOutSession(home).size() == 1);
    CHECK_EQ(ReadText(layout.Saves("PPSA00105") / "_sd_mem" / "mem.dat"), std::string("newer"));
    (void)again;

    // A folder with files beside the exe that no profile put there is never touched.
    fixture::WriteFolder(home / "_trophy", {{"stray.txt", fixture::Bytes("x")}});
    CHECK_THROWS(PrepareRun(game, layout, {}, nullptr));
    CHECK(!HasSession(home));
    CHECK(std::filesystem::is_directory(layout.Saves("PPSA00105") / "_sd"));
    CHECK_EQ(ReadText(home / "_trophy" / "stray.txt"), std::string("x"));
}

TEST(EncryptedElfIsSpottedInTheListAndRefusedByInstall) {
    const auto encrypted = ElfWithSegment(RandomBytes(0x30000));
    const auto plain = ElfWithSegment(std::vector<std::uint8_t>(0x30000, 0x90));
    CHECK(ElfEncryption(encrypted).has_value());
    CHECK(ElfEncryption(encrypted)->starts_with("every load segment looks encrypted: segment 0 at 0x78"));
    CHECK(!ElfEncryption(plain).has_value());
    CHECK(!ElfEncryption(fixture::Elf64()).has_value());
    // As in unwrap_self.py: high-entropy data beside small plain code is taken for
    // compressed data, and only refused when the code itself looks encrypted.
    const std::vector<std::uint8_t> code(0x2000, 0x90);
    CHECK(!ElfEncryption(ElfWithSegments({{5, code}, {6, RandomBytes(0x30000)}})).has_value());
    const auto encryptedCode = ElfEncryption(ElfWithSegments({{5, RandomBytes(0x30000)}, {6, code}}));
    CHECK(encryptedCode.has_value());
    CHECK(encryptedCode->starts_with("most load bytes look encrypted: segment 0"));

    InstallFixture fixture;
    const auto home = fixture.temp.Path() / "games" / "Game";
    auto tree = fixture::Game("PPSA00120", "Encrypted");
    tree["eboot.bin"] = encrypted;
    fixture::WriteFolder(home, tree);
    const auto game = fixture.Scan();
    CHECK(game.executable.kind == ExecutableKind::ElfEncrypted);
    CHECK(game.executable.detail.find("looks encrypted") != std::string::npos);
    FakeRelinker relinker;
    std::string message;
    try {
        fixture.Install(game, relinker);
    } catch (const std::exception& failure) {
        message = failure.what();
    }
    CHECK(message.find("still encrypted: eboot.bin (every load segment looks encrypted") != std::string::npos);
    CHECK(relinker.arguments.empty());
    CHECK(std::filesystem::is_regular_file(home / "eboot.bin"));
    CHECK(!std::filesystem::exists(home / "app0"));

    // A module that is still encrypted stops a folder install and a .zar install.
    tree["eboot.bin"] = plain;
    tree["sce_module/libLocked.prx"] = encrypted;
    fixture::WriteFolder(home, tree);
    CHECK(fixture.Scan().executable.kind == ExecutableKind::Elf);
    message.clear();
    try {
        fixture.Install(fixture.Scan(), relinker);
    } catch (const std::exception& failure) {
        message = failure.what();
    }
    CHECK(message.find("sce_module/libLocked.prx") != std::string::npos);
    CHECK(!std::filesystem::exists(home / "app0"));

    InstallFixture zar;
    const auto archive = zar.temp.Path() / "games" / "Locked.zar";
    fixture::WriteZar(archive, tree);
    message.clear();
    try {
        zar.Install(zar.Scan(), relinker);
    } catch (const std::exception& failure) {
        message = failure.what();
    }
    CHECK(message.find("still encrypted: sce_module/libLocked.prx") != std::string::npos);
    CHECK(std::filesystem::is_regular_file(archive));
    CHECK(!std::filesystem::exists(zar.temp.Path() / "games" / "Locked"));
}

TEST(RunReportsAreMovedBesideTheLogAndSummarised) {
    fixture::TempDir temp;
    RunPlan plan;
    plan.reportSource = temp.Path() / "install" / "anyps5-report.json";
    plan.reportTarget = temp.Path() / "logs" / "2026-11-23_20-00-00.report.json";
    std::filesystem::create_directories(temp.Path() / "logs");
    fixture::WriteFolder(temp.Path() / "install", {{"anyps5-report.json", fixture::Bytes(R"({"run": {"exit": "crash", "stage": "first-draw", "seconds": 12.4},
        "stop": {"kind": "missing-function", "message": "sceFooBar is not implemented"}})")}});
    fixture::WriteFolder(temp.Path() / "install", {{"anyps5-recipe.json", fixture::Bytes("{}")}});
    const auto report = CollectRunReport(plan);
    CHECK(!std::filesystem::exists(temp.Path() / "install" / "anyps5-recipe.json"));
    CHECK(std::filesystem::exists(temp.Path() / "logs" / "2026-11-23_20-00-00.recipe.json"));
    CHECK(report.has_value());
    CHECK_EQ(report->summary, std::string("crash after 12 s, reached first-draw (missing-function: sceFooBar is not implemented)"));
    CHECK(!std::filesystem::exists(plan.reportSource));
    CHECK(std::filesystem::exists(plan.reportTarget));
    Layout layout{temp.Path(), temp.Path() / "library", "Player"};
    std::filesystem::create_directories(layout.Logs("PPSA00107"));
    std::filesystem::copy_file(plan.reportTarget, layout.Logs("PPSA00107") / "2026-11-23_20-00-00.report.json");
    fixture::WriteFolder(layout.Logs("PPSA00107"), {{"2026-11-24_08-00-00.report.json", fixture::Bytes(R"({"run": {"exit": "clean", "stage": "presents", "seconds": 600}, "stop": {"kind": "none"}})")}});
    const auto latest = LatestRunReport(layout, "PPSA00107");
    CHECK(latest.has_value());
    CHECK_EQ(latest->summary, std::string("clean after 600 s"));
    CHECK(!LatestRunReport(layout, "PPSA00108").has_value());
}

std::string Md5Hex(const std::vector<std::uint8_t>& bytes) {
    Md5 md5;
    md5.Update(bytes);
    return md5.HexDigest();
}

TEST(Md5MatchesTheReferenceValues) {
    CHECK_EQ(Md5Hex({}), std::string("d41d8cd98f00b204e9800998ecf8427e"));
    CHECK_EQ(Md5Hex(fixture::Bytes("abc")), std::string("900150983cd24fb0d6963f7d28e17f72"));
    CHECK_EQ(Md5Hex(fixture::Bytes("The quick brown fox jumps over the lazy dog")), std::string("9e107d9d372bb6826bd81d3542a419d6"));
    // Fed in uneven pieces, the result is the same.
    const auto data = RandomBytes(100000);
    Md5 pieces;
    for (std::size_t at = 0; at < data.size(); at += 777) pieces.Update(std::span(data).subspan(at, std::min<std::size_t>(777, data.size() - at)));
    CHECK_EQ(pieces.HexDigest(), Md5Hex(data));
}

TEST(ModuleFoldersAreFoundAndRelinkedWithoutATitleEntry) {
    InstallFixture fixture;
    const auto folder = fixture.WriteConvertedGame("PPSA00120");
    fixture.title = {};  // no tools/titles.json entry for this game
    fixture::WriteFolder(folder, {{"Media/Plugins/unity.sprx", fixture::Elf64()},
                                  {"Media/Plugins/readme.prx", fixture::Bytes("not a module")},
                                  {"Media/Data/level.bin", fixture::Bytes("data")},
                                  {"Engine/Bin/engine.prx", fixture::Elf64()},     // found when installing, not by the quick scan
                                  {"a/b/c/d/e/deep.prx", fixture::Elf64()}});  // deeper than anything looks
    const auto game = fixture.Scan();
    CHECK(game.moduleDirs == (std::vector<std::string>{"Media/Modules", "Media/Plugins"}));
    {
        FolderPackage package(game.location);
        CHECK(FindModuleDirectories(package) == (std::vector<std::string>{"Engine/Bin", "Media/Modules", "Media/Plugins"}));
    }

    FakeRelinker relinker;
    const auto manifest = fixture.Install(game, relinker);
    const auto& args = relinker.arguments;
    const auto has = [&](const std::string& folderName) {
        for (std::size_t index = 0; index + 1 < args.size(); ++index) {
            if (args[index] == "--module-dir" && args[index + 1] == folderName) return true;
        }
        return false;
    };
    CHECK(has("Media/Modules"));
    CHECK(has("Media/Plugins"));
    CHECK(has("Engine/Bin"));
    CHECK(!has("a/b/c/d/e"));
    CHECK(std::find(args.begin(), args.end(), "--skip-sce-module") == args.end());
    CHECK(std::filesystem::is_regular_file(folder / "app0" / "Media" / "Plugins" / "unity.sprx.guest.prx"));
    const auto installed = fixture.Scan();
    CHECK(ReinstallReason(installed, manifest, "abc123").empty());

    // An install from before the scan found these folders asks to be done again.
    auto older = manifest;
    older.arguments = {"--windows", "--rpath", "x"};
    CHECK_EQ(ReinstallReason(installed, older, "abc123"), std::string("the modules in Media/Modules weren't converted"));
}

// PPSA03671 keeps libcohtml.Prospero.prx and libRenoirCore.PS5.prx beside eboot.bin.
TEST(ModulesBesideEbootAreRelinkedWithModuleDirDot) {
    InstallFixture fixture;
    const auto folder = fixture.WriteConvertedGame("PPSA03671");
    fixture::WriteFolder(folder, {{"libcohtml.Prospero.prx", fixture::Elf64()},
                                  {"libRenoirCore.PS5.prx", fixture::Elf64()},
                                  {"dag", fixture::Bytes("data")},
                                  {"eboot.elf", fixture::Elf64()},     // the input: eboot.bin stays out
                                  {"tool.bin", fixture::Elf64()}});   // an ELF not named as a module
    const auto game = fixture.Scan();
    CHECK(game.moduleDirs == (std::vector<std::string>{".", "Media/Modules"}));
    CHECK_EQ(game.modules.elf, 5);  // sce_module 2, Media/Modules 1, beside eboot.bin 2
    CHECK_EQ(game.modules.self, 0);
    {
        FolderPackage package(game.location);
        CHECK(FindModuleDirectories(package) == (std::vector<std::string>{".", "Media/Modules"}));
    }

    FakeRelinker relinker;
    const auto manifest = fixture.Install(game, relinker);
    const auto& args = relinker.arguments;
    const auto has = [&](const std::string& option, const std::string& value) {
        for (std::size_t index = 0; index + 1 < args.size(); ++index) {
            if (args[index] == option && args[index + 1] == value) return true;
        }
        return false;
    };
    CHECK(has("--module-dir", "."));
    CHECK(has("--exclude-sce-module", "eboot.bin"));
    CHECK(has("--exclude-sce-module", "tool.bin"));
    CHECK(!has("--exclude-sce-module", "dag"));  // not ELF: the relinker leaves it alone anyway
    CHECK(std::find(relinker.modules.begin(), relinker.modules.end(), "libcohtml.Prospero.prx") != relinker.modules.end());
    CHECK(std::find(relinker.modules.begin(), relinker.modules.end(), "libRenoirCore.PS5.prx") != relinker.modules.end());
    CHECK(std::find(relinker.modules.begin(), relinker.modules.end(), "eboot.bin") == relinker.modules.end());
    const auto app0 = folder / "app0";
    CHECK(std::filesystem::is_regular_file(app0 / "libcohtml.Prospero.prx.guest.prx"));
    CHECK(std::filesystem::is_regular_file(app0 / "libRenoirCore.PS5.prx.guest.prx"));
    const auto installed = fixture.Scan();
    CHECK(ReinstallReason(installed, manifest, "abc123").empty());

    // Installed before the launcher looked beside eboot.bin: asks to be installed again.
    auto older = manifest;
    older.arguments = {"--windows", "--module-dir", "Media/Modules", "--rpath", "x"};
    CHECK_EQ(ReinstallReason(installed, older, "abc123"), std::string("the modules beside eboot.bin weren't converted"));

    // Remove install takes the guest modules beside eboot.bin away with the rest.
    RemoveInstall(installed);
    CHECK(!std::filesystem::exists(folder / "libcohtml.Prospero.prx.guest.prx"));
    CHECK(std::filesystem::is_regular_file(folder / "libcohtml.Prospero.prx"));
}

TEST(ZarInstallExtractsTheModulesBesideEboot) {
    InstallFixture fixture;
    auto tree = SelfGame("PPSA03671");
    tree["libcohtml.Prospero.prx"] = FromHex(golden::cases[1].selfHex);
    tree["libRenoirCore.PS5.prx"] = fixture::Elf64();
    tree["toc"] = fixture::Bytes("data");
    fixture::WriteZar(fixture.temp.Path() / "games" / "Game.zar", tree);
    const auto game = fixture.Scan();
    CHECK(game.moduleDirs == (std::vector<std::string>{".", "Media/Modules"}));
    CHECK_EQ(game.modules.self, 3);

    FakeRelinker relinker;
    const auto manifest = fixture.Install(game, relinker);
    const auto app0 = fixture.temp.Path() / "games" / "Game" / "app0";
    CHECK(launcher::ModuleKindOf(ReadBytes(app0 / "libcohtml.Prospero.prx")) == launcher::ModuleKind::Elf);
    CHECK(launcher::ModuleKindOf(ReadBytes(app0 / "libRenoirCore.PS5.prx")) == launcher::ModuleKind::Elf);
    CHECK(!std::filesystem::exists(app0 / "toc"));
    CHECK(!std::filesystem::exists(app0 / "eboot.bin"));  // only as eboot.elf
    CHECK_EQ(manifest.modules, 5);
    CHECK_EQ(manifest.unwrapped, 4);
    CHECK(std::find(relinker.modules.begin(), relinker.modules.end(), "libcohtml.Prospero.prx") != relinker.modules.end());
    CHECK(std::filesystem::is_regular_file(app0 / "libRenoirCore.PS5.prx.guest.prx"));
}

TEST(ConvertSelfAlsoConvertsTheModulesBesideEboot) {
    InstallFixture fixture;
    const auto folder = fixture.temp.Path() / "games" / "Game";
    auto tree = SelfGame("PPSA03671");
    tree["libcohtml.Prospero.prx"] = FromHex(golden::cases[1].selfHex);
    fixture::WriteFolder(folder, tree);
    FolderPackage package(folder);
    const auto zip = folder.parent_path() / "Game.originals.zip";
    JobControl control;
    const auto result = ConvertGameSelfFiles(folder, zip, ModuleFolders(FindModuleDirectories(package)), {}, control);
    CHECK(result.refused.empty());
    CHECK(result.eboot);
    CHECK_EQ(result.modules, 3);  // libSelf.sprx, plugin.prx and libcohtml.Prospero.prx
    CHECK(launcher::ModuleKindOf(ReadBytes(folder / "libcohtml.Prospero.prx")) == launcher::ModuleKind::Elf);
    CHECK_EQ(RestoreOriginals(folder, zip, control), 4);
    CHECK(launcher::ModuleKindOf(ReadBytes(folder / "libcohtml.Prospero.prx")) == launcher::ModuleKind::Self);
}

TEST(ConvertSelfZipsTheOriginalsThenConvertsInPlace) {
    InstallFixture fixture;
    const auto folder = fixture.temp.Path() / "games" / "Game";
    const auto zip = fixture.temp.Path() / "games" / "Game.originals.zip";
    auto tree = SelfGame("PPSA00110");
    tree["sce_module/libLocked.sprx"] = FromHex(golden::encrypted_load_hex);
    fixture::WriteFolder(folder, tree);
    fixture::WriteFolder(folder, {{"eboot.elf", fixture::Bytes("left by the old converter")}});

    const auto before = fixture.Scan();
    CHECK_EQ(before.modules.elf, 1);
    CHECK_EQ(before.modules.self, 3);  // eboot aside: libSelf, libLocked and Media/Modules/plugin
    {
        // Only the library's originals folder counts; a zip beside the game is ignored.
        const auto library = fixture.temp.Path() / "library";
        fixture::WriteFolder(fixture.temp.Path() / "games", {{"PPSA00110-01.000.000.originals.zip", fixture::Bytes("old")}});
        CHECK(OriginalsZipFor(before, library) == library / "originals" / "PPSA00110-01.000.000.originals.zip");
        std::filesystem::remove(fixture.temp.Path() / "games" / "PPSA00110-01.000.000.originals.zip");
    }

    JobControl control;
    const auto result = ConvertGameSelfFiles(folder, zip, ModuleFolders(ModuleDirectories(fixture.title)), {}, control);
    CHECK(result.eboot);
    CHECK_EQ(result.modules, 2);
    CHECK_EQ(result.refused.size(), std::size_t{1});
    CHECK(result.refused[0].starts_with("sce_module/libLocked.sprx: "));
    CHECK_EQ(control.Done(), control.Total());

    for (const auto* name : {"eboot.bin", "sce_module/libSelf.sprx", "Media/Modules/plugin.prx"}) {
        CHECK(launcher::ModuleKindOf(ReadBytes(folder / name)) == launcher::ModuleKind::Elf);
    }
    CHECK(ReadBytes(folder / "sce_module" / "libLocked.sprx") == FromHex(golden::encrypted_load_hex));
    CHECK(!std::filesystem::exists(folder / "eboot.elf"));
    for (const auto& entry : std::filesystem::recursive_directory_iterator(folder)) {
        const auto name = ToUtf8(entry.path().filename());
        CHECK(!name.ends_with(".self") && !name.ends_with(".tmp"));
    }

    {
        // Closed before the next conversion: Windows can't replace an open file.
        ZipReader reader(zip);
        std::vector<std::string> names;
        for (const auto& entry : reader.Entries()) names.push_back(entry.name);
        CHECK(names == (std::vector<std::string>{"eboot.bin", "sce_module/libSelf.sprx", "Media/Modules/plugin.prx", "MD5SUMS"}));
        CHECK(reader.ReadAll(*reader.Find("eboot.bin")) == FromHex(golden::cases[0].selfHex));
        const auto sums = reader.ReadAll(*reader.Find("MD5SUMS"));
        const std::string list(sums.begin(), sums.end());
        CHECK(list.find(Md5Hex(FromHex(golden::cases[1].selfHex)) + "  sce_module/libSelf.sprx\n") != std::string::npos);
        CHECK(list.find(Md5Hex(FromHex(golden::cases[0].selfHex)) + "  eboot.bin\n") != std::string::npos);
    }

    const auto after = fixture.Scan();
    CHECK(after.executable.kind == ExecutableKind::Elf);
    CHECK_EQ(after.modules.elf, 3);
    CHECK_EQ(after.modules.self, 1);

    // Converting again adds only what is new; the locked module is still refused.
    fixture::WriteFolder(folder, {{"sce_module/libLate.sprx", FromHex(golden::cases[1].selfHex)}});
    JobControl again;
    const auto second = ConvertGameSelfFiles(folder, zip, ModuleFolders(ModuleDirectories(fixture.title)), {}, again);
    CHECK(!second.eboot);
    CHECK_EQ(second.modules, 1);
    {
        ZipReader grown(zip);
        CHECK_EQ(grown.Entries().size(), std::size_t{5});
        CHECK(grown.ReadAll(*grown.Find("sce_module/libLate.sprx")) == FromHex(golden::cases[1].selfHex));
        CHECK(grown.ReadAll(*grown.Find("eboot.bin")) == FromHex(golden::cases[0].selfHex));
    }

    // Install refuses while one module is still SELF, then runs once it's gone.
    FakeRelinker relinker;
    CHECK_THROWS(fixture.Install(fixture.Scan(), relinker));
    std::filesystem::remove(folder / "sce_module" / "libLocked.sprx");
    const auto manifest = fixture.Install(fixture.Scan(), relinker);
    CHECK_EQ(manifest.modules, 4);
}

TEST(RestorePutsTheOriginalsBackOnlyWhenTheirMd5Matches) {
    fixture::TempDir temp;
    const auto folder = temp.Path() / "Game";
    const auto zip = temp.Path() / "Game.originals.zip";
    fixture::WriteFolder(folder, SelfGame("PPSA00111"));
    JobControl control;
    ConvertGameSelfFiles(folder, zip, ModuleFolders({"Media/Modules"}), {}, control);
    CHECK(launcher::ModuleKindOf(ReadBytes(folder / "eboot.bin")) == launcher::ModuleKind::Elf);

    // A damaged zip restores nothing.
    auto damaged = ReadBytes(zip);
    const auto copy = temp.Path() / "copy.zip";
    std::filesystem::copy_file(zip, copy);
    damaged[200] ^= 0xFF;
    std::ofstream(zip, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(damaged.data()), static_cast<std::streamsize>(damaged.size()));
    JobControl broken;
    CHECK_THROWS(RestoreOriginals(folder, zip, broken));
    CHECK(launcher::ModuleKindOf(ReadBytes(folder / "eboot.bin")) == launcher::ModuleKind::Elf);
    CHECK(std::filesystem::exists(zip));

    std::filesystem::remove(zip);
    std::filesystem::rename(copy, zip);
    JobControl restore;
    CHECK_EQ(RestoreOriginals(folder, zip, restore), 3);
    CHECK(ReadBytes(folder / "eboot.bin") == FromHex(golden::cases[0].selfHex));
    CHECK(ReadBytes(folder / "sce_module" / "libSelf.sprx") == FromHex(golden::cases[1].selfHex));
    CHECK(ReadBytes(folder / "Media" / "Modules" / "plugin.prx") == FromHex(golden::cases[2].selfHex));
    CHECK(!std::filesystem::exists(zip));
    CHECK(!std::filesystem::exists(folder / "eboot.bin.restore.tmp"));
}

TEST(OlderSelfBackupsMoveIntoTheZip) {
    fixture::TempDir temp;
    const auto folder = temp.Path() / "Game";
    const auto zip = temp.Path() / "Game.originals.zip";
    auto tree = SelfGame("PPSA00112");
    tree["eboot.bin"] = fixture::Elf64();
    tree["Media/Modules/plugin.prx"] = fixture::Elf64();
    tree["sce_module/libSelf.sprx"] = fixture::Elf64();
    tree["sce_module/libSelf.sprx.self"] = FromHex(golden::cases[1].selfHex);
    tree["sce_module/orphan.prx.self"] = fixture::Bytes("no module beside it");
    fixture::WriteFolder(folder, tree);
    JobControl control;
    const auto result = ConvertGameSelfFiles(folder, zip, ModuleFolders(), {}, control);
    CHECK_EQ(result.migrated, 1);
    CHECK_EQ(result.modules, 0);
    CHECK(!std::filesystem::exists(folder / "sce_module" / "libSelf.sprx.self"));
    CHECK(std::filesystem::exists(folder / "sce_module" / "orphan.prx.self"));
    {
        ZipReader reader(zip);
        CHECK(reader.ReadAll(*reader.Find("sce_module/libSelf.sprx")) == FromHex(golden::cases[1].selfHex));
    }
    JobControl restore;
    CHECK_EQ(RestoreOriginals(folder, zip, restore), 1);
    CHECK(ReadBytes(folder / "sce_module" / "libSelf.sprx") == FromHex(golden::cases[1].selfHex));

    // Nothing to do: no zip is made.
    fixture::TempDir clean;
    fixture::WriteFolder(clean.Path() / "Game", fixture::Game("PPSA00113", "Plain"));
    JobControl nothing;
    const auto none = ConvertGameSelfFiles(clean.Path() / "Game", clean.Path() / "Game.originals.zip", ModuleFolders(), {}, nothing);
    CHECK(!none.eboot && none.modules == 0 && none.migrated == 0);
    CHECK(!std::filesystem::exists(clean.Path() / "Game.originals.zip"));
}
