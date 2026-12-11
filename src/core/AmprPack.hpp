#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/Job.hpp"

// Dumps repacked for ampr_emu (github.com/drakmor/ampr_emu, its docs/ASSET_PACKS.md).
// Its packer moves a game's asset files into ampr_assets-NNN.pak volumes, listed by
// ampr_assets.index at the root of app0, and the originals are usually deleted. AnyPS5
// doesn't read those packs, so such a game misses files: a Unity game stops at start-up.
// Install puts the missing files back from the packs (RestoreAmprFiles); the packs
// themselves are left as they are.
//
// The format, all little-endian (AMPRPAK4 index, AMPRDAT3 volumes):
//   index   128-byte header, then file records (48 bytes), chunk records (12 bytes),
//           pack records (32 bytes) and a string table; CRC-32 of the header (its
//           own field zeroed) and of everything after it
//   file    path hash, size, mtime, first chunk, chunk count, path (in the strings,
//           "/app0/..."), flags (1 = packed; 0 = loose, the file stays in app0), block shift
//   chunk   48-bit offset and 16-bit pack id; stored size - 1 (20 bits), codec (0 raw,
//           1 LZ4 block) and flags. Its decoded size is the file's block size, the last
//           one shorter
//   pack    payload bytes, file size, name (in the strings, beside the index)
//   volume  64-byte header (AMPRDAT3, pack id, build id, payload range, header CRC)
// ampr_assets.index.crc, when it was kept, holds a CRC-32 of each decoded chunk.

namespace launcher {

class PackageReader;

inline constexpr const char* AmprIndexName = "ampr_assets.index";

// What the scan shows: how many files the packs hold, without opening them.
struct AmprPackSummary {
    int files = 0;              // packed files
    std::uint64_t bytes = 0;    // their size once unpacked
    std::string problem;        // the index can't be read: why

    bool operator==(const AmprPackSummary&) const = default;
};

// The scan's quick look at the root of app0: only the index's header and file records.
// Empty when there's no ampr_assets.index.
std::optional<AmprPackSummary> ReadAmprPackSummary(PackageReader& package);

struct AmprFile {
    std::string path;           // relative to app0, with /
    std::uint64_t size = 0;
    std::uint32_t firstChunk = 0;
    std::uint32_t chunkCount = 0;
    std::uint8_t blockShift = 0;
};

struct AmprChunk {
    std::uint64_t offset = 0;
    std::uint32_t stored = 0;
    std::uint32_t raw = 0;
    std::uint16_t pack = 0;
    std::uint8_t codec = 0;
};

struct AmprVolume {
    std::string name;           // relative to app0, with /
    std::uint64_t payloadBegin = 0;
    std::uint64_t fileSize = 0;
};

// The whole index, checked: every CRC, every range, every size.
struct AmprPack {
    std::vector<std::uint8_t> buildId;
    std::vector<AmprFile> files;        // the packed ones only
    std::vector<AmprChunk> chunks;
    std::vector<AmprVolume> volumes;
    std::vector<std::uint32_t> chunkCrcs;  // from ampr_assets.index.crc; empty without it
};

AmprPack ParseAmprIndex(std::span<const std::uint8_t> index);

// Reads ampr_assets.index (and ampr_assets.index.crc, when it's there and belongs to it)
// from the root of app0.
AmprPack ReadAmprPack(PackageReader& package);

// The packed files that are neither in the package nor in target: the ones to restore.
// Indexes into pack.files.
std::vector<std::size_t> MissingAmprFiles(const AmprPack& pack, PackageReader& package, const std::filesystem::path& target);

struct AmprRestore {
    int files = 0;
    std::uint64_t bytes = 0;
};

// Writes the given files into target, read from the packs in package; control advances
// by the bytes written. Each file is written under a temporary name and renamed when
// complete; when anything fails, the files and folders made so far are deleted again.
AmprRestore RestoreAmprFiles(const AmprPack& pack, const std::vector<std::size_t>& files, PackageReader& package,
                             const std::filesystem::path& target, JobControl& control);

// Decodes one raw LZ4 block (no frame) that must decode to exactly rawSize bytes.
std::vector<std::uint8_t> DecodeLz4Block(std::span<const std::uint8_t> block, std::size_t rawSize);

}
