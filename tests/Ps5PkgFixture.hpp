#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "KrakenFixture.hpp"

#include "core/Aes.hpp"
#include "core/PkgCrypto.hpp"

// A small made-up PS5 package: the header, a metadata container and a signed outer PFS with a
// game image (a stored block, a compressed one and a part that is all zeros) and its layout. After the
// builder in SharpEmu's Ps5PkgTests.cs (GPL-2.0-or-later). The outer PFS can be encrypted with the
// zero passcode, as the publishing tools do.

namespace fixture {

using Buffer = std::vector<std::uint8_t>;

struct Ps5Spec {
    std::uint8_t retail = 0;
    std::string seed = "PPRPLAIN-NOAUTH!";
    std::string param = R"({"titleId":"PPSA99902","contentId":"EP9000-PPSA99902_00-TESTGAME00000001","contentVersion":"01.002.000","applicationCategoryType":0,)"
                        R"("localizedParameters":{"defaultLanguage":"en-US","en-US":{"titleName":"Test Game five"}}})";
    std::string programName = "eboot.bin";
    std::string moduleName = "libfoo.prx";
    std::string extraEntry;    // one more metadata entry, by name
    std::size_t repeatedEntries = 0;  // this many more, all of the same 8 MiB
    bool alignedTable = true;  // the layout's two known shapes
    bool compressed = true;    // the second block; stored plainly otherwise
    int longZeros = 0;         // more zeros than a block holds: 1 with no records for them, 2 with one for the rest
    std::string imageParam;    // the game image's own sce_sys/param.json, in place of sce_module
    bool image = true;         // the game image; an add-on that only unlocks something can come without
    bool emptyImage = false;   // or with one that has no files
    bool encrypted = false;    // the outer PFS, with the zero passcode's key
};

struct Ps5Built {
    Buffer bytes;
    std::map<std::string, Buffer> files;  // what an install writes
};

inline void Put(Buffer& out, std::size_t at, std::uint64_t value, int size, bool big = false) {
    for (int i = 0; i < size; ++i) out[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(value >> (8 * (big ? size - 1 - i : i)));
}

inline void Copy(Buffer& out, std::size_t at, const Buffer& from) { std::copy(from.begin(), from.end(), out.begin() + static_cast<std::ptrdiff_t>(at)); }

inline Buffer Pattern(int seed, std::size_t size) {
    Buffer bytes(size);
    for (std::size_t i = 0; i < size; ++i) bytes[i] = static_cast<std::uint8_t>(i * 31 + static_cast<std::size_t>(seed) * 7 + (i >> 8));
    return bytes;
}

inline Buffer Folder(std::size_t blockSize, const std::vector<std::tuple<int, int, std::string>>& entries) {
    Buffer block(blockSize);
    std::size_t at = 0;
    for (const auto& [inode, type, name] : entries) {
        const auto size = (16 + name.size() + 1 + 7) & ~std::size_t{7};
        Put(block, at, static_cast<std::uint64_t>(inode), 4);
        Put(block, at + 4, static_cast<std::uint64_t>(type), 4);
        Put(block, at + 8, name.size(), 4);
        Put(block, at + 12, size, 4);
        std::copy(name.begin(), name.end(), block.begin() + static_cast<std::ptrdiff_t>(at + 16));
        at += size;
    }
    return block;
}

// XTS, a block being a sector.
inline void EncryptBlock(Buffer& image, std::size_t at, std::size_t blockSize, const launcher::Digest& keys, std::uint64_t sector) {
    const launcher::Aes128 tweakKey(std::span<const std::uint8_t, 16>(keys.data(), 16)), dataKey(std::span<const std::uint8_t, 16>(keys.data() + 16, 16));
    std::array<std::uint8_t, 16> tweak{};
    for (int i = 0; i < 8; ++i) tweak[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(sector >> (8 * i));
    tweak = tweakKey.EncryptBlock(tweak);
    for (std::size_t end = at + blockSize; at < end; at += 16) {
        std::array<std::uint8_t, 16> part{};
        for (std::size_t i = 0; i < 16; ++i) part[i] = static_cast<std::uint8_t>(image[at + i] ^ tweak[i]);
        part = dataKey.EncryptBlock(part);
        for (std::size_t i = 0; i < 16; ++i) image[at + i] = static_cast<std::uint8_t>(part[i] ^ tweak[i]);
        const bool carry = (tweak[15] & 0x80) != 0;
        for (std::size_t i = 15; i > 0; --i) tweak[i] = static_cast<std::uint8_t>((tweak[i] << 1) | (tweak[i - 1] >> 7));
        tweak[0] = static_cast<std::uint8_t>((tweak[0] << 1) ^ (carry ? 0x87 : 0));
    }
}

// A signed PFS. The blocks of a file are stored in reverse, so they aren't neighbours, and the
// ones after the 12th are listed one and two levels deep. firstBlocks gets the first file's.
inline Buffer OuterPfs(std::size_t blockSize, const std::string& seed, const std::vector<std::pair<std::string, Buffer>>& files, std::set<std::size_t>& firstBlocks) {
    constexpr std::size_t InodeSize = 0x2C8, Stride = 36;
    const auto perTable = blockSize / Stride;
    Buffer image(3 * blockSize);  // the superblock, the inodes, the root folder
    const auto add = [&] {
        image.resize(image.size() + blockSize);
        return image.size() / blockSize - 1;
    };
    const auto pointer = [&](std::size_t list, std::size_t index, std::size_t block) { Put(image, list + index * Stride + 32, block, 4); };
    Put(image, 0, 2, 8);
    Put(image, 8, 20130315, 8);
    Put(image, 0x1C, 0x5, 2);
    Put(image, 0x20, blockSize, 4);
    Put(image, 0x30, files.size() + 1, 8);
    Put(image, 0x40, 1, 8);
    Put(image, 0xD8, 1, 8);
    std::copy(seed.begin(), seed.end(), image.begin() + 0x370);
    Put(image, blockSize + 8, blockSize, 8);
    pointer(blockSize + 0x64, 0, 2);
    std::vector<std::tuple<int, int, std::string>> entries{{0, 3, "."}, {0, 3, ".."}};
    for (std::size_t f = 0; f < files.size(); ++f) {
        const auto& [name, data] = files[f];
        entries.emplace_back(static_cast<int>(f + 1), 2, name);
        const auto inode = blockSize + (f + 1) * InodeSize;
        Put(image, inode + 8, data.size(), 8);
        const auto count = (data.size() + blockSize - 1) / blockSize;
        std::vector<std::size_t> blocks(count);
        for (std::size_t i = count; i-- > 0;) {
            blocks[i] = add();
            if (f == 0) firstBlocks.insert(blocks[i]);
            const auto from = data.begin() + static_cast<std::ptrdiff_t>(i * blockSize);
            std::copy(from, from + static_cast<std::ptrdiff_t>(std::min(blockSize, data.size() - i * blockSize)), image.begin() + static_cast<std::ptrdiff_t>(blocks[i] * blockSize));
        }
        for (std::size_t i = 0; i < std::min<std::size_t>(count, 12); ++i) pointer(inode + 0x64, i, blocks[i]);
        if (count > 12) {
            const auto table = add();
            pointer(inode + 0x64, 12, table);
            for (std::size_t i = 0; i < perTable && 12 + i < count; ++i) pointer(table * blockSize, i, blocks[12 + i]);
        }
        if (count > 12 + perTable) {
            const auto outer = add();
            pointer(inode + 0x64, 13, outer);
            for (std::size_t i = 12 + perTable, t = 0; i < count; i += perTable, ++t) {
                const auto table = add();
                pointer(outer * blockSize, t, table);
                for (std::size_t j = 0; j < perTable && i + j < count; ++j) pointer(table * blockSize, j, blocks[i + j]);
            }
        }
    }
    Copy(image, 2 * blockSize, Folder(blockSize, entries));
    return image;
}

inline Ps5Built BuildPs5Package(const Ps5Spec& spec = {}) {
    const std::size_t Tail = spec.longZeros != 0 ? 0x90000 : 0x20000, ImageSize = Tail + 0x10000;
    Ps5Built built;
    Buffer image(ImageSize);
    const auto place = [&](const std::string& path, std::size_t at, const Buffer& data) {
        Copy(image, at, data);
        built.files[path] = data;
    };
    place(spec.programName, 0, Pattern(1, 0x2345));
    const bool ownParam = !spec.imageParam.empty();
    const std::string folder = ownParam ? "sce_sys" : "sce_module", module = ownParam ? "param.json" : spec.moduleName;
    const auto moduleData = ownParam ? Buffer(spec.imageParam.begin(), spec.imageParam.end()) : Pattern(2, 0x123);
    place(folder + "/" + module, 0x3000, moduleData);
    place("assets/data.bin", 0x7F00, Pattern(3, 0x300));  // in two blocks
    place("assets/sub/deep.bin", 0x9000, Pattern(4, 0x10));
    built.files["assets/zeros.bin"] = Buffer(0x2000);
    built.files["assets/empty.bin"] = {};

    // The image's own superblock, inodes and folders.
    Put(image, Tail, 2, 8);
    Put(image, Tail + 8, 20130315, 8);
    Put(image, Tail + 0x1C, 0x10, 2);
    Put(image, Tail + 0x20, 0x1000, 4);
    Put(image, Tail + 0x30, 11, 8);
    Put(image, Tail + 0x38, ImageSize / 0x1000, 8);
    int next = 0;
    const auto inode = [&](bool folder, std::size_t size, std::size_t at) {
        const auto record = Tail + 0x1000 + static_cast<std::size_t>(next++) * 0xA8;
        Put(image, record, folder ? 0x41ED : 0x81A4, 2);
        Put(image, record + 8, size, 8);
        Put(image, record + 0x60, at, 8);
    };
    inode(true, 0x1000, Tail + 0x2000);
    inode(true, 0x1000, Tail + 0x3000);
    inode(false, 0x2345, 0);
    inode(true, 0x1000, Tail + 0x4000);
    inode(false, moduleData.size(), 0x3000);
    inode(true, 0x1000, Tail + 0x5000);
    inode(false, 0x300, 0x7F00);
    inode(true, 0x1000, Tail + 0x6000);
    inode(false, 0x10, 0x9000);
    inode(false, 0x2000, 0x10000);
    inode(false, 0, 0);
    Copy(image, Tail + 0x2000, Folder(0x1000, {{0, 3, "."}, {0, 3, ".."}, {1, 3, "uroot"}, {2, 2, "outside"}}));
    if (spec.emptyImage) Copy(image, Tail + 0x3000, Folder(0x1000, {{1, 4, "."}, {0, 5, ".."}}));
    else Copy(image, Tail + 0x3000, Folder(0x1000, {{1, 4, "."}, {0, 5, ".."}, {2, 2, spec.programName}, {3, 3, folder}, {5, 3, "assets"}}));
    Copy(image, Tail + 0x4000, Folder(0x1000, {{3, 3, "."}, {1, 3, ".."}, {4, 2, module}}));
    Copy(image, Tail + 0x5000, Folder(0x1000, {{5, 3, "."}, {1, 3, ".."}, {6, 2, "data.bin"}, {7, 3, "sub"}, {9, 2, "zeros.bin"}, {10, 2, "empty.bin"}}));
    Copy(image, Tail + 0x6000, Folder(0x1000, {{7, 3, "."}, {5, 3, ".."}, {8, 2, "deep.bin"}}));

    // Stored without the zeros from 0x10000 to the tail.
    const Buffer second(image.begin() + 0x8000, image.begin() + 0x10000);
    const auto block = spec.compressed ? kraken::Compress(second) : kraken::Block{second};
    Buffer stored(image.begin(), image.begin() + 0x8000);
    stored.insert(stored.end(), block.stored.begin(), block.stored.end());
    const auto zeros = spec.longZeros == 2 ? kraken::Compress(Buffer(0x40000)) : kraken::Block{};
    stored.insert(stored.end(), zeros.stored.begin(), zeros.stored.end());
    stored.insert(stored.end(), image.begin() + Tail, image.end());

    // The layout: its header, two hashes, five boundaries, the 10-byte table and the records: where each block starts and how it is stored.
    const std::size_t boundariesAt = 32, tableAt = spec.alignedTable ? 64 : 62;
    const auto recordsAt = (tableAt + 10 + 7) / 8 * 8;
    Buffer layout(recordsAt + 5 * 9);
    Put(layout, 0, 4 | (2ull << 24) | (3ull << 32), 8);
    Put(layout, 8, 2 | ((spec.longZeros == 2 ? 3ull : 2ull) << 24), 8);
    const std::pair<std::size_t, int> boundaries[] = {{0, 0}, {0x8000, 0}, {0x10000, 0x40}, {Tail, 0}, {ImageSize, 0x40}};
    std::size_t at = boundariesAt;
    for (const auto& [offset, kind] : boundaries) {
        Put(layout, at, offset, 5);
        layout[at + 5] = static_cast<std::uint8_t>(kind);
        at += 6;
    }
    std::size_t record = recordsAt, start = 0;
    const auto add = [&](std::size_t size, const kraken::Block& how) {
        Put(layout, record, start | (std::uint64_t{(how.firstChunk - 1) & 0x1FFFF} << 38) | (std::uint64_t{how.flags & 7} << 56) | (std::uint64_t{how.flags >> 4} << 59), 8);
        record += 9;
        start += size;
    };
    add(0x8000, {});
    add(block.stored.size(), block);
    if (spec.longZeros == 2) add(zeros.stored.size(), zeros);
    add(0x10000, {});
    add(0, {});  // the end of the last one
    layout.resize(record);

    std::set<std::size_t> imageBlocks;
    auto pfs = OuterPfs(0x10000, spec.seed, {{"pfs_image.dat", stored}, {"naps_pkg_layout.dat", layout}}, imageBlocks);
    const std::string_view contentId = "EP9000-PPSA99902_00-TESTGAME00000001";
    constexpr std::uint64_t MetadataSectors = 0x800000000000;
    Buffer keyList(0x20);
    if (spec.encrypted) {
        for (std::uint32_t i = 0; i < 7; ++i) {
            const auto listed = launcher::ListedKey(launcher::Sha3_256, launcher::ZeroPasscodeKey(launcher::Sha3_256, contentId, i));
            keyList.insert(keyList.end(), listed.begin(), listed.end());
        }
        const auto keys = launcher::PfsXtsKeys(launcher::ZeroPasscodeKey(launcher::Sha3_256, contentId, 1), std::span<const std::uint8_t, 16>(pfs.data() + 0x370, 16), true);
        // All but the superblock; what isn't the game image has sector numbers of its own.
        for (std::size_t i = 1; i < pfs.size() / 0x10000; ++i) EncryptBlock(pfs, i * 0x10000, 0x10000, keys, imageBlocks.count(i) != 0 ? i : i + MetadataSectors);
    }

    // The metadata.
    struct Item {
        std::uint32_t id;
        std::string name;
        std::uint32_t flags;
        Buffer data;
    };
    const Buffer param(spec.param.begin(), spec.param.end());
    std::vector<Item> items{{0x10, "", 0, keyList},    {0x400, "", 0x80000000u, {7, 7}}, {0x1200, "", 0, Pattern(20, 300)},
                            {0x7777, "", 0, {9, 9}},   {0x2000, "/sce_sys/param.json", 0, param}, {0x1001, "playgo-chunk.dat", 0, Pattern(21, 40)}};
    built.files["sce_sys/icon0.png"] = items[2].data;
    if (!ownParam) built.files["sce_sys/param.json"] = param;
    built.files["sce_sys/playgo-chunk.dat"] = items[5].data;
    if (!spec.extraEntry.empty()) items.push_back({0x2011, spec.extraEntry, 0, {1}});
    Buffer names(1);
    std::vector<std::size_t> nameAt;
    for (const auto& item : items) {
        nameAt.push_back(item.name.empty() ? 0 : names.size());
        if (item.name.empty()) continue;
        names.insert(names.end(), item.name.begin(), item.name.end());
        names.push_back(0);
    }
    items.push_back({0x200, "", 0, names});
    nameAt.push_back(0);
    Buffer metadata(0x100 + (items.size() + spec.repeatedEntries) * 32);
    Put(metadata, 0, 0x7F434E54, 4, true);
    Put(metadata, 0x10, items.size() + spec.repeatedEntries, 4, true);
    Put(metadata, 0x18, 0x100, 4, true);
    std::copy(contentId.begin(), contentId.end(), metadata.begin() + 0x40);
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto row = 0x100 + i * 32;
        Put(metadata, row, items[i].id, 4, true);
        Put(metadata, row + 4, nameAt[i], 4, true);
        Put(metadata, row + 8, items[i].flags, 4, true);
        Put(metadata, row + 16, metadata.size(), 4, true);
        Put(metadata, row + 20, items[i].data.size(), 4, true);
        metadata.insert(metadata.end(), items[i].data.begin(), items[i].data.end());
    }
    constexpr std::size_t RepeatedSize = 8u << 20;
    for (std::size_t i = 0; i < spec.repeatedEntries; ++i) {
        const auto row = 0x100 + (items.size() + i) * 32;
        Put(metadata, row, 0x1200, 4, true);
        Put(metadata, row + 16, metadata.size(), 4, true);
        Put(metadata, row + 20, RepeatedSize, 4, true);
    }
    if (spec.repeatedEntries != 0) metadata.resize(metadata.size() + RepeatedSize);

    built.bytes.resize(0x10000);
    Put(built.bytes, 0, 0x7F464948, 4, true);
    built.bytes[5] = spec.retail;
    Put(built.bytes, 0x10, 0x10000, 8);
    Put(built.bytes, 0x18, spec.image ? pfs.size() : 0, 8);
    Put(built.bytes, 0x20, 0x10000, 8);
    Put(built.bytes, 0x58, 0x10000 + pfs.size(), 8);
    Put(built.bytes, 0x68, MetadataSectors, 8);
    built.bytes.insert(built.bytes.end(), pfs.begin(), pfs.end());
    built.bytes.insert(built.bytes.end(), metadata.begin(), metadata.end());
    if (!spec.image || spec.emptyImage) std::erase_if(built.files, [](const auto& file) { return !file.first.starts_with("sce_sys/"); });
    return built;
}

inline void WriteBytes(const std::filesystem::path& file, const Buffer& bytes) {
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

}
