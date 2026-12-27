#include "core/PkgInstall.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>

#include <nlohmann/json.hpp>

#include "core/Archive.hpp"
#include "core/Dlc.hpp"
#include "core/FileOps.hpp"
#include "core/I18n.hpp"
#include "core/Inflate.hpp"
#include "core/Metadata.hpp"
#include "core/PkgCrypto.hpp"
#include "core/Ps5Pkg.hpp"
#include "core/Scanner.hpp"
#include "core/Utf8.hpp"
#include "core/ZarWriter.hpp"

namespace launcher {

namespace {

#include "core/Ps4PkgKeys.inc"

// ---- bytes ----

std::uint16_t Le16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
std::uint32_t Le32(const std::uint8_t* p) { return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24); }
std::uint64_t Le64(const std::uint8_t* p) { return Le32(p) | (static_cast<std::uint64_t>(Le32(p + 4)) << 32); }
std::uint32_t Be32(const std::uint8_t* p) { return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) | (static_cast<std::uint32_t>(p[2]) << 8) | p[3]; }
std::uint64_t Be64(const std::uint8_t* p) { return (static_cast<std::uint64_t>(Be32(p)) << 32) | Be32(p + 4); }

struct DamagedPackage : std::runtime_error {
    explicit DamagedPackage(const std::string& what) : std::runtime_error("the package is damaged or not supported: " + what) {}
};

// The package file, read at any offset.
class Source {
public:
    explicit Source(const std::filesystem::path& path) : stream_(path, std::ios::binary) {
        if (!stream_) throw std::runtime_error("cannot open " + ToUtf8(path));
        stream_.seekg(0, std::ios::end);
        size_ = static_cast<std::uint64_t>(stream_.tellg());
    }

    std::uint64_t Size() const { return size_; }

    void ReadAt(std::uint64_t offset, std::uint8_t* out, std::size_t count) {
        if (offset > size_ || count > size_ - offset) throw DamagedPackage("it ends early");
        stream_.clear();
        stream_.seekg(static_cast<std::streamoff>(offset));
        stream_.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(count));
        if (static_cast<std::size_t>(stream_.gcount()) != count) throw std::runtime_error("cannot read the package");
    }

private:
    std::ifstream stream_;
    std::uint64_t size_ = 0;
};

// ---- PS4 package: header and entries ----

constexpr std::uint32_t EntryKeysId = 0x10;
constexpr std::uint32_t ImageKeyId = 0x20;
constexpr std::uint32_t ParamSfoId = 0x1000;
constexpr std::uint32_t Icon0Id = 0x1200;
constexpr std::uint64_t PfsNewCryptFlag = 0x2000000000000000ull;
const char ZeroPasscode[] = "00000000000000000000000000000000";

struct Entry {
    std::uint32_t id = 0, nameOffset = 0, flags1 = 0, flags2 = 0, offset = 0, size = 0;
    bool Encrypted() const { return (flags1 & 0x80000000u) != 0; }
    std::uint32_t KeyIndex() const { return (flags2 & 0xF000u) >> 12; }
    // The entry as the key derivation sees it: its table row with the padding zeroed.
    std::array<std::uint8_t, 32> Row() const {
        std::array<std::uint8_t, 32> row{};
        const std::uint32_t values[] = {id, nameOffset, flags1, flags2, offset, size};
        for (int i = 0; i < 6; ++i) {
            for (int b = 0; b < 4; ++b) row[static_cast<std::size_t>(i * 4 + b)] = static_cast<std::uint8_t>(values[i] >> (24 - 8 * b));
        }
        return row;
    }
};

// The name of a metadata entry under sce_sys, or empty for the package's own tables.
std::string EntryName(std::uint32_t id) {
    static const std::pair<std::uint32_t, const char*> named[] = {
        {0x400, "license.dat"}, {0x401, "license.info"}, {0x402, "nptitle.dat"}, {0x403, "npbind.dat"}, {0x404, "selfinfo.dat"},
        {0x406, "imageinfo.dat"}, {0x407, "target-deltainfo.dat"}, {0x408, "origin-deltainfo.dat"}, {0x409, "psreserved.dat"},
        {0x1000, "param.sfo"}, {0x1001, "playgo-chunk.dat"}, {0x1002, "playgo-chunk.sha"}, {0x1003, "playgo-manifest.xml"},
        {0x1004, "pronunciation.xml"}, {0x1005, "pronunciation.sig"}, {0x1006, "pic1.png"}, {0x1007, "pubtoolinfo.dat"},
        {0x1008, "app/playgo-chunk.dat"}, {0x1009, "app/playgo-chunk.sha"}, {0x100A, "app/playgo-manifest.xml"},
        {0x100B, "shareparam.json"}, {0x100C, "shareoverlayimage.png"}, {0x100D, "save_data.png"}, {0x100E, "shareprivacyguardimage.png"},
        {0x1200, "icon0.png"}, {0x1220, "pic0.png"}, {0x1240, "snd0.at9"}, {0x1260, "changeinfo/changeinfo.xml"},
        {0x1280, "icon0.dds"}, {0x12A0, "pic0.dds"}, {0x12C0, "pic1.dds"},
    };
    for (const auto& [known, name] : named) {
        if (known == id) return name;
    }
    const auto two = [](std::uint32_t n) {
        char text[8];
        std::snprintf(text, sizeof(text), "%02u", n);
        return std::string(text);
    };
    if (id >= 0x1201 && id <= 0x121F) return "icon0_" + two(id - 0x1201) + ".png";
    if (id >= 0x1241 && id <= 0x125F) return "pic1_" + two(id - 0x1241) + ".png";
    if (id >= 0x1261 && id <= 0x127F) return "changeinfo/changeinfo_" + two(id - 0x1261) + ".xml";
    if (id >= 0x1281 && id <= 0x129F) return "icon0_" + two(id - 0x1281) + ".dds";
    if (id >= 0x12C1 && id <= 0x12DF) return "pic1_" + two(id - 0x12C1) + ".dds";
    if (id >= 0x1400 && id <= 0x1463) return "trophy/trophy" + two(id - 0x1400) + ".trp";
    if (id >= 0x1600 && id <= 0x1609) return "keymap_rp/0" + two(id - 0x1600 + 1) + ".png";
    if (id >= 0x1610 && id < 0x1610 + 31 * 16 && (id - 0x1610) % 16 < 10) {
        return "keymap_rp/" + two((id - 0x1610) / 16) + "/0" + two((id - 0x1610) % 16 + 1) + ".png";
    }
    return {};
}

struct Ps4Package {
    std::string contentId;
    std::uint64_t pfsFlags = 0, pfsOffset = 0, pfsSize = 0;
    std::vector<Entry> entries;

    const Entry* Find(std::uint32_t id) const {
        for (const auto& entry : entries) {
            if (entry.id == id) return &entry;
        }
        return nullptr;
    }
};

Ps4Package ReadPs4Header(Source& source) {
    std::array<std::uint8_t, 0x440> header{};
    if (source.Size() < 0x1000) throw DamagedPackage("it is too small");
    source.ReadAt(0, header.data(), header.size());
    Ps4Package package;
    const auto count = Be32(header.data() + 0x10);
    const auto table = Be32(header.data() + 0x18);
    const auto* id = reinterpret_cast<const char*>(header.data() + 0x40);
    package.contentId.assign(id, strnlen(id, 0x30));
    package.pfsFlags = Be64(header.data() + 0x408);
    package.pfsOffset = Be64(header.data() + 0x410);
    package.pfsSize = Be64(header.data() + 0x418);
    if (count > 100000 || table + static_cast<std::uint64_t>(count) * 32 > source.Size()) throw DamagedPackage("its entry table is out of bounds");
    if (package.pfsOffset > source.Size() || package.pfsSize > source.Size() - package.pfsOffset) throw DamagedPackage("its game image is out of bounds");
    std::vector<std::uint8_t> rows(static_cast<std::size_t>(count) * 32);
    if (!rows.empty()) source.ReadAt(table, rows.data(), rows.size());
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* row = rows.data() + static_cast<std::size_t>(i) * 32;
        Entry entry{Be32(row), Be32(row + 4), Be32(row + 8), Be32(row + 12), Be32(row + 16), Be32(row + 20)};
        if (static_cast<std::uint64_t>(entry.offset) + entry.size > source.Size()) throw DamagedPackage("an entry is out of bounds");
        package.entries.push_back(entry);
    }
    return package;
}

std::vector<std::uint8_t> EntryBytes(Source& source, const Entry& entry) {
    std::uint64_t size = entry.size;
    if (entry.Encrypted()) size = (size + 15) & ~std::uint64_t{15};
    if (size > (256u << 20)) throw DamagedPackage("an entry is too large");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (!bytes.empty()) source.ReadAt(entry.offset, bytes.data(), bytes.size());
    return bytes;
}

// The key derived from the passcode: SHA-256 of SHA-256(index, big-endian),
// SHA-256(content ID padded to 48 bytes) and the passcode.
Digest PasscodeKey(const std::string& contentId, const char* passcode, std::uint32_t index) {
    std::array<std::uint8_t, 96> data{};
    const std::uint8_t indexBytes[4] = {static_cast<std::uint8_t>(index >> 24), static_cast<std::uint8_t>(index >> 16), static_cast<std::uint8_t>(index >> 8),
                                        static_cast<std::uint8_t>(index)};
    const auto first = Sha256(indexBytes);
    std::array<std::uint8_t, 48> id{};
    std::copy_n(contentId.begin(), std::min<std::size_t>(contentId.size(), id.size()), id.begin());
    const auto second = Sha256(id);
    std::copy(first.begin(), first.end(), data.begin());
    std::copy(second.begin(), second.end(), data.begin() + 32);
    std::memcpy(data.data() + 64, passcode, 32);
    return Sha256(data);
}

// The package lists, for each of its keys, SHA-256(key) XOR key.
bool KeyMatches(Source& source, const Ps4Package& package, int index, const Digest& key) {
    const auto* keys = package.Find(EntryKeysId);
    if (keys == nullptr || keys->size < 2048) return false;
    std::array<std::uint8_t, 32> listed{};
    source.ReadAt(keys->offset + 32 + static_cast<std::uint64_t>(index) * 32, listed.data(), listed.size());
    auto digest = Sha256(key);
    for (std::size_t i = 0; i < 32; ++i) digest[i] ^= key[i];
    return digest == listed;
}

// What opens a fake package: the zero passcode's keys, or the keys sealed with the fake RSA keys.
struct PackageKeys {
    bool passcode = false;            // made with the zero passcode
    std::optional<Digest> derivedKey3;  // the key of the entries sealed with key 3
    std::vector<Digest> ekpfs;        // candidate keys of the game image
};

PackageKeys FindKeys(Source& source, const Ps4Package& package) {
    PackageKeys keys;
    if (KeyMatches(source, package, 0, PasscodeKey(package.contentId, ZeroPasscode, 0))) {
        keys.passcode = true;
        keys.ekpfs.push_back(PasscodeKey(package.contentId, ZeroPasscode, 1));
    }
    const auto* entryKeys = package.Find(EntryKeysId);
    const auto* imageKey = package.Find(ImageKeyId);
    if (entryKeys == nullptr || entryKeys->size < 2048 || imageKey == nullptr || imageKey->size < 256) return keys;
    std::array<std::uint8_t, 256> sealed{};
    source.ReadAt(entryKeys->offset + 256 + 3 * 256, sealed.data(), sealed.size());
    const auto key3 = RsaPrivateDecrypt(sealed, DerivedKey3Modulus, DerivedKey3PrivateExponent);
    if (!key3 || key3->size() != 32) return keys;
    Digest derived{};
    std::copy(key3->begin(), key3->end(), derived.begin());
    keys.derivedKey3 = derived;
    // The image key: AES-CBC with a key from its row and key 3, then RSA with the fake key.
    std::vector<std::uint8_t> seed;
    const auto row = imageKey->Row();
    seed.insert(seed.end(), row.begin(), row.end());
    seed.insert(seed.end(), derived.begin(), derived.end());
    const auto ivKey = Sha256(seed);
    std::array<std::uint8_t, 256> image{};
    source.ReadAt(imageKey->offset, image.data(), image.size());
    AesCbcDecrypt(image, std::span<const std::uint8_t, 16>(ivKey.data() + 16, 16), std::span<const std::uint8_t, 16>(ivKey.data(), 16));
    const auto ekpfs = RsaPrivateDecrypt(image, FakeModulus, FakePrivateExponent);
    if (ekpfs && ekpfs->size() == 32) {
        Digest value{};
        std::copy(ekpfs->begin(), ekpfs->end(), value.begin());
        if (std::find(keys.ekpfs.begin(), keys.ekpfs.end(), value) == keys.ekpfs.end()) keys.ekpfs.push_back(value);
    }
    return keys;
}

// The bytes of an entry, decrypted when it is sealed and the key is known; empty otherwise.
std::optional<std::vector<std::uint8_t>> ReadEntry(Source& source, const Ps4Package& package, const PackageKeys& keys, const Entry& entry) {
    auto bytes = EntryBytes(source, entry);
    if (entry.Encrypted()) {
        std::optional<Digest> seedKey;
        if (entry.KeyIndex() == 3 && keys.derivedKey3) seedKey = keys.derivedKey3;
        else if (keys.passcode) seedKey = PasscodeKey(package.contentId, ZeroPasscode, entry.KeyIndex());
        if (!seedKey) return std::nullopt;
        std::vector<std::uint8_t> seed;
        const auto row = entry.Row();
        seed.insert(seed.end(), row.begin(), row.end());
        seed.insert(seed.end(), seedKey->begin(), seedKey->end());
        const auto ivKey = Sha256(seed);
        AesCbcDecrypt(bytes, std::span<const std::uint8_t, 16>(ivKey.data() + 16, 16), std::span<const std::uint8_t, 16>(ivKey.data(), 16));
        bytes.resize(entry.size);
    }
    return bytes;
}

// ---- images: the PFS, decrypted and decompressed on the fly ----

class Image {
public:
    virtual ~Image() = default;
    virtual void Read(std::uint64_t position, std::uint8_t* out, std::size_t count) = 0;
};

// The game image's bytes in the package file.
class RawImage : public Image {
public:
    RawImage(Source& source, std::uint64_t offset, std::uint64_t size) : source_(source), offset_(offset), size_(size) {}

    void Read(std::uint64_t position, std::uint8_t* out, std::size_t count) override {
        if (position > size_ || count > size_ - position) throw DamagedPackage("a read past the game image");
        source_.ReadAt(offset_ + position, out, count);
    }

private:
    Source& source_;
    std::uint64_t offset_, size_;
};

// AES-XTS in 4 KiB sectors; the first block (the header) is plain.
class XtsImage : public Image {
public:
    static constexpr std::size_t SectorSize = 0x1000;

    XtsImage(Image& inner, const Digest& key, std::uint64_t startSector)
        : inner_(inner), decryptor_(std::span<const std::uint8_t, 16>(key.data() + 16, 16), std::span<const std::uint8_t, 16>(key.data(), 16)), start_(startSector) {}

    void Read(std::uint64_t position, std::uint8_t* out, std::size_t count) override {
        while (count > 0) {
            const std::uint64_t first = position / SectorSize;
            const std::size_t skip = static_cast<std::size_t>(position - first * SectorSize);
            const std::size_t sectors = std::min<std::size_t>((skip + count + SectorSize - 1) / SectorSize, 256);
            buffer_.resize(sectors * SectorSize);
            inner_.Read(first * SectorSize, buffer_.data(), buffer_.size());
            for (std::size_t i = 0; i < sectors; ++i) {
                if (first + i >= start_) decryptor_.DecryptSector(std::span<std::uint8_t>(buffer_.data() + i * SectorSize, SectorSize), first + i);
            }
            const std::size_t take = std::min(count, buffer_.size() - skip);
            std::memcpy(out, buffer_.data() + skip, take);
            out += take;
            position += take;
            count -= take;
        }
    }

private:
    Image& inner_;
    XtsDecryptor decryptor_;
    std::uint64_t start_;
    std::vector<std::uint8_t> buffer_;
};

struct PfsFile {
    std::string path;  // under uroot, with '/'
    std::uint64_t size = 0;
    std::uint64_t offset = 0;             // contiguous: where its data starts
    std::vector<std::uint64_t> blocks;    // otherwise: its blocks in order
};

// A file in a PFS image, as an image of its own.
class FileImage : public Image {
public:
    FileImage(Image& pfs, const PfsFile& file, std::uint32_t blockSize) : pfs_(pfs), file_(file), blockSize_(blockSize) {}

    void Read(std::uint64_t position, std::uint8_t* out, std::size_t count) override {
        if (position > file_.size || count > file_.size - position) throw DamagedPackage("a read past the end of " + file_.path);
        if (file_.blocks.empty()) {
            pfs_.Read(file_.offset + position, out, count);
            return;
        }
        while (count > 0) {
            const std::uint64_t index = position / blockSize_;
            const std::uint64_t inBlock = position % blockSize_;
            const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(count, blockSize_ - inBlock));
            if (index >= file_.blocks.size()) throw DamagedPackage("a block list is short");
            pfs_.Read(file_.blocks[index] * blockSize_ + inBlock, out, take);
            out += take;
            position += take;
            count -= take;
        }
    }

private:
    Image& pfs_;
    PfsFile file_;
    std::uint32_t blockSize_;
};

// A PFSC file: blocks compressed with DEFLATE, read as though plain.
class PfscImage : public Image {
public:
    explicit PfscImage(Image& file) : file_(file) {
        std::array<std::uint8_t, 0x30> header{};
        file_.Read(0, header.data(), header.size());
        if (std::memcmp(header.data(), "PFSC", 4) != 0) throw DamagedPackage("the game image isn't PFSC");
        blockSize_ = Le32(header.data() + 0x0C);
        const auto blockSize2 = Le64(header.data() + 0x10);
        const auto table = Le64(header.data() + 0x18);
        length_ = Le64(header.data() + 0x28);
        if (blockSize_ == 0 || blockSize_ > (16u << 20) || blockSize2 != blockSize_) throw DamagedPackage("bad PFSC block size");
        const auto blocks = (length_ + blockSize_ - 1) / blockSize_;
        if (blocks > (1ull << 28)) throw DamagedPackage("bad PFSC size");
        std::vector<std::uint8_t> raw(static_cast<std::size_t>(blocks + 1) * 8);
        file_.Read(table, raw.data(), raw.size());
        offsets_.resize(static_cast<std::size_t>(blocks + 1));
        for (std::size_t i = 0; i < offsets_.size(); ++i) offsets_[i] = Le64(raw.data() + i * 8);
        block_.resize(blockSize_);
    }

    std::uint64_t Size() const { return length_; }

    void Read(std::uint64_t position, std::uint8_t* out, std::size_t count) override {
        if (position > length_ || count > length_ - position) throw DamagedPackage("a read past the end of the game image");
        while (count > 0) {
            const std::uint64_t index = position / blockSize_;
            const std::size_t inBlock = static_cast<std::size_t>(position % blockSize_);
            Load(index);
            const std::size_t take = std::min<std::size_t>(count, blockSize_ - inBlock);
            std::memcpy(out, block_.data() + inBlock, take);
            out += take;
            position += take;
            count -= take;
        }
    }

private:
    void Load(std::uint64_t index) {
        if (index == loaded_) return;
        if (index + 1 >= offsets_.size()) throw DamagedPackage("a PFSC block is missing");
        const auto start = offsets_[index];
        const auto size = offsets_[index + 1] - start;
        if (offsets_[index + 1] < start) throw DamagedPackage("bad PFSC block table");
        if (size == blockSize_) {
            file_.Read(start, block_.data(), blockSize_);
        } else if (size > blockSize_) {
            std::fill(block_.begin(), block_.end(), std::uint8_t{0});
        } else {
            // A zlib stream: two header bytes, then raw DEFLATE.
            compressed_.resize(static_cast<std::size_t>(size));
            file_.Read(start, compressed_.data(), compressed_.size());
            if (compressed_.size() < 2) throw DamagedPackage("a PFSC block is empty");
            std::fill(block_.begin(), block_.end(), std::uint8_t{0});
            InflateRaw(std::span<const std::uint8_t>(compressed_.data() + 2, compressed_.size() - 2), block_);
        }
        loaded_ = index;
    }

    Image& file_;
    std::uint32_t blockSize_ = 0;
    std::uint64_t length_ = 0;
    std::vector<std::uint64_t> offsets_;
    std::vector<std::uint8_t> block_, compressed_;
    std::uint64_t loaded_ = ~std::uint64_t{0};
};

struct PfsHeader {
    std::uint16_t mode = 0;
    std::uint32_t blockSize = 0;
    std::uint64_t inodeCount = 0;
    std::uint64_t inodeBlockCount = 0;
    std::array<std::uint8_t, 16> seed{};

    bool Signed() const { return (mode & 0x1) != 0; }
    bool Encrypted() const { return (mode & 0x4) != 0; }
};

PfsHeader ReadPfsHeader(Image& image) {
    std::array<std::uint8_t, 0x380> raw{};
    image.Read(0, raw.data(), raw.size());
    if (Le64(raw.data()) != 1 || Le64(raw.data() + 8) != 20130315) throw DamagedPackage("no PFS superblock");
    PfsHeader header;
    header.mode = Le16(raw.data() + 0x1C);
    header.blockSize = Le32(raw.data() + 0x20);
    header.inodeCount = Le64(raw.data() + 0x30);
    header.inodeBlockCount = Le64(raw.data() + 0x40);
    std::copy_n(raw.data() + 0x370, 16, header.seed.begin());
    if (header.blockSize < 0x1000 || header.blockSize > (1u << 20) || (header.blockSize & (header.blockSize - 1)) != 0) throw DamagedPackage("bad PFS block size");
    if (header.inodeCount > (1ull << 24) || header.inodeBlockCount > (1ull << 20)) throw DamagedPackage("bad PFS inode table");
    return header;
}

// A PFS image's directory tree, read from its inodes.
class Pfs {
public:
    explicit Pfs(Image& image) : image_(image), header_(ReadPfsHeader(image)) {
        const std::size_t inodeSize = header_.Signed() ? 0x2C8 : 0xA8;
        const std::size_t perBlock = header_.blockSize / inodeSize;
        std::vector<std::uint8_t> block(header_.blockSize);
        for (std::uint64_t b = 0; b < header_.inodeBlockCount && inodes_.size() < header_.inodeCount; ++b) {
            image_.Read((b + 1) * header_.blockSize, block.data(), block.size());
            for (std::size_t i = 0; i < perBlock && inodes_.size() < header_.inodeCount; ++i) {
                inodes_.emplace_back(block.begin() + static_cast<std::ptrdiff_t>(i * inodeSize), block.begin() + static_cast<std::ptrdiff_t>((i + 1) * inodeSize));
            }
        }
        if (inodes_.empty()) throw DamagedPackage("no PFS inodes");
        // The root's "uroot" holds the files.
        std::optional<std::uint32_t> uroot;
        ReadDirectory(0, [&](std::uint32_t inode, int type, const std::string& name) {
            if (type == 3 && name == "uroot") uroot = inode;
        });
        if (!uroot) throw DamagedPackage("no uroot in the PFS");
        std::set<std::uint32_t> visited;
        Walk(*uroot, "", visited);
    }

    const PfsHeader& Header() const { return header_; }
    const std::vector<PfsFile>& Files() const { return files_; }
    const std::vector<std::string>& Directories() const { return directories_; }
    Image& Data() { return image_; }

    const PfsFile* Find(const std::string& path) const {
        for (const auto& file : files_) {
            if (file.path == path) return &file;
        }
        return nullptr;
    }

private:
    const std::vector<std::uint8_t>& Inode(std::uint32_t index) const {
        if (index >= inodes_.size()) throw DamagedPackage("an inode number is out of range");
        return inodes_[index];
    }

    std::uint64_t Size(std::uint32_t index) const { return Le64(Inode(index).data() + 8); }
    std::uint32_t BlockCount(std::uint32_t index) const { return Le32(Inode(index).data() + 96); }

    // Direct block i (0..11) and indirect block i (0..4).
    std::int64_t Direct(std::uint32_t index, int i) const {
        const auto& raw = Inode(index);
        return static_cast<std::int32_t>(Le32(raw.data() + (header_.Signed() ? 100 + i * 36 + 32 : 100 + i * 4)));
    }
    std::int64_t Indirect(std::uint32_t index, int i) const {
        const auto& raw = Inode(index);
        return static_cast<std::int32_t>(Le32(raw.data() + (header_.Signed() ? 100 + 12 * 36 + i * 36 + 32 : 148 + i * 4)));
    }

    void ReadDirectory(std::uint32_t inode, const std::function<void(std::uint32_t, int, const std::string&)>& visit) {
        const auto start = Direct(inode, 0);
        const auto count = BlockCount(inode);
        if (start < 1 || count < 1 || count > 100000) throw DamagedPackage("a directory inode is damaged");
        std::vector<std::uint8_t> block(header_.blockSize);
        for (std::uint32_t b = 0; b < count; ++b) {
            image_.Read((static_cast<std::uint64_t>(start) + b) * header_.blockSize, block.data(), block.size());
            std::size_t at = 0;
            while (at + 16 <= block.size()) {
                const auto number = Le32(block.data() + at);
                const auto type = static_cast<std::int32_t>(Le32(block.data() + at + 4));
                const auto nameLength = static_cast<std::int32_t>(Le32(block.data() + at + 8));
                const auto entrySize = static_cast<std::int32_t>(Le32(block.data() + at + 12));
                if (entrySize <= 0) break;
                if (nameLength < 0 || static_cast<std::size_t>(16 + nameLength) > block.size() - at || static_cast<std::size_t>(entrySize) > block.size() - at) {
                    throw DamagedPackage("a directory entry is damaged");
                }
                const std::string name(reinterpret_cast<const char*>(block.data() + at + 16), static_cast<std::size_t>(nameLength));
                if (type == 2 || type == 3) visit(number, type, name);
                at += static_cast<std::size_t>(entrySize);
            }
        }
    }

    // A name from the image, refused when it could leave the game's folder.
    static void CheckName(const std::string& name) {
        if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\:") != std::string::npos || name.find('\0') != std::string::npos) {
            throw DamagedPackage("a file has an unsafe name");
        }
    }

    void Walk(std::uint32_t directory, const std::string& prefix, std::set<std::uint32_t>& visited) {
        if (!visited.insert(directory).second) throw DamagedPackage("a directory loop");
        std::vector<std::pair<std::uint32_t, std::string>> subdirectories;
        ReadDirectory(directory, [&](std::uint32_t inode, int type, const std::string& name) {
            CheckName(name);
            const auto path = prefix.empty() ? name : prefix + "/" + name;
            if (type == 3) {
                subdirectories.emplace_back(inode, path);
            } else {
                files_.push_back(MakeFile(inode, path));
            }
        });
        for (const auto& [inode, path] : subdirectories) {
            directories_.push_back(path);
            Walk(inode, path, visited);
        }
    }

    PfsFile MakeFile(std::uint32_t inode, const std::string& path) {
        PfsFile file;
        file.path = path;
        file.size = Size(inode);
        const auto blocks = BlockCount(inode);
        file.offset = static_cast<std::uint64_t>(std::max<std::int64_t>(Direct(inode, 0), 0)) * header_.blockSize;
        if (blocks <= 1 || Direct(inode, 1) == -1 || !header_.Signed()) return file;
        // Signed images may scatter a file: 12 direct blocks, then indirect tables of
        // (signature, block) pairs, one level and two.
        const std::uint32_t perTable = header_.blockSize / 36;
        std::vector<std::uint64_t> list;
        list.reserve(blocks);
        for (int i = 0; i < 12 && list.size() < blocks; ++i) list.push_back(static_cast<std::uint64_t>(Direct(inode, i)));
        std::vector<std::uint8_t> table(header_.blockSize);
        const auto readTable = [&](std::int64_t at) {
            if (at < 1) throw DamagedPackage("an indirect block is damaged");
            image_.Read(static_cast<std::uint64_t>(at) * header_.blockSize, table.data(), table.size());
        };
        if (list.size() < blocks) {
            readTable(Indirect(inode, 0));
            for (std::uint32_t i = 0; i < perTable && list.size() < blocks; ++i) list.push_back(static_cast<std::uint32_t>(Le32(table.data() + i * 36 + 32)));
        }
        if (list.size() < blocks) {
            readTable(Indirect(inode, 1));
            const std::vector<std::uint8_t> outer = table;
            std::vector<std::uint8_t> inner(header_.blockSize);
            for (std::uint32_t j = 0; j < perTable && list.size() < blocks; ++j) {
                const auto at = static_cast<std::int32_t>(Le32(outer.data() + j * 36 + 32));
                if (at < 1) throw DamagedPackage("an indirect block is damaged");
                image_.Read(static_cast<std::uint64_t>(at) * header_.blockSize, inner.data(), inner.size());
                for (std::uint32_t i = 0; i < perTable && list.size() < blocks; ++i) list.push_back(static_cast<std::uint32_t>(Le32(inner.data() + i * 36 + 32)));
            }
        }
        if (list.size() < blocks) throw DamagedPackage("a file is too large");
        bool contiguous = true;
        for (std::size_t i = 1; i < list.size(); ++i) contiguous = contiguous && list[i] == list[i - 1] + 1;
        if (!contiguous) file.blocks = std::move(list);
        return file;
    }

    Image& image_;
    PfsHeader header_;
    std::vector<std::vector<std::uint8_t>> inodes_;
    std::vector<PfsFile> files_;
    std::vector<std::string> directories_;
};

// The opened game image of a PS4 package: the outer PFS (encrypted) and, inside it,
// pfs_image.dat, the PFSC-compressed PFS with the game's files.
struct OpenedImage {
    std::unique_ptr<RawImage> raw;
    std::unique_ptr<XtsImage> xts;
    std::unique_ptr<Pfs> outer;
    std::unique_ptr<FileImage> innerFile;
    std::unique_ptr<PfscImage> pfsc;
    std::unique_ptr<Pfs> inner;

    Pfs& Files() { return inner ? *inner : *outer; }
};

std::unique_ptr<OpenedImage> OpenImage(Source& source, const Ps4Package& package, const PackageKeys& keys) {
    if (package.pfsSize == 0) throw DamagedPackage("it has no game image");
    std::string lastError = "no key opens it";
    for (const auto& ekpfs : keys.ekpfs) {
        for (const bool newCrypt : {(package.pfsFlags & PfsNewCryptFlag) != 0, (package.pfsFlags & PfsNewCryptFlag) == 0}) {
            try {
                auto opened = std::make_unique<OpenedImage>();
                opened->raw = std::make_unique<RawImage>(source, package.pfsOffset, package.pfsSize);
                const auto header = ReadPfsHeader(*opened->raw);
                Image* outer = opened->raw.get();
                if (header.Encrypted()) {
                    // The XTS keys: HMAC-SHA256 of (1, seed), keyed by the EKPFS (or, for newer
                    // packages, by HMAC-SHA256(EKPFS, seed)); tweak key first, then data key.
                    const Digest base = newCrypt ? HmacSha256(ekpfs, header.seed) : ekpfs;
                    std::array<std::uint8_t, 20> data{1, 0, 0, 0};
                    std::copy(header.seed.begin(), header.seed.end(), data.begin() + 4);
                    const auto key = HmacSha256(base, data);
                    opened->xts = std::make_unique<XtsImage>(*opened->raw, key, header.blockSize / XtsImage::SectorSize);
                    outer = opened->xts.get();
                }
                opened->outer = std::make_unique<Pfs>(*outer);
                if (const auto* image = opened->outer->Find("pfs_image.dat")) {
                    opened->innerFile = std::make_unique<FileImage>(*outer, *image, opened->outer->Header().blockSize);
                    opened->pfsc = std::make_unique<PfscImage>(*opened->innerFile);
                    opened->inner = std::make_unique<Pfs>(*opened->pfsc);
                }
                return opened;
            } catch (const std::exception& failure) {
                lastError = failure.what();
            }
        }
    }
    throw std::runtime_error("the package's game image can't be opened (" + lastError + ")");
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// The metadata entries the game gets under sce_sys, with their names.
std::vector<std::pair<const Entry*, std::string>> SceSysEntries(const Ps4Package& package) {
    std::vector<std::pair<const Entry*, std::string>> list;
    for (const auto& entry : package.entries) {
        if (entry.id < 0x400) continue;  // the package's own tables
        const auto name = EntryName(entry.id);
        if (!name.empty()) list.emplace_back(&entry, name);
    }
    return list;
}

// param.sfo's CATEGORY; empty when it can't be read.
std::string CategoryOf(Source& source, const Ps4Package& package, const PackageKeys& keys) {
    const auto* sfo = package.Find(ParamSfoId);
    if (sfo == nullptr) return {};
    const auto bytes = ReadEntry(source, package, keys, *sfo);
    if (!bytes) return {};
    try {
        return ParseParamSfo(*bytes).category;
    } catch (const std::exception&) {
        return {};
    }
}

// ---- where the files go ----

class Sink {
public:
    virtual ~Sink() = default;
    virtual void Directory(const std::string& path) = 0;
    virtual void BeginFile(const std::string& path) = 0;
    virtual void Write(const std::uint8_t* data, std::size_t count) = 0;
    virtual void EndFile() = 0;
    virtual void Finish() = 0;
    virtual void Abort() noexcept = 0;
};

class FolderSink : public Sink {
public:
    explicit FolderSink(const std::filesystem::path& folder) : folder_(folder) {
        std::error_code error;
        if (!std::filesystem::create_directory(folder_, error)) {
            throw std::system_error(error ? error : std::make_error_code(std::errc::file_exists), "cannot create " + ToUtf8(folder_));
        }
        created_ = true;
        std::ofstream note(folder_ / UnfinishedExtractMarker, std::ios::binary | std::ios::trunc);
        note << "AnyPS5 Launcher is installing a package here. If this file stays, the install was cut off: delete the folder.\n";
        if (!note) throw std::runtime_error("cannot write in " + ToUtf8(folder_));
    }

    void Directory(const std::string& path) override { std::filesystem::create_directories(folder_ / FromUtf8(path)); }

    void BeginFile(const std::string& path) override {
        const auto target = folder_ / FromUtf8(path);
        std::filesystem::create_directories(target.parent_path());
        file_ = std::ofstream(target, std::ios::binary | std::ios::trunc);
        if (!file_) throw std::runtime_error("cannot create " + ToUtf8(target));
        current_ = path;
    }

    void Write(const std::uint8_t* data, std::size_t count) override {
        file_.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(count));
        if (!file_) throw std::runtime_error("cannot write " + current_);
    }

    void EndFile() override {
        file_.close();
        if (!file_) throw std::runtime_error("cannot write " + current_);
    }

    void Finish() override { RemoveTree(folder_ / UnfinishedExtractMarker); }

    void Abort() noexcept override {
        file_.close();
        if (!created_) return;
        try {
            RemoveTree(folder_);
        } catch (...) {
        }
    }

private:
    std::filesystem::path folder_;
    std::ofstream file_;
    std::string current_;
    bool created_ = false;
};

class ZarSink : public Sink {
public:
    explicit ZarSink(const std::filesystem::path& output) : output_(output), partial_(output) {
        partial_ += ".partial";
        std::error_code error;
        if (std::filesystem::exists(partial_, error)) throw std::runtime_error(ToUtf8(partial_) + " is left over from an interrupted install; delete it and try again");
        writer_ = std::make_unique<ZarWriter>(partial_);
    }

    void Directory(const std::string& path) override {
        CheckName(path);
        if (!writer_->MakeDir(path)) throw std::runtime_error("cannot add folder " + path);
    }

    void BeginFile(const std::string& path) override {
        CheckName(path);
        const auto slash = path.rfind('/');
        if (slash != std::string::npos) writer_->MakeDir(path.substr(0, slash));
        if (!writer_->StartFile(path)) throw std::runtime_error("cannot add " + path);
    }

    void Write(const std::uint8_t* data, std::size_t count) override { writer_->Append(data, count); }

    void EndFile() override {}

    void Finish() override {
        writer_->Finish();
        writer_.reset();
        RenameNew(partial_, output_);
    }

    void Abort() noexcept override {
        writer_.reset();
        std::error_code ignored;
        std::filesystem::remove(partial_, ignored);
    }

private:
    static void CheckName(const std::string& path) {
        std::size_t start = 0;
        while (start <= path.size()) {
            const auto end = path.find('/', start);
            const auto part = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!IsSafeArchiveName(part)) throw std::runtime_error("\"" + path + "\" has a name a .zar can't hold; install it as a folder");
            if (end == std::string::npos) break;
            start = end + 1;
        }
    }

    std::filesystem::path output_, partial_;
    std::unique_ptr<ZarWriter> writer_;
};

std::string PlatformProblem(PackagePlatform platform) { return platform == PackagePlatform::Unknown ? N("this isn't a PS4 or PS5 package") : ""; }

constexpr const char* RetailProblem = N("a retail package: only fake (homebrew) packages can be installed, retail ones are sealed with the console's own keys");

PackagePlatform PlatformOfFile(Source& source) {
    std::array<std::uint8_t, 4> magic{};
    if (source.Size() < 4) return PackagePlatform::Unknown;
    source.ReadAt(0, magic.data(), magic.size());
    if (std::memcmp(magic.data(), "\x7F" "CNT", 4) == 0) return PackagePlatform::Ps4;
    if (std::memcmp(magic.data(), "\x7F" "FIH", 4) == 0) return PackagePlatform::Ps5;
    return PackagePlatform::Unknown;
}

// ---- PS5 packages ----

// The package's metadata the game image doesn't have itself.
std::vector<const std::pair<std::string, std::vector<std::uint8_t>>*> Ps5SceSys(Ps5Package& package) {
    std::set<std::string> paths;
    for (const auto& file : package.Files()) paths.insert(Lower(file.path));
    std::vector<const std::pair<std::string, std::vector<std::uint8_t>>*> list;
    for (const auto& item : package.Metadata()) {
        if (paths.count(Lower("sce_sys/" + item.first)) == 0) list.push_back(&item);
    }
    return list;
}

std::vector<std::uint8_t> Ps5Metadata(const Ps5Package& package, const std::string& name) {
    for (const auto& [known, bytes] : package.Metadata()) {
        if (known == name) return bytes;
    }
    return {};
}

void InspectPs5(const std::filesystem::path& path, PackageInfo& info) {
    Ps5Package package(path);
    info.contentId = package.ContentId();
    if (package.Retail()) {
        info.problem = RetailProblem;
        return;
    }
    info.fake = true;
    auto param = Ps5Metadata(package, "param.json");
    info.icon = Ps5Metadata(package, "icon0.png");
    const auto describe = [&] {
        const auto metadata = ParseParamJson(param);
        info.titleId = metadata.titleId;
        info.title = metadata.name;
        info.version = metadata.contentVersion;
        if (info.contentId.empty()) info.contentId = metadata.contentId;
        // Only an application has this; add-ons go without it.
        const auto json = nlohmann::json::parse(param.begin(), param.end(), nullptr, false);
        if (json.is_object() && !json.contains("applicationCategoryType")) {
            info.category = "ac";
            info.problem = N("an add-on (DLC) of a PS5 game: only those of PS4 games can be installed so far");
        }
    };
    try {
        // The game image's own copies are the ones that get installed.
        for (const auto& file : package.Files()) {
            const auto name = Lower(file.path);
            if (name != "sce_sys/param.json" && name != "sce_sys/icon0.png") continue;
            if (file.size > (64u << 20)) throw DamagedPackage(file.path + " is too large");
            std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file.size));
            package.Read(file, 0, bytes.data(), bytes.size());
            (name.ends_with(".json") ? param : info.icon) = std::move(bytes);
        }
    } catch (...) {
        describe();  // for the dialog, which shows the game beside the problem
        throw;
    }
    describe();
    if (info.IsDlc()) return;
    bool program = false;
    for (const auto& file : package.Files()) {
        info.installSize += file.size;
        program = program || Lower(file.path) == "eboot.bin";
    }
    info.fileCount = package.Files().size();
    for (const auto* item : Ps5SceSys(package)) {
        info.installSize += item->second.size();
        ++info.fileCount;
    }
    if (!program) info.problem = N("it has no eboot.bin, so it isn't a whole game");
}

// ---- writing a package's files out ----

struct InstallFile {
    std::string path;
    std::uint64_t size = 0;
    std::function<void(std::uint64_t, std::uint8_t*, std::size_t)> read;  // a part of it
};

struct InstallMetadata {
    std::string name;  // under sce_sys
    std::uint64_t size = 0;
    std::function<std::optional<std::vector<std::uint8_t>>()> read;  // nothing when it can't be opened
};

struct InstallContents {
    std::vector<std::string> directories;
    std::vector<InstallFile> files;
    std::vector<InstallMetadata> metadata;
};

void WriteOut(const InstallContents& contents, const std::filesystem::path& output, bool asZar, JobControl& control) {
    std::error_code error;
    if (std::filesystem::exists(std::filesystem::symlink_status(output, error))) throw std::runtime_error(ToUtf8(output) + " already exists");
    std::uint64_t total = 0;
    for (const auto& file : contents.files) total += file.size;
    for (const auto& item : contents.metadata) total += item.size;
    control.SetTotal(total);
    // The folder the game goes in (<serial> for <serial>\app0): made here when missing,
    // and taken away again when the install doesn't finish.
    const auto parent = output.parent_path();
    const bool madeParent = !std::filesystem::exists(parent, error);
    if (madeParent) {
        std::filesystem::create_directories(parent, error);
        if (error) throw std::system_error(error, "cannot create " + ToUtf8(parent));
    }
    std::unique_ptr<Sink> sink;
    try {
        RequireFreeSpace(parent, total);
        if (asZar) sink = std::make_unique<ZarSink>(output);
        else sink = std::make_unique<FolderSink>(output);
    } catch (...) {
        if (madeParent) std::filesystem::remove(parent, error);
        throw;
    }
    try {
        for (const auto& directory : contents.directories) sink->Directory(directory);
        std::vector<std::uint8_t> buffer(4u << 20);
        for (const auto& file : contents.files) {
            ThrowIfCancelled(control);
            sink->BeginFile(file.path);
            std::uint64_t at = 0;
            while (at < file.size) {
                const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), file.size - at));
                file.read(at, buffer.data(), amount);
                sink->Write(buffer.data(), amount);
                at += amount;
                control.Advance(amount);
                ThrowIfCancelled(control);
            }
            sink->EndFile();
        }
        // The game's sce_sys from the package's metadata: param.sfo or param.json, the icons,
        // trophies... Sealed entries whose key isn't known (some licence files) are left out.
        for (const auto& item : contents.metadata) {
            ThrowIfCancelled(control);
            const auto bytes = item.read();
            control.Advance(item.size);
            if (!bytes) continue;
            sink->BeginFile("sce_sys/" + item.name);
            if (!bytes->empty()) sink->Write(bytes->data(), bytes->size());
            sink->EndFile();
        }
        sink->Finish();
    } catch (...) {
        sink->Abort();
        if (madeParent) std::filesystem::remove(parent, error);
        throw;
    }
}

}

PackageInfo InspectPackage(const std::filesystem::path& path) {
    Source source(path);
    PackageInfo info;
    info.platform = PlatformOfFile(source);
    if (info.platform == PackagePlatform::Unknown) {
        info.problem = PlatformProblem(info.platform);
        return info;
    }
    try {
        if (info.platform == PackagePlatform::Ps5) {
            InspectPs5(path, info);
            return info;
        }
        const auto package = ReadPs4Header(source);
        info.contentId = package.contentId;
        const auto keys = FindKeys(source, package);
        if (const auto* sfo = package.Find(ParamSfoId)) {
            if (const auto bytes = ReadEntry(source, package, keys, *sfo)) {
                try {
                    const auto metadata = ParseParamSfo(*bytes);
                    info.titleId = metadata.titleId;
                    info.title = metadata.name;
                    info.version = metadata.contentVersion;
                    info.category = metadata.category;
                } catch (const std::exception&) {
                }
            }
        }
        if (info.titleId.empty() && info.contentId.size() >= 16) info.titleId = info.contentId.substr(7, 9);
        if (const auto* icon = package.Find(Icon0Id)) {
            if (auto bytes = ReadEntry(source, package, keys, *icon)) info.icon = std::move(*bytes);
        }
        if (keys.ekpfs.empty()) {
            info.problem = RetailProblem;
            return info;
        }
        info.fake = true;
        if (info.category.rfind("gp", 0) == 0) {
            info.problem = N("an update (patch): installing updates isn't supported yet, only games");
            return info;
        }
        if (info.IsDlc() && DlcLabel(info.contentId).empty()) {
            info.problem = N("its content ID can't be read");
            return info;
        }
        if (!IsTitleId(info.titleId)) {
            info.problem = N("its title ID can't be read");
            return info;
        }
        // An add-on that only unlocks what the game already has can come without an image.
        const auto image = info.IsDlc() && package.pfsSize == 0 ? nullptr : OpenImage(source, package, keys);
        const auto files = image ? image->Files().Files() : std::vector<PfsFile>{};
        std::set<std::string> paths;
        for (const auto& file : files) {
            info.installSize += file.size;
            paths.insert(Lower(file.path));
        }
        info.fileCount = files.size();
        for (const auto& [entry, name] : SceSysEntries(package)) {
            if (paths.count(Lower("sce_sys/" + name)) != 0) continue;
            info.installSize += entry->size;
            ++info.fileCount;
        }
    } catch (const std::exception& failure) {
        if (info.problem.empty()) info.problem = failure.what();
    }
    return info;
}

void InstallPackage(const std::filesystem::path& path, const std::filesystem::path& output, bool asZar, JobControl& control) {
    Source source(path);
    const auto platform = PlatformOfFile(source);
    InstallContents contents;
    if (platform == PackagePlatform::Unknown) throw std::runtime_error(PlatformProblem(platform));
    if (platform == PackagePlatform::Ps5) {
        Ps5Package package(path);
        if (package.Retail()) throw std::runtime_error(RetailProblem);
        for (const auto& file : package.Files()) {
            contents.files.push_back({file.path, file.size, [&](std::uint64_t at, std::uint8_t* out, std::size_t count) { package.Read(file, at, out, count); }});
        }
        for (const auto* item : Ps5SceSys(package)) contents.metadata.push_back({item->first, item->second.size(), [item] { return std::optional(item->second); }});
        WriteOut(contents, output, asZar, control);
        return;
    }
    const auto package = ReadPs4Header(source);
    const auto keys = FindKeys(source, package);
    if (keys.ekpfs.empty()) throw std::runtime_error(RetailProblem);
    // Only an add-on can come without an image (see InspectPackage).
    const auto image = package.pfsSize == 0 && CategoryOf(source, package, keys).starts_with("ac") ? nullptr : OpenImage(source, package, keys);
    std::set<std::string> paths;
    if (image) {
        auto& pfs = image->Files();
        contents.directories = pfs.Directories();
        for (const auto& file : pfs.Files()) {
            paths.insert(Lower(file.path));
            const auto view = std::make_shared<FileImage>(pfs.Data(), file, pfs.Header().blockSize);
            contents.files.push_back({file.path, file.size, [view](std::uint64_t at, std::uint8_t* out, std::size_t count) { view->Read(at, out, count); }});
        }
    }
    for (const auto& [entry, name] : SceSysEntries(package)) {
        if (paths.count(Lower("sce_sys/" + name)) != 0) continue;
        contents.metadata.push_back({name, entry->size, [&, entry = entry] { return ReadEntry(source, package, keys, *entry); }});
    }
    WriteOut(contents, output, asZar, control);
}

}
