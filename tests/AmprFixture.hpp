#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "Fixtures.hpp"

// Dumps repacked for ampr_emu, made the way its packer makes them (AmprPackTests.cpp).
namespace amprfixture {

struct PackOptions {
    bool crcFile = true;
    std::vector<std::string> loose;  // listed in the index, but left in app0
};

// Writes ampr_assets.index, ampr_assets-000.pak (and ampr_assets.index.crc) into app0
// for the given files, as ampr_emu's packer lays them out: 16 KiB blocks, LZ4 where it
// saves space, raw where it doesn't. The files themselves aren't written.
void WritePack(const std::filesystem::path& app0, const fixture::Tree& files, const PackOptions& options = {});

// Assets as a game has them: text that compresses, noise that doesn't, more than one
// block, a Greek name and an empty file.
fixture::Tree Assets();

}
