#include <fstream>
#include <iterator>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Archive.hpp"
#include "core/GameCheck.hpp"

#include <nlohmann/json.hpp>

using launcher::FileFinding;
using launcher::JobControl;

namespace {

std::vector<std::uint8_t> FileBytes(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

void WriteBytes(const std::filesystem::path& file, const std::vector<std::uint8_t>& bytes) {
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

bool Has(const std::vector<FileFinding>& findings, FileFinding::Kind kind, const std::string& path) {
    for (const auto& finding : findings) {
        if (finding.kind == kind && finding.path == path) return true;
    }
    return false;
}

}

TEST(AZarIsCheckedAgainstTheSha256InItsFooter) {
    fixture::TempDir temp;
    auto tree = fixture::Game("PPSA00140", "Checked");
    tree["Media/big.bin"] = std::vector<std::uint8_t>(3u << 20, 0x5a);  // more than one block of the archive
    fixture::WriteFolder(temp.Path() / "game", tree);
    const auto archive = temp.Path() / "game.zar";
    JobControl pack;
    launcher::PackFolderToZar(temp.Path() / "game", archive, pack);

    JobControl control;
    const auto good = launcher::CheckZar(archive, control);
    CHECK(good.archive);
    CHECK(good.problems.empty());
    CHECK_EQ(good.bytes, std::filesystem::file_size(archive));
    CHECK_EQ(control.Done(), control.Total());

    // One byte changed in the middle.
    auto bytes = FileBytes(archive);
    bytes[bytes.size() / 2] ^= 0x01;
    WriteBytes(archive, bytes);
    JobControl again;
    const auto changed = launcher::CheckZar(archive, again);
    CHECK_EQ(changed.problems.size(), std::size_t{1});
    CHECK(changed.problems[0].kind == FileFinding::Kind::ArchiveChanged);

    // Cut short: its end is no longer a footer.
    bytes.resize(bytes.size() - 100);
    WriteBytes(archive, bytes);
    JobControl cut;
    const auto damaged = launcher::CheckZar(archive, cut);
    CHECK(!damaged.problems.empty() && damaged.problems[0].kind == FileFinding::Kind::ArchiveDamaged);

    // Cancelling stops it.
    std::filesystem::remove(archive);
    JobControl repack;
    launcher::PackFolderToZar(temp.Path() / "game", archive, repack);
    JobControl cancelled;
    cancelled.Cancel();
    CHECK_THROWS(launcher::CheckZar(archive, cancelled));
}

TEST(AFolderIsReadThroughAndComparedWithItsLastCheck) {
    fixture::TempDir temp;
    const auto folder = temp.Path() / "PPSA00141";
    auto tree = fixture::Game("PPSA00141", "Fingerprinted");
    tree["sce_module/libgame.prx"] = fixture::Elf64();
    tree["desktop.ini"] = fixture::Bytes("[.ShellClassInfo]");  // the system's, not the game's
    fixture::WriteFolder(folder, tree);
    launcher::GameEntry game;
    game.location = folder;
    game.metadata.titleId = "PPSA00141";
    game.metadata.contentVersion = "01.002.000";
    const auto library = temp.Path() / "library";
    const auto prints = launcher::FingerprintFolderFor(game, library);
    CHECK(prints == library / "originals" / "PPSA00141");
    const auto print = prints / "PPSA00141_01.002.000_elf.json";
    const launcher::GameIdentity identity{"PPSA00141", "01.002.000"};

    JobControl first;
    const auto report = launcher::CheckFolder(folder, prints, identity, first);
    CHECK(!report.archive);
    CHECK(report.problems.empty());
    CHECK(report.firstCheck);
    CHECK(report.fingerprintSaved);
    CHECK(report.fingerprint == print);
    CHECK(report.changes.empty());
    CHECK_EQ(report.files, std::uint64_t{5});
    // What the fingerprint holds: the game, and each file, the executables marked.
    const auto saved = nlohmann::json::parse(std::ifstream(print));
    CHECK_EQ(saved["serial"].get<std::string>(), std::string("PPSA00141"));
    CHECK_EQ(saved["version"].get<std::string>(), std::string("01.002.000"));
    CHECK_EQ(saved["executables"]["elf"].get<int>(), 2);
    CHECK_EQ(saved["executables"]["self"].get<int>(), 0);
    CHECK_EQ(saved["files"]["eboot.bin"]["type"].get<std::string>(), std::string("elf"));
    CHECK_EQ(saved["files"]["sce_module/libgame.prx"]["type"].get<std::string>(), std::string("elf"));
    CHECK(!saved["files"]["Media/data.bin"].contains("type"));
    CHECK(!saved["files"].contains("desktop.ini"));

    // Nothing changed: nothing to report.
    JobControl same;
    const auto unchanged = launcher::CheckFolder(folder, prints, identity, same);
    CHECK(!unchanged.firstCheck);
    CHECK(unchanged.lastCheck.has_value());
    CHECK(unchanged.changes.empty());

    // A file changed, one gone, one new; desktop.ini changing is no change.
    fixture::WriteFolder(folder, {{"Media/data.bin", fixture::Bytes("payload, changed")}, {"Media/new.bin", fixture::Bytes("new")},
                                  {"desktop.ini", fixture::Bytes("[.ShellClassInfo]\nIconResource=x")}});
    std::filesystem::remove(folder / "sce_sys" / "icon0.png");
    JobControl later;
    const auto changed = launcher::CheckFolder(folder, prints, identity, later);
    CHECK_EQ(changed.changes.size(), std::size_t{3});
    CHECK(Has(changed.changes, FileFinding::Kind::Changed, "Media/data.bin"));
    CHECK(Has(changed.changes, FileFinding::Kind::Missing, "sce_sys/icon0.png"));
    CHECK(Has(changed.changes, FileFinding::Kind::Added, "Media/new.bin"));
    // ...and the next check compares with that one.
    JobControl after;
    CHECK(launcher::CheckFolder(folder, prints, identity, after).changes.empty());

    // A SELF eboot: the SELF files get a fingerprint of their own, the ELF one stays.
    fixture::WriteFolder(folder, {{"eboot.bin", fixture::Self()}});
    JobControl self;
    const auto selfReport = launcher::CheckFolder(folder, prints, identity, self);
    CHECK(selfReport.firstCheck);
    CHECK(selfReport.fingerprint == prints / "PPSA00141_01.002.000_self.json");
    CHECK(std::filesystem::exists(print));
    const auto selfSaved = nlohmann::json::parse(std::ifstream(selfReport.fingerprint));
    CHECK_EQ(selfSaved["executables"]["self"].get<int>(), 1);
    CHECK_EQ(selfSaved["files"]["eboot.bin"]["type"].get<std::string>(), std::string("self"));
}

TEST(AFolderCheckFindsBrokenExecutables) {
    fixture::TempDir temp;
    const auto folder = temp.Path() / "broken";
    fixture::WriteFolder(folder, {{"sce_module/libgame.prx", fixture::Bytes("not a module at all")},
                                  {"sce_module/libgame.prx.self.bak", fixture::Bytes("a backup, left alone")},
                                  {"Media/data.bin", fixture::Bytes("payload")}});
    JobControl control;
    const auto report = launcher::CheckFolder(folder, temp.Path() / "prints", {}, control);
    CHECK(Has(report.problems, FileFinding::Kind::NoEboot, "eboot.bin"));
    CHECK(Has(report.problems, FileFinding::Kind::NoParam, "sce_sys"));
    CHECK(Has(report.problems, FileFinding::Kind::NotExecutable, "sce_module/libgame.prx"));
    CHECK_EQ(report.problems.size(), std::size_t{3});

    // A SELF eboot is fine as it is.
    fixture::WriteFolder(folder, {{"eboot.bin", fixture::Self()}, {"sce_sys/param.sfo", fixture::Bytes("sfo")}, {"sce_module/libgame.prx", fixture::Elf64()}});
    JobControl again;
    CHECK(launcher::CheckFolder(folder, temp.Path() / "prints", {}, again).problems.empty());
}

TEST(AZarsFilesAreFingerprintedLikeAFoldersOnRequest) {
    fixture::TempDir temp;
    auto tree = fixture::Game("PPSA00142", "Both Ways");
    tree["sce_module/libgame.prx"] = fixture::Self();
    const auto folder = temp.Path() / "PPSA00142";
    fixture::WriteFolder(folder, tree);
    // Inside one top folder, as many .zar files are.
    const auto archive = temp.Path() / "PPSA00142.zar";
    fixture::WriteZar(archive, fixture::Prefixed(tree, "Inner Name/"));
    const auto prints = temp.Path() / "library" / "originals" / "PPSA00142";
    const launcher::GameIdentity identity{"PPSA00142", "01.000.000"};

    JobControl fromZar;
    const auto zar = launcher::FingerprintZar(archive, "Inner Name/", prints, identity, fromZar);
    CHECK(zar.zarContents);
    CHECK(zar.firstCheck);
    CHECK(zar.problems.empty());
    CHECK_EQ(zar.files, std::uint64_t{5});
    CHECK(zar.fingerprint == prints / "PPSA00142_01.000.000_self.json");
    CHECK_EQ(fromZar.Done(), fromZar.Total());
    const auto saved = nlohmann::json::parse(std::ifstream(zar.fingerprint));
    CHECK(!saved.contains("location"));
    CHECK_EQ(saved["files"]["sce_module/libgame.prx"]["type"].get<std::string>(), std::string("self"));

    // The folder with the same files compares with the .zar's fingerprint: nothing changed.
    JobControl fromFolder;
    const auto same = launcher::CheckFolder(folder, prints, identity, fromFolder);
    CHECK(!same.firstCheck);
    CHECK(same.changes.empty());
    fixture::WriteFolder(folder, {{"Media/data.bin", fixture::Bytes("not the same")}});
    JobControl changed;
    CHECK(Has(launcher::CheckFolder(folder, prints, identity, changed).changes, FileFinding::Kind::Changed, "Media/data.bin"));
}
