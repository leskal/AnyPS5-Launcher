#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace fixture {

// Writes tests/data/fake-ps4-passcode.pkg (CUSA99901, label TESTGAME00000001) as an add-on
// package: its param.sfo's CATEGORY is category ("ac"). Without files it has no game image either, as
// an add-on that only unlocks what the game already has.
inline void WriteDlcPackage(const std::filesystem::path& target, bool files = true, const char* category = "ac") {
    std::ifstream source(std::filesystem::path(LAUNCHER_SOURCE_DIR) / "tests" / "data" / "fake-ps4-passcode.pkg", std::ios::binary);
    std::vector<char> bytes{std::istreambuf_iterator<char>(source), std::istreambuf_iterator<char>()};
    const std::string game("gd\0\0", 4);
    const auto at = std::search(bytes.begin(), bytes.end(), game.begin(), game.end());
    if (at == bytes.end()) throw std::runtime_error("the test package has no CATEGORY");
    std::copy_n(category, 2, at);
    if (!files) std::fill_n(bytes.begin() + 0x418, 8, '\0');  // the image's size
    std::ofstream stream(target, std::ios::binary | std::ios::trunc);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!stream) throw std::runtime_error("cannot write the test package");
}

}
