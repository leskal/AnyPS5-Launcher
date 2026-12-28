#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Reading a fake or debug PS5 package ("\x7FFIH"). It holds, in this order of nesting:
//   the header      little-endian; where the outer file system and the metadata are, and a
//                   byte that is 0x80 for a retail package (sealed with the console's keys)
//   the metadata    a "\x7FCNT" container (big-endian), whose plain entries go in sce_sys
//   the outer PFS   with two files: pfs_image.dat, the game image, and naps_pkg_layout.dat,
//                   which says where each 256 KiB of the game image is stored and how. It is
//                   plain, or encrypted with a key that comes from the package's passcode:
//                   only the tools' default one, all zeros, is known here
//   the game image  a PFS stored in blocks, plain or compressed (Kraken.hpp); its superblock,
//                   inodes and folders come after the last file
//
// Ported from SharpEmu (src/SharpEmu.HLE/FileSystem/Pkg: Ps5Fih.cs, Ps5Naps.cs, Ps5OuterPfs.cs
// and Ps5InnerImage.cs at 0d1edf0), Copyright (C) 2026 SharpEmu Emulator Project,
// GPL-2.0-or-later. The encrypted outer PFS isn't from there: it was worked out from packages.

namespace launcher {

struct Ps5PackageFile {
    std::string path;           // in the game's folder, with '/'
    std::uint64_t offset = 0;   // in the game image
    std::uint64_t size = 0;
};

class Ps5Package {
public:
    // Reads the header and the metadata. Throws when the file can't be read or is damaged.
    explicit Ps5Package(const std::filesystem::path& package);
    ~Ps5Package();

    // Sealed with the console's keys: only the header was read.
    bool Retail() const { return retail_; }
    const std::string& ContentId() const { return contentId_; }

    // The plain metadata entries, named as under sce_sys, with their bytes.
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& Metadata() const { return metadata_; }

    // The game's files; the first call opens the game image. Empty without one, or with an empty
    // one (an add-on that only unlocks what the game has). Throws when it is sealed with another
    // passcode, damaged or not supported.
    const std::vector<Ps5PackageFile>& Files();

    // Reads count bytes of a file from position.
    void Read(const Ps5PackageFile& file, std::uint64_t position, std::uint8_t* out, std::size_t count);

private:
    struct Image;

    void ReadAt(std::uint64_t offset, std::uint8_t* out, std::size_t count);
    void ReadMetadata(std::uint64_t at);

    std::ifstream stream_;
    std::uint64_t size_ = 0;
    bool retail_ = false;
    std::uint64_t pfsOffset_ = 0, pfsSize_ = 0, superblock_ = 0;
    std::uint64_t metadataSectors_ = 0;  // added to the sector numbers of an encrypted PFS's own blocks
    std::vector<std::uint8_t> keys_;     // the package's list of its keys
    std::string contentId_;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> metadata_;
    std::unique_ptr<Image> image_;
};

}
