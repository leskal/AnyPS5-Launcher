#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Job.hpp"
#include "core/Scanner.hpp"

// Checking a game's files: is everything still there and readable, unchanged?
//
// A .zar carries a SHA-256 of all of itself in its footer (ZArchive writes it), so its
// check is exact: any changed or damaged byte shows. A game folder has no such sum:
// every file is read to the end, eboot.bin, sce_sys and the modules are looked at, and
// a fingerprint is kept beside the originals zips, in the library's originals folder
// (never in the game), so the next check lists what changed since. The fingerprint,
// originals\<serial>\<serial>_<version>_<self|elf>.json, holds the game's serial and
// version and each file's size and SHA-256, with "elf" or "self" for eboot.bin and
// the modules. The name ends in self while any of them is still SELF, elf once all are
// ELF: a game's SELF and ELF files each keep their own fingerprint.

namespace launcher {

struct FileFinding {
    enum class Kind {
        ArchiveDamaged,   // the .zar's footer can't be read: detail says why
        ArchiveChanged,   // the .zar's SHA-256 isn't the one in its footer
        Unreadable,       // path couldn't be read to its end: detail says where
        NoEboot,          // no eboot.bin
        NotExecutable,    // path should be an ELF or SELF and isn't
        StillEncrypted,   // path is an ELF whose code is still encrypted: detail says why
        NoParam,          // no sce_sys/param.json or sce_sys/param.sfo
        Missing,          // path was there at the last check and is gone
        Changed,          // path's contents changed since the last check
        Added,            // path is new since the last check
    };
    Kind kind;
    std::string path;    // inside the game, with / (empty for the .zar itself)
    std::string detail;
};

struct GameCheckReport {
    bool archive = false;                   // a .zar, checked by its SHA-256
    std::uint64_t files = 0;
    std::uint64_t bytes = 0;
    std::vector<FileFinding> problems;      // damage: something to fix
    std::vector<FileFinding> changes;       // since the last check (folders)
    bool firstCheck = false;                // no fingerprint before this one (folders)
    std::optional<std::int64_t> lastCheck;  // when the fingerprint compared against was taken
    bool fingerprintSaved = false;
    std::filesystem::path fingerprint;      // the file compared with and saved (folders)
    bool zarContents = false;               // the files inside a .zar, fingerprinted
};

// library: the profile layout's library folder; fingerprints go in its originals folder.
GameCheckReport CheckGameFiles(const GameEntry& game, const std::filesystem::path& library, JobControl& control);

// Just a .zar's own SHA-256 check (part of CheckGameFiles). setTotal false: the bytes
// read only add to control's progress, for a task that has set its own total.
GameCheckReport CheckZar(const std::filesystem::path& archive, JobControl& control, bool setTotal = true);

// What a fingerprint says the game is.
struct GameIdentity {
    std::string serial;
    std::string version;
};

// Just a folder's (part of CheckGameFiles): fingerprints is the folder its fingerprint
// files are in.
GameCheckReport CheckFolder(const std::filesystem::path& folder, const std::filesystem::path& fingerprints, const GameIdentity& identity, JobControl& control);

// The files inside a .zar (under innerPrefix), read and fingerprinted like a folder's:
// the same file, so a folder made from it, or packed into it, compares with it.
GameCheckReport FingerprintZar(const std::filesystem::path& archive, std::string_view innerPrefix, const std::filesystem::path& fingerprints,
                               const GameIdentity& identity, JobControl& control);

// Where a game folder's fingerprints go: <library>/originals/<serial> (the folder's
// name when the game has no serial).
std::filesystem::path FingerprintFolderFor(const GameEntry& game, const std::filesystem::path& library);

// A fingerprint's file name: <serial>_<version>_<self|elf>.json.
std::string FingerprintName(const GameIdentity& identity, bool anySelf);

}
