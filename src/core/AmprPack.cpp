#include "core/AmprPack.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <system_error>

#include "core/FileOps.hpp"
#include "core/Package.hpp"
#include "core/Utf8.hpp"
#include "core/ZipStore.hpp"

namespace launcher {

namespace {

constexpr char IndexMagic[] = "AMPRPAK4";
constexpr char DataMagic[] = "AMPRDAT3";
constexpr char CrcMagic[] = "AMPRCRC1";
constexpr std::uint32_t IndexVersion = 4;
constexpr std::uint32_t DataVersion = 3;
constexpr std::uint32_t CrcVersion = 1;
constexpr std::uint32_t EndianMarker = 0x01020304;
constexpr std::size_t IndexHeaderSize = 128;
constexpr std::size_t DataHeaderSize = 64;
constexpr std::size_t CrcHeaderSize = 48;
constexpr std::size_t FileRecordSize = 48;
constexpr std::size_t ChunkRecordSize = 12;
constexpr std::size_t PackRecordSize = 32;
constexpr std::uint32_t FilePacked = 1;
constexpr int MinBlockShift = 14;
constexpr int MaxBlockShift = 20;
constexpr std::uint8_t CodecRaw = 0;
constexpr std::uint8_t CodecLz4 = 1;
// An index larger than this isn't one: a game with a million packed files has a 60 MB index.
constexpr std::uint64_t MaxIndexSize = std::uint64_t{1} << 30;
// What one read from a volume takes at most: neighbouring chunks are read together.
constexpr std::uint64_t ReadSpan = std::uint64_t{8} << 20;
constexpr const char* PartialSuffix = ".ampr-partial";

std::uint32_t Get32(std::span<const std::uint8_t> data, std::size_t at) {
    return static_cast<std::uint32_t>(data[at]) | static_cast<std::uint32_t>(data[at + 1]) << 8 | static_cast<std::uint32_t>(data[at + 2]) << 16 |
           static_cast<std::uint32_t>(data[at + 3]) << 24;
}

std::uint64_t Get64(std::span<const std::uint8_t> data, std::size_t at) {
    return static_cast<std::uint64_t>(Get32(data, at)) | static_cast<std::uint64_t>(Get32(data, at + 4)) << 32;
}

bool HasMagic(std::span<const std::uint8_t> data, const char* magic) {
    return data.size() >= 8 && std::memcmp(data.data(), magic, 8) == 0;
}

// CRC-32 of a header with its own CRC field (4 bytes at `field`) taken as zero.
std::uint32_t HeaderCrc(std::span<const std::uint8_t> header, std::size_t field) {
    std::vector<std::uint8_t> copy(header.begin(), header.end());
    std::fill_n(copy.begin() + static_cast<std::ptrdiff_t>(field), 4, std::uint8_t{0});
    return Crc32(0, copy);
}

[[noreturn]] void Bad(const std::string& what) {
    throw std::runtime_error("ampr_assets.index can't be used: " + what);
}

// "/app0/Media/x.assets" -> "Media/x.assets"; refused when it could leave app0.
std::string RelativeToApp0(const std::string& path) {
    std::string lower = path.substr(0, std::min<std::size_t>(path.size(), 6));
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower != "/app0/" || path.size() <= 6) Bad("a packed file is outside /app0: " + path);
    return path.substr(6);
}

// A relative path with /, as a path below target; refused if it could leave target.
std::filesystem::path SafePath(const std::string& relative) {
    if (relative.empty() || relative.front() == '/' || relative.back() == '/' || relative.find('\\') != std::string::npos ||
        relative.find(':') != std::string::npos || relative.find('\0') != std::string::npos) {
        Bad("unsafe path " + relative);
    }
    std::filesystem::path result;
    std::size_t begin = 0;
    while (begin <= relative.size()) {
        const auto end = std::min(relative.find('/', begin), relative.size());
        const auto part = relative.substr(begin, end - begin);
        if (part.empty() || part == "." || part == "..") Bad("unsafe path " + relative);
        result /= FromUtf8(part);
        begin = end + 1;
    }
    return result;
}

struct IndexHeader {
    std::vector<std::uint8_t> buildId;
    std::uint64_t fileCount = 0;
    std::uint64_t chunkCount = 0;
    std::uint32_t packCount = 0;
    std::uint64_t filesOffset = 0;
    std::uint64_t chunksOffset = 0;
    std::uint64_t packsOffset = 0;
    std::uint64_t stringsOffset = 0;
    std::uint64_t stringsSize = 0;
    std::uint32_t payloadCrc = 0;
};

// The header's own checks; the CRC of the header too, when check is set.
IndexHeader ReadHeader(std::span<const std::uint8_t> data, bool check) {
    if (data.size() < IndexHeaderSize || !HasMagic(data, IndexMagic)) Bad("it isn't an AMPRPAK4 index");
    if (Get32(data, 8) != IndexVersion) Bad("version " + std::to_string(Get32(data, 8)) + " (only 4 is known)");
    if (Get32(data, 12) != IndexHeaderSize || Get32(data, 16) != 0 || Get32(data, 20) != EndianMarker || Get64(data, 120) != 0) Bad("its header is invalid");
    if (Get32(data, 60) != FileRecordSize || Get32(data, 64) != ChunkRecordSize || Get32(data, 68) != PackRecordSize) Bad("unknown record sizes");
    if (check && HeaderCrc(data.first(IndexHeaderSize), 116) != Get32(data, 116)) Bad("its header is damaged (CRC)");
    IndexHeader header;
    header.buildId.assign(data.begin() + 24, data.begin() + 40);
    header.fileCount = Get64(data, 40);
    header.chunkCount = Get64(data, 48);
    header.packCount = Get32(data, 56);
    header.filesOffset = Get64(data, 72);
    header.chunksOffset = Get64(data, 80);
    header.packsOffset = Get64(data, 88);
    header.stringsOffset = Get64(data, 96);
    header.stringsSize = Get64(data, 104);
    header.payloadCrc = Get32(data, 112);
    // The sections follow one another in this order, with nothing between them.
    if (header.fileCount > MaxIndexSize / FileRecordSize || header.chunkCount > MaxIndexSize / ChunkRecordSize) Bad("too many records");
    if (header.filesOffset != IndexHeaderSize || header.chunksOffset != header.filesOffset + header.fileCount * FileRecordSize ||
        header.packsOffset != header.chunksOffset + header.chunkCount * ChunkRecordSize ||
        header.stringsOffset != header.packsOffset + std::uint64_t{header.packCount} * PackRecordSize || header.stringsSize > MaxIndexSize) {
        Bad("its sections are out of place");
    }
    return header;
}

// A NUL-terminated string of the string table.
std::string StringAt(std::span<const std::uint8_t> strings, std::uint32_t offset, std::uint32_t length) {
    if (std::uint64_t{offset} + length >= strings.size() || strings[offset + length] != 0) Bad("a name is out of range");
    return std::string(reinterpret_cast<const char*>(strings.data()) + offset, length);
}

// ampr_assets.index.crc: the CRC-32 of each decoded chunk, when it belongs to this index.
// It's optional (the packer keeps it for checks on the PC), so one that doesn't fit is ignored.
std::vector<std::uint32_t> ReadChunkCrcs(std::span<const std::uint8_t> data, const AmprPack& pack) {
    if (data.size() < CrcHeaderSize || !HasMagic(data, CrcMagic) || Get32(data, 8) != CrcVersion || Get32(data, 12) != CrcHeaderSize) return {};
    if (!std::equal(pack.buildId.begin(), pack.buildId.end(), data.begin() + 16) || Get64(data, 32) != pack.chunks.size()) return {};
    if (HeaderCrc(data.first(CrcHeaderSize), 44) != Get32(data, 44)) return {};
    const auto payload = data.subspan(CrcHeaderSize);
    if (payload.size() != pack.chunks.size() * 4 || Crc32(0, payload) != Get32(data, 40)) return {};
    std::vector<std::uint32_t> crcs(pack.chunks.size());
    for (std::size_t index = 0; index < crcs.size(); ++index) crcs[index] = Get32(payload, index * 4);
    return crcs;
}

}

std::optional<AmprPackSummary> ReadAmprPackSummary(PackageReader& package) {
    const auto size = package.FileSize(AmprIndexName);
    if (!size) return std::nullopt;
    AmprPackSummary summary;
    try {
        if (*size < IndexHeaderSize || *size > MaxIndexSize) Bad("its size is wrong");
        const auto head = package.ReadRange(AmprIndexName, 0, IndexHeaderSize);
        const auto header = ReadHeader(head, true);
        if (header.stringsOffset + header.stringsSize != *size) Bad("its size is wrong");
        const auto records = package.ReadRange(AmprIndexName, header.filesOffset, header.fileCount * FileRecordSize);
        for (std::uint64_t index = 0; index < header.fileCount; ++index) {
            const auto at = static_cast<std::size_t>(index * FileRecordSize);
            if ((Get32(records, at + 40) & FilePacked) == 0) continue;
            ++summary.files;
            summary.bytes += Get64(records, at + 8);
        }
    } catch (const std::exception& failure) {
        summary = {};
        summary.problem = failure.what();
    }
    return summary;
}

AmprPack ParseAmprIndex(std::span<const std::uint8_t> data) {
    const auto header = ReadHeader(data, true);
    if (header.stringsOffset + header.stringsSize != data.size()) Bad("its size is wrong");
    if (Crc32(0, data.subspan(IndexHeaderSize)) != header.payloadCrc) Bad("it is damaged (CRC)");
    const auto strings = data.subspan(static_cast<std::size_t>(header.stringsOffset));
    AmprPack pack;
    pack.buildId = header.buildId;

    for (std::uint32_t index = 0; index < header.packCount; ++index) {
        const auto at = static_cast<std::size_t>(header.packsOffset + std::uint64_t{index} * PackRecordSize);
        AmprVolume volume;
        const auto payload = Get64(data, at);
        volume.fileSize = Get64(data, at + 8);
        volume.name = StringAt(strings, Get32(data, at + 16), Get32(data, at + 20));
        SafePath(volume.name);
        if (volume.fileSize < DataHeaderSize || payload > volume.fileSize - DataHeaderSize) Bad("pack " + volume.name + " has wrong sizes");
        volume.payloadBegin = volume.fileSize - payload;
        pack.volumes.push_back(std::move(volume));
    }

    pack.chunks.resize(static_cast<std::size_t>(header.chunkCount));
    for (std::size_t index = 0; index < pack.chunks.size(); ++index) {
        const auto at = static_cast<std::size_t>(header.chunksOffset) + index * ChunkRecordSize;
        const auto location = Get64(data, at);
        const auto descriptor = Get32(data, at + 8);
        if (descriptor >> 30 != 0) Bad("a chunk has unknown bits");
        auto& chunk = pack.chunks[index];
        chunk.offset = location & ((std::uint64_t{1} << 48) - 1);
        chunk.pack = static_cast<std::uint16_t>(location >> 48);
        chunk.stored = (descriptor & 0xFFFFF) + 1;
        chunk.codec = static_cast<std::uint8_t>((descriptor >> 20) & 3);
    }

    std::vector<bool> used(pack.chunks.size(), false);
    for (std::uint64_t index = 0; index < header.fileCount; ++index) {
        const auto at = static_cast<std::size_t>(header.filesOffset + index * FileRecordSize);
        if ((Get32(data, at + 40) & FilePacked) == 0) continue;  // loose: still in app0
        AmprFile file;
        file.path = RelativeToApp0(StringAt(strings, Get32(data, at + 32), Get32(data, at + 36)));
        file.size = Get64(data, at + 8);
        file.firstChunk = Get32(data, at + 24);
        file.chunkCount = Get32(data, at + 28);
        file.blockShift = data[at + 44];
        SafePath(file.path);
        if (file.blockShift < MinBlockShift || file.blockShift > MaxBlockShift) Bad(file.path + " has a wrong block size");
        if (std::uint64_t{file.firstChunk} + file.chunkCount > pack.chunks.size()) Bad(file.path + " has wrong chunks");
        const std::uint64_t block = std::uint64_t{1} << file.blockShift;
        if ((file.size + block - 1) / block != file.chunkCount) Bad(file.path + " has a wrong number of chunks");
        for (std::uint32_t local = 0; local < file.chunkCount; ++local) {
            const auto chunkIndex = file.firstChunk + local;
            auto& chunk = pack.chunks[chunkIndex];
            if (used[chunkIndex]) Bad(file.path + " shares a chunk");
            used[chunkIndex] = true;
            chunk.raw = static_cast<std::uint32_t>(std::min<std::uint64_t>(block, file.size - std::uint64_t{local} * block));
            if (chunk.pack >= pack.volumes.size()) Bad(file.path + " is in a pack that isn't listed");
            const auto& volume = pack.volumes[chunk.pack];
            if (chunk.offset < volume.payloadBegin || chunk.offset + chunk.stored > volume.fileSize) Bad(file.path + " is outside its pack");
            if (chunk.stored > block || (chunk.codec != CodecRaw && chunk.codec != CodecLz4) || (chunk.codec == CodecRaw && chunk.stored != chunk.raw)) {
                Bad(file.path + " has a wrong chunk");
            }
        }
        pack.files.push_back(std::move(file));
    }
    return pack;
}

AmprPack ReadAmprPack(PackageReader& package) {
    const auto index = package.ReadAll(AmprIndexName, MaxIndexSize);
    if (!index) Bad("it can't be read");
    auto pack = ParseAmprIndex(*index);
    const std::string crcName = std::string(AmprIndexName) + ".crc";
    if (const auto size = package.FileSize(crcName); size && *size == CrcHeaderSize + pack.chunks.size() * 4) {
        if (const auto crcs = package.ReadAll(crcName, *size)) pack.chunkCrcs = ReadChunkCrcs(*crcs, pack);
    }
    // Each volume: there, of its size, and of this build.
    for (std::size_t id = 0; id < pack.volumes.size(); ++id) {
        const auto& volume = pack.volumes[id];
        const auto size = package.FileSize(volume.name);
        if (!size) throw std::runtime_error(volume.name + " is missing; it's one of the ampr_emu packs the game's files are in");
        if (*size != volume.fileSize) throw std::runtime_error(volume.name + " isn't the size ampr_assets.index gives; it's incomplete or from another build");
        const auto head = package.ReadRange(volume.name, 0, DataHeaderSize);
        if (!HasMagic(head, DataMagic) || Get32(head, 8) != DataVersion || Get32(head, 12) != DataHeaderSize || Get32(head, 60) != 0 ||
            HeaderCrc(head, 56) != Get32(head, 56)) {
            throw std::runtime_error(volume.name + " has a damaged header");
        }
        if (Get32(head, 16) != id || !std::equal(pack.buildId.begin(), pack.buildId.end(), head.begin() + 24) || Get64(head, 40) != volume.payloadBegin ||
            Get64(head, 48) != volume.fileSize - volume.payloadBegin) {
            throw std::runtime_error(volume.name + " belongs to another ampr_assets.index");
        }
    }
    return pack;
}

std::vector<std::size_t> MissingAmprFiles(const AmprPack& pack, PackageReader& package, const std::filesystem::path& target) {
    std::vector<std::size_t> missing;
    for (std::size_t index = 0; index < pack.files.size(); ++index) {
        const auto& path = pack.files[index].path;
        std::error_code error;
        if (package.FileSize(path) || std::filesystem::exists(target / SafePath(path), error)) continue;
        missing.push_back(index);
    }
    return missing;
}

AmprRestore RestoreAmprFiles(const AmprPack& pack, const std::vector<std::size_t>& files, PackageReader& package,
                             const std::filesystem::path& target, JobControl& control) {
    AmprRestore result;
    std::vector<std::filesystem::path> written;
    std::vector<std::filesystem::path> made;  // folders this made, outermost first
    std::filesystem::path partial;
    try {
        for (const auto index : files) {
            const auto& file = pack.files.at(index);
            const auto destination = target / SafePath(file.path);
            std::error_code error;
            std::vector<std::filesystem::path> missingFolders;
            for (auto folder = destination.parent_path(); folder != target && !std::filesystem::exists(folder, error); folder = folder.parent_path()) {
                missingFolders.push_back(folder);
            }
            made.insert(made.end(), missingFolders.rbegin(), missingFolders.rend());
            std::filesystem::create_directories(destination.parent_path(), error);
            if (error) throw std::system_error(error, "cannot create " + ToUtf8(destination.parent_path()));
            partial = destination;
            partial += PartialSuffix;
            std::ofstream out(partial, std::ios::binary | std::ios::trunc);
            if (!out) throw std::runtime_error("cannot write " + ToUtf8(partial));
            // Neighbouring chunks of one volume are read in one go.
            std::uint32_t local = 0;
            while (local < file.chunkCount) {
                ThrowIfCancelled(control);
                const auto first = file.firstChunk + local;
                const auto& start = pack.chunks[first];
                std::uint32_t count = 1;
                std::uint64_t end = start.offset + start.stored;
                while (local + count < file.chunkCount) {
                    const auto& next = pack.chunks[first + count];
                    if (next.pack != start.pack || next.offset < end || next.offset + next.stored - start.offset > ReadSpan) break;
                    end = next.offset + next.stored;
                    ++count;
                }
                const auto bytes = package.ReadRange(pack.volumes[start.pack].name, start.offset, end - start.offset);
                for (std::uint32_t index = 0; index < count; ++index) {
                    const auto chunkIndex = first + index;
                    const auto& chunk = pack.chunks[chunkIndex];
                    const auto stored = std::span<const std::uint8_t>(bytes).subspan(static_cast<std::size_t>(chunk.offset - start.offset), chunk.stored);
                    std::vector<std::uint8_t> decoded;
                    if (chunk.codec == CodecLz4) decoded = DecodeLz4Block(stored, chunk.raw);
                    else decoded.assign(stored.begin(), stored.end());
                    if (!pack.chunkCrcs.empty() && Crc32(0, decoded) != pack.chunkCrcs[chunkIndex]) {
                        throw std::runtime_error(file.path + " is damaged in the ampr_emu packs (CRC)");
                    }
                    out.write(reinterpret_cast<const char*>(decoded.data()), static_cast<std::streamsize>(decoded.size()));
                    control.Advance(decoded.size());
                }
                local += count;
            }
            out.close();
            if (!out) throw std::runtime_error("cannot write " + ToUtf8(partial));
            RenameNew(partial, destination);
            partial.clear();
            written.push_back(destination);
            ++result.files;
            result.bytes += file.size;
        }
    } catch (...) {
        std::error_code error;
        if (!partial.empty()) std::filesystem::remove(partial, error);
        for (const auto& file : written) std::filesystem::remove(file, error);
        for (auto folder = made.rbegin(); folder != made.rend(); ++folder) std::filesystem::remove(*folder, error);  // only when empty
        throw;
    }
    return result;
}

std::vector<std::uint8_t> DecodeLz4Block(std::span<const std::uint8_t> block, std::size_t rawSize) {
    std::vector<std::uint8_t> out(rawSize);
    std::size_t in = 0;
    std::size_t at = 0;
    const auto fail = [] { throw std::runtime_error("a chunk in the ampr_emu packs is damaged (LZ4)"); };
    const auto length = [&](std::size_t value) {
        if (value != 15) return value;
        std::uint8_t more = 0;
        do {
            if (in >= block.size()) fail();
            more = block[in++];
            value += more;
        } while (more == 255);
        return value;
    };
    while (true) {
        if (in >= block.size()) fail();
        const std::uint8_t token = block[in++];
        const std::size_t literals = length(token >> 4);
        if (literals > block.size() - in || literals > rawSize - at) fail();
        std::memcpy(out.data() + at, block.data() + in, literals);
        in += literals;
        at += literals;
        if (in == block.size()) break;  // the last sequence has only literals
        if (block.size() - in < 2) fail();
        const std::size_t offset = static_cast<std::size_t>(block[in]) | static_cast<std::size_t>(block[in + 1]) << 8;
        in += 2;
        if (offset == 0 || offset > at) fail();
        const std::size_t match = length(token & 15) + 4;
        if (match > rawSize - at) fail();
        // Byte by byte: a match may overlap what it copies (offset 1 repeats a byte).
        for (std::size_t index = 0; index < match; ++index, ++at) out[at] = out[at - offset];
    }
    if (at != rawSize) fail();
    return out;
}

}
