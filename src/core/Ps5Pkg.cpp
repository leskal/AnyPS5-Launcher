#include "core/Ps5Pkg.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <optional>
#include <set>
#include <stdexcept>

#include "core/FileOps.hpp"
#include "core/Kraken.hpp"
#include "core/PkgCrypto.hpp"
#include "core/Utf8.hpp"

namespace launcher {

namespace {

std::uint16_t Le16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
std::uint32_t Le32(const std::uint8_t* p) { return Le16(p) | (static_cast<std::uint32_t>(Le16(p + 2)) << 16); }
std::uint64_t Le64(const std::uint8_t* p) { return Le32(p) | (static_cast<std::uint64_t>(Le32(p + 4)) << 32); }
std::uint32_t Be32(const std::uint8_t* p) { return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) | (static_cast<std::uint32_t>(p[2]) << 8) | p[3]; }

struct DamagedPackage : std::runtime_error {
    explicit DamagedPackage(const std::string& what) : std::runtime_error("the package is damaged or not supported: " + what) {}
};

constexpr std::uint64_t PfsMagic = 20130315;
constexpr std::uint64_t StoredBlock = 0x40000;  // the game image is stored in blocks of at most this
constexpr std::uint64_t MaxLayout = 256ull << 20;
constexpr std::uint64_t MaxFolder = 8ull << 20;
constexpr std::uint64_t MaxTail = 1ull << 30;
constexpr std::uint32_t FileType = 2, FolderType = 3;

std::uint64_t AlignUp(std::uint64_t value, std::uint64_t to) { return (value + to - 1) / to * to; }

// A name from the package, refused when it could leave the game's folder.
void CheckName(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\:") != std::string::npos || ReadableText(name) != name) throw DamagedPackage("a file has an unsafe name");
}

// The metadata entries that have no name in the package's own table.
const char* KnownEntry(std::uint32_t id) {
    static const std::pair<std::uint32_t, const char*> named[] = {
        {0x400, "license.dat"},       {0x401, "license.info"}, {0x402, "nptitle.dat"}, {0x40A, "imagedigs.dat"},          {0x1001, "playgo-chunk.dat"},
        {0x1200, "icon0.png"},        {0x1220, "pic0.png"},    {0x1240, "snd0.at9"},   {0x1280, "icon0.dds"},             {0x12A0, "pic0.dds"},
        {0x2000, "param.json"},       {0x2010, "playgo-hash-table.dat"},               {0x2011, "playgo-ficm.dat"},
    };
    for (const auto& [known, name] : named) {
        if (known == id) return name;
    }
    return nullptr;
}

// The records of a PFS folder: inode, type, name length, record size, name. An empty record
// ends its block.
struct FolderEntry {
    std::uint32_t inode = 0, type = 0;
    std::string name;
};

std::vector<FolderEntry> ReadFolder(const std::vector<std::uint8_t>& bytes, std::uint64_t blockSize) {
    std::vector<FolderEntry> entries;
    std::size_t at = 0;
    while (at + 16 <= bytes.size()) {
        const auto* record = bytes.data() + at;
        FolderEntry entry{Le32(record), Le32(record + 4), {}};
        const auto nameSize = Le32(record + 8);
        const auto size = Le32(record + 12);
        if (size == 0 && nameSize == 0 && entry.inode == 0 && entry.type == 0) {
            at = static_cast<std::size_t>(AlignUp(at + 1, blockSize));
            continue;
        }
        if (size < 16 || size > 0x1000 || nameSize > size - 16 || size > bytes.size() - at) throw DamagedPackage("a folder entry is damaged");
        const auto* name = reinterpret_cast<const char*>(record + 16);
        entry.name.assign(name, strnlen(name, nameSize));
        at += size;
        // "." and "..", as folders or with types of their own (4 and 5).
        if ((entry.name == "." || entry.name == "..") && entry.type >= FolderType && entry.type <= 5) continue;
        entries.push_back(std::move(entry));
    }
    return entries;
}

// ---- naps_pkg_layout.dat ----

struct Layout {
    struct Boundary {
        std::uint64_t offset = 0;
        bool end = false;  // the end of the image, or the start of a part that is all zeros
    };
    // One of the 9-byte block records. A "run" one says where the next blocks are stored.
    struct Record {
        bool run = false;
        std::uint32_t offset = 0;      // in its 256 KiB of the stored image
        std::uint32_t firstChunk = 0;  // stored size of the first 128 KiB
        std::uint32_t flags = 0;       // Kraken.hpp
        std::uint64_t place = 0;       // of a run: which 256 KiB of the stored image
    };

    std::uint32_t blocks = 0;
    std::vector<Boundary> boundaries;              // by offset
    std::vector<std::vector<Record>> candidates;  // see ReadLayout

    std::uint64_t ImageSize() const {
        for (auto it = boundaries.rbegin(); it != boundaries.rend(); ++it) {
            if (it->end) return it->offset;
        }
        return 0;
    }

    std::uint64_t Next(std::uint64_t offset, std::uint64_t imageSize) const {
        const auto it = std::upper_bound(boundaries.begin(), boundaries.end(), offset, [](std::uint64_t value, const Boundary& boundary) { return value < boundary.offset; });
        return it == boundaries.end() ? imageSize : std::min(it->offset, imageSize);
    }

    bool ZerosAt(std::uint64_t offset) const {
        const auto it = std::lower_bound(boundaries.begin(), boundaries.end(), offset, [](const Boundary& boundary, std::uint64_t value) { return boundary.offset < value; });
        return it != boundaries.end() && it->offset == offset && it->end;
    }
};

Layout::Record ReadRecord(const std::uint8_t* raw) {
    const auto low = Le64(raw);
    Layout::Record record;
    record.offset = static_cast<std::uint32_t>(low & 0x3FFFF);
    if ((low >> 18) & 1) {
        record.run = true;
        record.place = ((low >> 49) | (static_cast<std::uint64_t>(raw[8] & 1) << 15) | (static_cast<std::uint64_t>(raw[8] >> 1) << 16)) / 2;
    } else {
        record.firstChunk = static_cast<std::uint32_t>((low >> 38) & 0x1FFFF) + 1;
        record.flags = static_cast<std::uint32_t>(((low >> 56) & 7) | (((low >> 59) & 0xF) << 4));
    }
    return record;
}

// Where a run's blocks start in the stored image: the record after it gives the offset.
std::uint64_t RunStart(const std::vector<Layout::Record>& records, std::size_t index) {
    if (index + 1 >= records.size() || records[index + 1].run) throw DamagedPackage("its layout has an empty run");
    return records[index].place * StoredBlock + records[index + 1].offset;
}

Layout ReadLayout(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 16) throw DamagedPackage("its layout is too small");
    const auto first = Le64(bytes.data()), second = Le64(bytes.data() + 8);
    const auto files = (first & 0xFFFFFF) + 1;
    const auto shuffles = (first >> 28) & 0xF;
    Layout layout;
    layout.blocks = static_cast<std::uint32_t>((first >> 32) & 0xFFFFFF);
    const auto outerBlocks = second & 0xFFFFFF;
    const auto count = ((second >> 24) & 0xFFFFFF) + 2;

    const auto table = 16 + outerBlocks * 8 + shuffles * 8;
    const auto tableEnd = table + files * 6;
    if (tableEnd > bytes.size()) throw DamagedPackage("its layout ends early");
    for (std::uint64_t i = 0; i < files; ++i) {
        const auto* raw = bytes.data() + table + i * 6;
        layout.boundaries.push_back({Le32(raw) | (static_cast<std::uint64_t>(raw[4]) << 32), raw[5] == 0x40});
    }
    std::stable_sort(layout.boundaries.begin(), layout.boundaries.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; });

    // The block records come after a table of 10-byte entries, which some packages align to 16
    // bytes and others don't. The right place is the one whose blocks fill the image exactly.
    const auto skipped = ((static_cast<std::uint64_t>(layout.blocks) + 8) >> 3) * 10;
    std::uint64_t tried = 0;
    for (const auto from : {AlignUp(tableEnd, 16), tableEnd}) {
        const auto start = AlignUp(from + skipped, 8);
        if (start == tried || start + count * 9 > bytes.size()) continue;
        tried = start;
        std::vector<Layout::Record> records;
        records.reserve(count);
        for (std::uint64_t i = 0; i < count; ++i) records.push_back(ReadRecord(bytes.data() + start + i * 9));
        layout.candidates.push_back(std::move(records));
    }
    return layout;
}

struct Block {
    std::uint64_t offset = 0;  // in the game image
    std::uint64_t stored = 0;  // in pfs_image.dat
    std::uint32_t size = 0;
    std::uint32_t storedSize = 0;  // 0: all zeros, not stored
    std::uint32_t firstChunk = 0, flags = 0;
};

// The blocks in the image's order, from one placement of the records. Throws when they don't
// fill the image exactly or lie outside the stored one. longZeros: a part that is all zeros has no
// records however large it is; otherwise only its first 256 KiB goes without.
std::vector<Block> ListBlocks(const Layout& layout, const std::vector<Layout::Record>& records, std::uint64_t imageSize, std::uint64_t storedSize, bool longZeros) {
    std::vector<Block> blocks;
    std::uint64_t at = 0, stored = 0;
    const auto addZeros = [&] {
        while (at < imageSize && layout.ZerosAt(at)) {
            const auto end = layout.Next(at, imageSize);
            do {
                const auto size = std::min(StoredBlock, end - at);
                blocks.push_back({at, 0, static_cast<std::uint32_t>(size), 0, 0, 0});
                at += size;
            } while (longZeros && at < end);
        }
    };
    for (std::size_t i = 0; i < records.size(); ++i) {
        if (records[i].run) {
            stored = RunStart(records, i);
            continue;
        }
        addZeros();
        if (at >= imageSize || i + 1 >= records.size()) break;
        // Where the next record starts is where this block's bytes end.
        const auto end = records[i + 1].offset;
        const auto length = end > records[i].offset ? end - records[i].offset : end + StoredBlock - records[i].offset;
        const auto size = std::min(StoredBlock, layout.Next(at, imageSize) - at);
        if (stored > storedSize || length > storedSize - stored) throw DamagedPackage("a block is stored outside the game image");
        blocks.push_back({at, stored, static_cast<std::uint32_t>(size), static_cast<std::uint32_t>(length), records[i].firstChunk, records[i].flags});
        stored += length;
        at += size;
    }
    addZeros();
    if (at != imageSize) throw DamagedPackage("its layout doesn't cover the game image");
    return blocks;
}

}

// ---- the game image ----

struct Ps5Package::Image {
    Ps5Package& package;
    // The outer PFS: how inodes and block lists are laid out.
    std::uint64_t blockSize = 0;
    std::size_t inodeSize = 0, firstPointer = 0, stride = 0;
    bool isSigned = false, wide = false;
    std::vector<std::uint8_t> inodes;
    std::uint64_t inodeCount = 0;

    std::optional<XtsDecryptor> decryptor;  // for an encrypted outer PFS: each block is a sector
    mutable std::vector<std::uint8_t> opened;  // the last block decrypted
    mutable std::optional<std::pair<std::uint64_t, bool>> openedBlock;  // which it is, and whether as the game image's

    std::vector<std::uint64_t> imageBlocks;  // of pfs_image.dat, in the outer PFS
    std::uint64_t storedSize = 0;
    std::vector<Block> blocks;
    std::vector<Ps5PackageFile> files;

    std::size_t loaded = ~std::size_t{0};
    std::vector<std::uint8_t> decoded, stored;

    explicit Image(Ps5Package& owner) : package(owner) {
        OpenOuter();
        const auto image = Find("pfs_image.dat"), layoutFile = Find("naps_pkg_layout.dat");
        if (!image || !layoutFile) throw DamagedPackage("it has no game image");
        storedSize = SizeOf(*image);
        imageBlocks = BlocksOf(*image);
        if (SizeOf(*layoutFile) > MaxLayout) throw DamagedPackage("its layout is too large");
        const auto layout = ReadLayout(ReadWhole(*layoutFile));
        const auto imageSize = layout.ImageSize();
        if (imageSize == 0) throw DamagedPackage("its layout has no image size");
        std::string problem = "the package is damaged or not supported: its layout ends early";
        int found = 0;
        // Both readings of a long part of zeros can't be right: the first needs records for the rest
        // of it, which a layout of the other kind doesn't have.
        for (const bool longZeros : {false, true}) {
            for (const auto& records : layout.candidates) {
                try {
                    blocks = ListBlocks(layout, records, imageSize, storedSize, longZeros);
                    ++found;
                } catch (const std::exception& failure) {
                    problem = failure.what();
                }
            }
            if (found != 0) break;
        }
        if (found == 0) throw std::runtime_error(problem);
        if (found > 1) throw DamagedPackage("its layout can be read in two ways");
        ListFiles(layout, imageSize);
    }

    // ---- outer PFS ----

    void OpenOuter() {
        // The superblock is at the start, or near the end where the header points.
        std::array<std::uint8_t, 0x400> raw{};
        const auto from = package.pfsOffset_, size = package.pfsSize_;
        const bool inside = size >= raw.size() && package.superblock_ >= from && package.superblock_ - from <= size - raw.size();
        package.ReadAt(inside ? package.superblock_ : from, raw.data(), raw.size());
        const auto version = Le64(raw.data());
        if (Le64(raw.data() + 8) != PfsMagic || (version != 1 && version != 2)) throw DamagedPackage("no PFS superblock");
        const auto mode = Le16(raw.data() + 0x1C);
        if ((mode & 4) != 0 && std::memcmp(raw.data() + 0x370, "PPRPLAIN-NOAUTH!", 16) != 0) {
            // The seed is mixed into the key, and the package lists its keys, so this one can be checked.
            const auto listed = ListedKey(Sha3_256, ZeroPasscodeKey(Sha3_256, package.contentId_, 1));
            if (package.keys_.size() < 0x60 || !std::equal(listed.begin(), listed.end(), package.keys_.begin() + 0x40)) {
                throw std::runtime_error("the package's files are sealed with a passcode of its own, so they can't be opened");
            }
            const auto keys = PfsXtsKeys(ZeroPasscodeKey(Sha3_256, package.contentId_, 1), std::span<const std::uint8_t, 16>(raw.data() + 0x370, 16), true);
            decryptor.emplace(std::span<const std::uint8_t, 16>(keys.data() + 16, 16), std::span<const std::uint8_t, 16>(keys.data(), 16));
        }
        blockSize = Le32(raw.data() + 0x20);
        inodeCount = Le64(raw.data() + 0x30);
        const auto tableBlocks = std::max<std::uint64_t>(Le64(raw.data() + 0x40), 1);
        const auto tableAt = Le64(raw.data() + 0xD8);
        if (blockSize < 0x1000 || blockSize > (1u << 20) || blockSize % 0x1000 != 0) throw DamagedPackage("bad PFS block size");
        if (inodeCount == 0 || inodeCount > (1u << 20) || tableBlocks > size / blockSize || tableAt > size / blockSize) throw DamagedPackage("bad PFS inode table");
        // Signed inodes have a 32-byte hash before each block number.
        isSigned = (mode & 1) != 0;
        wide = (mode & 2) != 0;
        inodeSize = isSigned ? (wide ? 0x310 : 0x2C8) : (wide ? 0x100 : 0xA8);
        firstPointer = wide ? 0x68 : 0x64;
        stride = (isSigned ? 32 : 0) + (wide ? 8 : 4);
        if ((inodeCount + blockSize / inodeSize - 1) / (blockSize / inodeSize) > tableBlocks) throw DamagedPackage("bad PFS inode table");
        inodes.resize(static_cast<std::size_t>(tableBlocks * blockSize));
        for (std::uint64_t i = 0; i < tableBlocks; ++i) ReadBlock(tableAt + i, 0, inodes.data() + i * blockSize, static_cast<std::size_t>(blockSize));
    }

    const std::uint8_t* Inode(std::uint64_t index) const {
        if (index >= inodeCount) throw DamagedPackage("an inode number is out of range");
        const auto perBlock = blockSize / inodeSize;
        return inodes.data() + index / perBlock * blockSize + index % perBlock * inodeSize;
    }

    std::uint64_t SizeOf(std::uint64_t inode) const {
        const auto size = Le64(Inode(inode) + 8);
        if (size > package.pfsSize_) throw DamagedPackage("a file is larger than its file system");
        return size;
    }

    std::uint64_t Pointer(const std::uint8_t* list, std::size_t index) const {
        const auto* at = list + index * stride + (isSigned ? 32 : 0);
        return wide ? Le64(at) : Le32(at);
    }

    // Bytes from a block on; into the ones after it too. An encrypted PFS numbers the sectors of
    // the game image apart from those of everything else (its inodes, folders, block lists and layout).
    void ReadBlock(std::uint64_t block, std::uint64_t skip, std::uint8_t* out, std::size_t count, bool ofImage = false) const {
        if (block >= package.pfsSize_ / blockSize + 1) throw DamagedPackage("a block number is out of range");
        if (!decryptor) {
            package.ReadAt(package.pfsOffset_ + block * blockSize + skip, out, count);
            return;
        }
        for (; count > 0; ++block, skip = 0) {
            if (const std::pair wanted{block, ofImage}; openedBlock != wanted) {
                openedBlock.reset();
                opened.resize(static_cast<std::size_t>(blockSize));
                package.ReadAt(package.pfsOffset_ + block * blockSize, opened.data(), opened.size());
                decryptor->DecryptSector(opened, ofImage ? block : block + package.metadataSectors_);
                openedBlock = wanted;
            }
            const auto take = std::min<std::size_t>(count, static_cast<std::size_t>(blockSize - skip));
            std::memcpy(out, opened.data() + skip, take);
            out += take;
            count -= take;
        }
    }

    // A file's blocks: 12 in its inode, then lists of them one, two and three levels deep.
    std::vector<std::uint64_t> BlocksOf(std::uint64_t inode) const {
        const auto count = (SizeOf(inode) + blockSize - 1) / blockSize;
        const auto* pointers = Inode(inode) + firstPointer;
        std::vector<std::uint64_t> list;
        list.reserve(static_cast<std::size_t>(count));
        for (std::size_t i = 0; i < 12 && list.size() < count; ++i) list.push_back(Pointer(pointers, i));
        const std::function<void(std::uint64_t, int)> follow = [&](std::uint64_t block, int depth) {
            std::vector<std::uint8_t> table(static_cast<std::size_t>(blockSize));
            ReadBlock(block, 0, table.data(), table.size());
            for (std::size_t i = 0; i < blockSize / stride && list.size() < count; ++i) {
                if (depth == 0) list.push_back(Pointer(table.data(), i));
                else follow(Pointer(table.data(), i), depth - 1);
            }
        };
        for (int depth = 0; depth < 3 && list.size() < count; ++depth) follow(Pointer(pointers, 12 + static_cast<std::size_t>(depth)), depth);
        if (list.size() < count) throw DamagedPackage("a file is too large");
        return list;
    }

    void ReadBlocks(const std::vector<std::uint64_t>& list, std::uint64_t position, std::uint8_t* out, std::size_t count, bool ofImage = false) const {
        while (count > 0) {
            const auto index = static_cast<std::size_t>(position / blockSize);
            const auto skip = position % blockSize;
            if (index >= list.size()) throw DamagedPackage("a block list is short");
            // Neighbouring blocks in one read.
            std::size_t run = 1;
            while (run * blockSize - skip < count && index + run < list.size() && list[index + run] == list[index] + run) ++run;
            const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(count, run * blockSize - skip));
            ReadBlock(list[index], skip, out, take, ofImage);
            out += take;
            position += take;
            count -= take;
        }
    }

    std::vector<std::uint8_t> ReadWhole(std::uint64_t inode) const {
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(SizeOf(inode)));
        ReadBlocks(BlocksOf(inode), 0, bytes.data(), bytes.size());
        return bytes;
    }

    std::optional<std::uint64_t> Find(const std::string& name) const {
        std::vector<std::uint64_t> folders{0};
        std::set<std::uint64_t> seen;
        while (!folders.empty()) {
            const auto folder = folders.back();
            folders.pop_back();
            if (!seen.insert(folder).second) continue;
            if (SizeOf(folder) > MaxFolder) throw DamagedPackage("a folder is too large");
            for (const auto& entry : ReadFolder(ReadWhole(folder), blockSize)) {
                if (entry.type == FolderType) folders.push_back(entry.inode);
                else if (entry.type == FileType && entry.name == name) return entry.inode;
            }
        }
        return std::nullopt;
    }

    // ---- the image's own bytes ----

    void Load(std::size_t index) {
        if (loaded == index) return;
        loaded = ~std::size_t{0};
        const auto& block = blocks[index];
        decoded.resize(block.size);
        if (block.storedSize == 0) {
            std::fill(decoded.begin(), decoded.end(), std::uint8_t{0});
        } else if (block.storedSize == block.size) {
            ReadBlocks(imageBlocks, block.stored, decoded.data(), decoded.size(), true);
        } else {
            stored.resize(block.storedSize);
            ReadBlocks(imageBlocks, block.stored, stored.data(), stored.size(), true);
            DecodeKrakenBlock(stored, block.flags, block.firstChunk, decoded);
        }
        loaded = index;
    }

    std::size_t BlockAt(std::uint64_t position) const {
        const auto it = std::upper_bound(blocks.begin(), blocks.end(), position, [](std::uint64_t value, const Block& block) { return value < block.offset; });
        if (it == blocks.begin() || position - std::prev(it)->offset >= std::prev(it)->size) throw DamagedPackage("a read past the end of the game image");
        return static_cast<std::size_t>(std::prev(it) - blocks.begin());
    }

    void Read(std::uint64_t position, std::uint8_t* out, std::size_t count) {
        while (count > 0) {
            const auto index = BlockAt(position);
            const auto skip = static_cast<std::size_t>(position - blocks[index].offset);
            const auto take = std::min<std::size_t>(count, blocks[index].size - skip);
            Load(index);
            std::memcpy(out, decoded.data() + skip, take);
            out += take;
            position += take;
            count -= take;
        }
    }

    // The superblock, inodes and folders are after the last file: read that part whole.
    void ListFiles(const Layout& layout, std::uint64_t imageSize) {
        std::uint64_t last = 0;
        for (const auto& boundary : layout.boundaries) {
            if (boundary.offset < imageSize) last = std::max(last, boundary.offset);
        }
        const auto from = blocks[BlockAt(last)].offset;
        if (imageSize - from > MaxTail) throw DamagedPackage("the game image's file list is too large");
        std::vector<std::uint8_t> tail(static_cast<std::size_t>(imageSize - from));
        Read(from, tail.data(), tail.size());

        std::size_t super = 0;
        const auto isSuper = [&] {
            const auto* raw = tail.data() + super;
            return Le64(raw) == 2 && Le64(raw + 8) == PfsMagic && Le64(raw + 0x30) > 0 && Le64(raw + 0x38) == imageSize / std::max<std::uint32_t>(Le32(raw + 0x20), 1);
        };
        while (super + 0x40 <= tail.size() && !isSuper()) super += 0x10000;
        if (super + 0x40 > tail.size()) throw DamagedPackage("no PFS superblock in the game image");
        const auto innerBlock = static_cast<std::uint64_t>(Le32(tail.data() + super + 0x20));
        const auto count = Le64(tail.data() + super + 0x30);
        if (innerBlock < 0x1000 || innerBlock > (1u << 20) || innerBlock % 0x1000 != 0 || count > 1000000) throw DamagedPackage("bad PFS superblock in the game image");
        // In this mode an inode holds where its file starts instead of block numbers.
        if ((Le16(tail.data() + super + 0x1C) & 0x13) != 0x10) throw DamagedPackage("an unknown kind of game image");
        constexpr std::size_t InodeSize = 0xA8;
        const auto perBlock = innerBlock / InodeSize;
        const auto table = super + innerBlock;
        if (table + (count - 1) / perBlock * innerBlock + ((count - 1) % perBlock + 1) * InodeSize > tail.size()) throw DamagedPackage("bad PFS inode table in the game image");
        struct Node {
            bool folder = false;
            std::uint64_t size = 0, offset = 0;
        };
        const auto node = [&](std::uint64_t index) {
            if (index >= count) throw DamagedPackage("an inode number is out of range");
            const auto* raw = tail.data() + table + index / perBlock * innerBlock + index % perBlock * InodeSize;
            Node found{(Le16(raw) & 0xF000) == 0x4000, Le64(raw + 8), Le64(raw + 0x60)};
            if (found.offset > imageSize || found.size > imageSize - found.offset) throw DamagedPackage("a file runs past the end of the game image");
            return found;
        };

        bool root = false;
        std::set<std::uint64_t> seen;
        const std::function<void(std::uint64_t, const std::string&, int)> walk = [&](std::uint64_t index, const std::string& prefix, int depth) {
            if (depth > 64 || !seen.insert(index).second) throw DamagedPackage("a folder loop");
            const auto folder = node(index);
            if (!folder.folder || folder.size > MaxFolder) throw DamagedPackage("a folder is damaged");
            std::vector<std::uint8_t> bytes(static_cast<std::size_t>(folder.size));
            if (folder.offset >= from) std::memcpy(bytes.data(), tail.data() + (folder.offset - from), bytes.size());
            else Read(folder.offset, bytes.data(), bytes.size());
            for (const auto& entry : ReadFolder(bytes, innerBlock)) {
                if (depth == 0) {  // the game's files are in the root's "uroot"
                    if (entry.type == FolderType && entry.name == "uroot") {
                        root = true;
                        walk(entry.inode, "", 1);
                    }
                    continue;
                }
                CheckName(entry.name);
                const auto path = prefix + entry.name;
                if (entry.type == FolderType) {
                    walk(entry.inode, path + "/", depth + 1);
                } else if (entry.type == FileType) {
                    const auto file = node(entry.inode);
                    files.push_back({path, file.offset, file.size});
                }
            }
        };
        walk(0, "", 0);
        if (!root) throw DamagedPackage("the game image has no folder of files");
    }
};

// ---- the package ----

Ps5Package::Ps5Package(const std::filesystem::path& package) : stream_(package, std::ios::binary) {
    if (!stream_) throw std::runtime_error("cannot open " + ToUtf8(package));
    stream_.seekg(0, std::ios::end);
    size_ = static_cast<std::uint64_t>(stream_.tellg());
    std::array<std::uint8_t, 0x100> header{};
    ReadAt(0, header.data(), header.size());
    if (std::memcmp(header.data(), "\x7F" "FIH", 4) != 0) throw DamagedPackage("it isn't a PS5 package");
    retail_ = header[5] != 0;
    if (retail_) return;
    pfsOffset_ = Le64(header.data() + 0x10);
    pfsSize_ = Le64(header.data() + 0x18);
    superblock_ = Le64(header.data() + 0x20);
    if ((pfsOffset_ == 0 && pfsSize_ != 0) || pfsOffset_ > size_ || pfsSize_ > size_ - pfsOffset_) throw DamagedPackage("it ends early");
    metadataSectors_ = Le64(header.data() + 0x68);
    ReadMetadata(Le64(header.data() + 0x58));
}

Ps5Package::~Ps5Package() = default;

void Ps5Package::ReadAt(std::uint64_t offset, std::uint8_t* out, std::size_t count) {
    if (offset > size_ || count > size_ - offset) throw DamagedPackage("it ends early");
    if (count == 0) return;
    stream_.clear();
    stream_.seekg(static_cast<std::streamoff>(offset));
    stream_.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(count));
    if (static_cast<std::size_t>(stream_.gcount()) != count) throw std::runtime_error("cannot read the package");
}

void Ps5Package::ReadMetadata(std::uint64_t at) {
    std::array<std::uint8_t, 0x80> header{};
    ReadAt(at, header.data(), header.size());
    if (std::memcmp(header.data(), "\x7F" "CNT", 4) != 0) throw DamagedPackage("it has no metadata");
    const auto count = Be32(header.data() + 0x10);
    const auto* id = reinterpret_cast<const char*>(header.data() + 0x40);
    contentId_.assign(id, strnlen(id, 0x24));
    if (count == 0 || count > 4096) throw DamagedPackage("bad metadata");
    std::vector<std::uint8_t> table(static_cast<std::size_t>(count) * 32);
    ReadAt(at + Be32(header.data() + 0x18), table.data(), table.size());
    std::uint32_t budget = 256u << 20;  // for all of them: they stay in memory
    const auto bytesOf = [&](const std::uint8_t* row) {
        const auto size = Be32(row + 20);
        if (size > budget) throw DamagedPackage("its metadata is too large");
        budget -= size;
        std::vector<std::uint8_t> bytes(size);
        ReadAt(at + Be32(row + 16), bytes.data(), bytes.size());
        return bytes;
    };
    const auto encrypted = [](const std::uint8_t* row) { return (Be32(row + 8) & 0x80000000u) != 0; };
    constexpr std::uint32_t KeysId = 0x10, NamesId = 0x200;
    std::vector<std::uint8_t> names;
    for (std::size_t i = 0; i < count; ++i) {
        const auto* row = table.data() + i * 32;
        if (encrypted(row)) continue;
        if (Be32(row) == NamesId) names = bytesOf(row);
        else if (Be32(row) == KeysId) keys_ = bytesOf(row);
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto* row = table.data() + i * 32;
        const auto entry = Be32(row);
        // Below 0x400 are the container's own tables; encrypted ones are licences.
        if (entry < 0x400 || encrypted(row) || Be32(row + 20) == 0) continue;
        std::string name;
        if (const auto place = Be32(row + 4); place != 0 && place < names.size()) {
            const auto* text = reinterpret_cast<const char*>(names.data() + place);
            name.assign(text, strnlen(text, names.size() - place));
        }
        if (name.empty()) {
            if (const auto* known = KnownEntry(entry)) name = known;
        }
        name.erase(0, std::min(name.find_first_not_of("/"), name.size()));
        if (name.starts_with("sce_sys/")) name.erase(0, 8);
        if (name.empty()) continue;
        for (std::size_t start = 0; start <= name.size();) {
            const auto end = std::min(name.find('/', start), name.size());
            CheckName(name.substr(start, end - start));
            start = end + 1;
        }
        metadata_.emplace_back(name, bytesOf(row));
    }
}

const std::vector<Ps5PackageFile>& Ps5Package::Files() {
    static const std::vector<Ps5PackageFile> None;
    if (pfsSize_ == 0) return None;
    if (!image_) image_ = std::make_unique<Image>(*this);
    return image_->files;
}

void Ps5Package::Read(const Ps5PackageFile& file, std::uint64_t position, std::uint8_t* out, std::size_t count) {
    if (Files().empty()) throw DamagedPackage("it has no files");
    if (position > file.size || count > file.size - position) throw DamagedPackage("a read past the end of " + file.path);
    image_->Read(file.offset + position, out, count);
}

}
