#include "core/GameCheck.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <system_error>

#include <nlohmann/json.hpp>

#include "core/Encryption.hpp"
#include "core/FileOps.hpp"
#include "core/Modules.hpp"
#include "core/Package.hpp"
#include "core/PatchInfo.hpp"
#include "core/PkgCrypto.hpp"
#include "core/Utf8.hpp"

namespace launcher {

namespace {

constexpr std::size_t ChunkSize = 4u << 20;

std::string HexOf(const Digest& digest) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (const auto byte : digest) {
        text += digits[byte >> 4];
        text += digits[byte & 15];
    }
    return text;
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// Files the system's file browsers drop into folders: not the game's.
bool IsShellFile(const std::string& name) {
    const auto low = Lower(name);
    return low == "desktop.ini" || low == "thumbs.db" || low == ".ds_store";
}

bool IsModuleName(const std::string& name) {
    const auto low = Lower(name);
    return low.ends_with(".prx") || low.ends_with(".sprx") || low.ends_with(".suprx");
}

std::uint64_t BigEndian(const std::uint8_t* p, int bytes) {
    std::uint64_t value = 0;
    for (int i = 0; i < bytes; ++i) value = (value << 8) | p[i];
    return value;
}

// ZArchive's footer, the file's last bytes: six (offset, size) pairs, the SHA-256,
// the total size, the version and the magic, all big-endian.
constexpr std::size_t FooterSize = 16 * 6 + 32 + 8 + 4 + 4;
constexpr std::size_t FooterHashAt = 16 * 6;
constexpr std::uint32_t ZarMagic = 0x169f52d6;
constexpr std::uint32_t ZarVersion = 0x61bf3a01;

struct FileRead {
    Digest digest{};
    std::uint64_t size = 0;
    std::array<std::uint8_t, 4> head{};
    std::size_t headSize = 0;
    std::string error;  // empty when it read to the end
};

FileRead ReadWhole(const std::filesystem::path& path, std::uint64_t expected, std::vector<std::uint8_t>& buffer, JobControl& control) {
    FileRead result;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        result.error = "can't be opened";
        return result;
    }
    Sha256Stream sha;
    while (true) {
        ThrowIfCancelled(control);
        stream.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
        const auto got = static_cast<std::size_t>(stream.gcount());
        if (got > 0) {
            if (result.size == 0) {
                result.headSize = std::min<std::size_t>(got, result.head.size());
                std::memcpy(result.head.data(), buffer.data(), result.headSize);
            }
            sha.Update(std::span(buffer.data(), got));
            result.size += got;
            control.Advance(got);
        }
        if (got < buffer.size()) break;
    }
    if (stream.bad() || result.size < expected) {
        result.error = "read stops after " + std::to_string(result.size) + " of " + std::to_string(expected) + " bytes";
    }
    result.digest = sha.Finish();
    return result;
}

// An ELF's code still encrypted: the reason, read straight from the file.
std::optional<std::string> EncryptedElf(const std::filesystem::path& path, std::uint64_t size) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return std::nullopt;
    const RangeReader read = [&stream](std::uint64_t offset, std::uint64_t length) {
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
        stream.clear();
        stream.seekg(static_cast<std::streamoff>(offset));
        stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(length));
        bytes.resize(static_cast<std::size_t>(stream.gcount()));
        return bytes;
    };
    return ElfEncryption(size, read);
}

struct Fingerprint {
    std::optional<std::int64_t> taken;
    std::map<std::string, std::pair<std::uint64_t, std::string>> files;  // path -> size, SHA-256
    std::map<std::string, std::string> types;                           // path -> "elf" or "self"
};

std::optional<Fingerprint> LoadFingerprint(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) return std::nullopt;
    const auto document = nlohmann::json::parse(stream, nullptr, false);
    if (!document.is_object() || !document.contains("files") || !document["files"].is_object()) return std::nullopt;
    Fingerprint result;
    if (document.contains("checked") && document["checked"].is_number_integer()) result.taken = document["checked"].get<std::int64_t>();
    for (const auto& [path, entry] : document["files"].items()) {
        if (!entry.is_object() || !entry.contains("size") || !entry.contains("sha256") || !entry["size"].is_number_unsigned() || !entry["sha256"].is_string()) continue;
        result.files[path] = {entry["size"].get<std::uint64_t>(), entry["sha256"].get<std::string>()};
    }
    return result;
}

}

namespace {

std::string SafeName(std::string text) {
    for (auto& c : text) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-' && c != '_') c = '_';
    }
    return text;
}

}

std::filesystem::path FingerprintFolderFor(const GameEntry& game, const std::filesystem::path& library) {
    return library / "originals" / FromUtf8(SafeName(game.metadata.titleId.empty() ? ToUtf8(game.location.filename()) : game.metadata.titleId));
}

std::string FingerprintName(const GameIdentity& identity, bool anySelf) {
    std::string name = SafeName(identity.serial.empty() ? std::string("game") : identity.serial);
    if (!identity.version.empty()) name += "_" + SafeName(identity.version);
    return name + (anySelf ? "_self.json" : "_elf.json");
}

GameCheckReport CheckZar(const std::filesystem::path& archive, JobControl& control, bool setTotal) {
    GameCheckReport report;
    report.archive = true;
    report.files = 1;
    std::error_code error;
    const auto size = std::filesystem::file_size(archive, error);
    if (error) {
        report.problems.push_back({FileFinding::Kind::Unreadable, "", "can't be opened"});
        return report;
    }
    if (setTotal) control.SetTotal(size);
    std::ifstream stream(archive, std::ios::binary);
    if (!stream) {
        report.problems.push_back({FileFinding::Kind::Unreadable, "", "can't be opened"});
        return report;
    }
    if (size < FooterSize) {
        report.problems.push_back({FileFinding::Kind::ArchiveDamaged, "", "too short to be a .zar"});
        return report;
    }
    std::array<std::uint8_t, FooterSize> footer{};
    stream.seekg(static_cast<std::streamoff>(size - FooterSize));
    stream.read(reinterpret_cast<char*>(footer.data()), static_cast<std::streamsize>(footer.size()));
    if (stream.gcount() != static_cast<std::streamsize>(footer.size())) {
        report.problems.push_back({FileFinding::Kind::Unreadable, "", "its end can't be read"});
        return report;
    }
    const auto magic = static_cast<std::uint32_t>(BigEndian(&footer[FooterSize - 4], 4));
    const auto version = static_cast<std::uint32_t>(BigEndian(&footer[FooterSize - 8], 4));
    const auto total = BigEndian(&footer[FooterSize - 16], 8);
    if (magic != ZarMagic) {
        report.problems.push_back({FileFinding::Kind::ArchiveDamaged, "", "its end isn't a .zar's"});
        return report;
    }
    if (version != ZarVersion) {
        report.problems.push_back({FileFinding::Kind::ArchiveDamaged, "", "a .zar version this launcher doesn't know"});
        return report;
    }
    if (total != size) {
        report.problems.push_back({FileFinding::Kind::ArchiveDamaged, "",
                                   "the .zar says it is " + std::to_string(total) + " bytes but the file is " + std::to_string(size)});
        return report;
    }
    Digest stored{};
    std::memcpy(stored.data(), &footer[FooterHashAt], stored.size());

    // Everything before the footer, then the footer with its hash set to zero: what
    // ZArchive hashed when it wrote the file.
    Sha256Stream sha;
    std::vector<std::uint8_t> buffer(ChunkSize);
    stream.clear();
    stream.seekg(0);
    std::uint64_t left = size - FooterSize;
    while (left > 0) {
        ThrowIfCancelled(control);
        const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buffer.size()));
        stream.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(want));
        const auto got = static_cast<std::size_t>(stream.gcount());
        sha.Update(std::span(buffer.data(), got));
        control.Advance(got);
        report.bytes += got;
        left -= got;
        if (got < want) {
            report.problems.push_back({FileFinding::Kind::Unreadable, "", "read stops after " + std::to_string(size - FooterSize - left) + " of " + std::to_string(size) + " bytes"});
            return report;
        }
    }
    std::memset(&footer[FooterHashAt], 0, stored.size());
    sha.Update(footer);
    control.Advance(footer.size());
    report.bytes += footer.size();
    if (sha.Finish() != stored) report.problems.push_back({FileFinding::Kind::ArchiveChanged, "", ""});
    return report;
}

namespace {

// A game's files, wherever they are: a folder, or inside a .zar.
struct GameFiles {
    std::vector<std::pair<std::string, std::uint64_t>> files;  // path with /, size; sorted
    std::function<FileRead(const std::string& relative, std::uint64_t size, std::vector<std::uint8_t>& buffer)> read;
    std::function<std::optional<std::string>(const std::string& relative, std::uint64_t size)> encrypted;
};

// Every file read to its end, the executables looked at on the way, then compared
// with the fingerprint of the files in the same state (SELF, or all ELF) and saved.
GameCheckReport TakeFingerprint(const GameFiles& game, const std::filesystem::path& fingerprints, const GameIdentity& identity, JobControl& control) {
    GameCheckReport report;
    std::vector<std::uint8_t> buffer(ChunkSize);
    Fingerprint now;
    bool unreadable = false;
    bool eboot = false;
    bool param = false;
    for (const auto& [relative, size] : game.files) {
        ThrowIfCancelled(control);
        const auto read = game.read(relative, size, buffer);
        ++report.files;
        report.bytes += read.size;
        if (!read.error.empty()) {
            report.problems.push_back({FileFinding::Kind::Unreadable, relative, read.error});
            unreadable = true;
            continue;
        }
        now.files[relative] = {read.size, HexOf(read.digest)};
        const auto name = relative.substr(relative.find_last_of('/') + 1);
        const auto low = Lower(relative);
        const bool isEboot = low == "eboot.bin";
        if (low == "sce_sys/param.json" || low == "sce_sys/param.sfo") param = true;
        if (!isEboot && (!IsModuleName(name) || IsSelfBackup(name) || IsGuestModule(name))) continue;
        if (isEboot) eboot = true;
        const auto kind = ModuleKindOf(std::span(read.head.data(), read.headSize));
        if (kind == ModuleKind::Self) now.types[relative] = "self";
        if (kind == ModuleKind::Elf) now.types[relative] = "elf";
        if (kind == ModuleKind::NotModule) {
            report.problems.push_back({FileFinding::Kind::NotExecutable, relative, ""});
        } else if (kind == ModuleKind::Elf) {
            if (const auto reason = game.encrypted(relative, read.size)) report.problems.push_back({FileFinding::Kind::StillEncrypted, relative, *reason});
        }
    }
    if (!eboot) report.problems.push_back({FileFinding::Kind::NoEboot, "eboot.bin", ""});
    if (!param) report.problems.push_back({FileFinding::Kind::NoParam, "sce_sys", ""});
    // What changed since the last check of the files in the same state: SELF, or all ELF.
    const bool anySelf = std::any_of(now.types.begin(), now.types.end(), [](const auto& entry) { return entry.second == "self"; });
    const auto fingerprint = fingerprints / FromUtf8(FingerprintName(identity, anySelf));
    report.fingerprint = fingerprint;
    const auto before = LoadFingerprint(fingerprint);
    report.firstCheck = !before.has_value();
    if (before) {
        report.lastCheck = before->taken;
        for (const auto& [path, entry] : before->files) {
            const auto found = now.files.find(path);
            const bool unread = std::any_of(report.problems.begin(), report.problems.end(),
                                            [&](const FileFinding& finding) { return finding.kind == FileFinding::Kind::Unreadable && finding.path == path; });
            if (unread) continue;  // listed as unreadable already
            if (found == now.files.end()) report.changes.push_back({FileFinding::Kind::Missing, path, ""});
            else if (found->second != entry) report.changes.push_back({FileFinding::Kind::Changed, path, ""});
        }
        for (const auto& [path, entry] : now.files) {
            if (!before->files.contains(path)) report.changes.push_back({FileFinding::Kind::Added, path, ""});
        }
    }

    // The new fingerprint, unless a file couldn't be read: then the old one stays, so
    // the next check still compares with every file as it was.
    if (!unreadable) {
        nlohmann::json document;
        document["serial"] = identity.serial;
        document["version"] = identity.version;
        document["checked"] = UnixNow();
        // eboot.bin and the modules: how many are ELF and how many still SELF.
        const auto count = [&](const char* type) {
            return std::count_if(now.types.begin(), now.types.end(), [&](const auto& entry) { return entry.second == type; });
        };
        document["executables"] = {{"elf", count("elf")}, {"self", count("self")}};
        auto& list = document["files"] = nlohmann::json::object();
        for (const auto& [path, entry] : now.files) {
            auto& file = list[path] = {{"size", entry.first}, {"sha256", entry.second}};
            if (const auto type = now.types.find(path); type != now.types.end()) file["type"] = type->second;
        }
        std::error_code error;
        std::filesystem::create_directories(fingerprint.parent_path(), error);
        WriteFileAtomically(fingerprint, document.dump(1));
        report.fingerprintSaved = true;
    }
    return report;
}

}

GameCheckReport CheckFolder(const std::filesystem::path& folder, const std::filesystem::path& fingerprints, const GameIdentity& identity, JobControl& control) {

    // The game's files, with their sizes for the progress.
    std::vector<std::pair<std::string, std::uint64_t>> files;
    std::uint64_t total = 0;
    std::error_code error;
    for (auto it = std::filesystem::recursive_directory_iterator(folder, std::filesystem::directory_options::skip_permission_denied, error);
         !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
        ThrowIfCancelled(control);
        std::error_code statusError;
        if (it->is_symlink(statusError)) {
            if (it->is_directory(statusError)) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(statusError)) continue;
        auto relative = ToUtf8(it->path().lexically_relative(folder));
        std::replace(relative.begin(), relative.end(), '\\', '/');
        if (IsShellFile(ToUtf8(it->path().filename()))) continue;
        const auto size = it->file_size(statusError);
        files.emplace_back(relative, statusError ? 0 : size);
        total += statusError ? 0 : size;
    }
    if (error) throw std::system_error(error, "cannot list " + ToUtf8(folder));
    std::sort(files.begin(), files.end());
    control.SetTotal(total);

    GameFiles game{std::move(files), {}, {}};
    game.read = [&](const std::string& relative, std::uint64_t size, std::vector<std::uint8_t>& buffer) {
        return ReadWhole(folder / FromUtf8(relative), size, buffer, control);
    };
    game.encrypted = [&](const std::string& relative, std::uint64_t size) { return EncryptedElf(folder / FromUtf8(relative), size); };
    return TakeFingerprint(game, fingerprints, identity, control);
}

GameCheckReport FingerprintZar(const std::filesystem::path& archivePath, std::string_view innerPrefix, const std::filesystem::path& fingerprints,
                               const GameIdentity& identity, JobControl& control) {
    const auto archive = ZarArchive::Open(archivePath);
    std::string root(innerPrefix);
    while (!root.empty() && root.back() == '/') root.pop_back();
    const std::string lead = root.empty() ? std::string() : root + "/";

    // The files under the game's root in the .zar, named as they would be in a folder.
    GameFiles game;
    std::uint64_t total = 0;
    std::vector<std::string> pending{root};
    while (!pending.empty()) {
        ThrowIfCancelled(control);
        const auto directory = pending.back();
        pending.pop_back();
        for (const auto& entry : archive->List(directory)) {
            const auto path = directory.empty() ? entry.name : directory + "/" + entry.name;
            if (entry.isDirectory) {
                pending.push_back(path);
            } else if (!IsShellFile(entry.name)) {
                game.files.emplace_back(path.substr(lead.size()), entry.size);
                total += entry.size;
            }
        }
    }
    std::sort(game.files.begin(), game.files.end());
    control.SetTotal(total);

    game.read = [&](const std::string& relative, std::uint64_t size, std::vector<std::uint8_t>&) {
        FileRead result;
        Sha256Stream sha;
        for (std::uint64_t offset = 0; offset < size;) {
            ThrowIfCancelled(control);
            const auto amount = std::min<std::uint64_t>(size - offset, ChunkSize);
            const auto bytes = archive->ReadRange(lead + relative, offset, amount);
            if (offset == 0) {
                result.headSize = std::min<std::size_t>(bytes.size(), result.head.size());
                std::memcpy(result.head.data(), bytes.data(), result.headSize);
            }
            sha.Update(bytes);
            result.size += bytes.size();
            control.Advance(bytes.size());
            if (bytes.size() != amount) {
                result.error = "read stops after " + std::to_string(result.size) + " of " + std::to_string(size) + " bytes";
                break;
            }
            offset += amount;
        }
        result.digest = sha.Finish();
        return result;
    };
    game.encrypted = [&](const std::string& relative, std::uint64_t size) {
        const RangeReader read = [&](std::uint64_t offset, std::uint64_t length) { return archive->ReadRange(lead + relative, offset, length); };
        return ElfEncryption(size, read);
    };
    auto report = TakeFingerprint(game, fingerprints, identity, control);
    report.zarContents = true;
    return report;
}

GameCheckReport CheckGameFiles(const GameEntry& game, const std::filesystem::path& library, JobControl& control) {
    if (game.format == PackageFormat::Zar) return CheckZar(game.location, control);
    return CheckFolder(game.location, FingerprintFolderFor(game, library), {game.metadata.titleId, game.metadata.contentVersion}, control);
}

}
