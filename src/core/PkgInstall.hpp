#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "core/Job.hpp"

// Installing a game from a package file (.pkg): what it holds, and writing its files out
// as a game folder or a .zar the library reads like a dump.
//
// PS4 packages (magic "\x7FCNT") open when they are fake (homebrew) packages: made with the
// zero passcode or sealed with the well-known fake keys. Retail packages are sealed with
// the console's own keys and can't be opened. PS5 packages ("\x7FFIH") are recognised but
// not installed yet: their game image is compressed with Oodle, which isn't supported.
// Games are installed, and add-ons (DLC) of PS4 games (Dlc.hpp); updates aren't.

namespace launcher {

enum class PackagePlatform { Unknown, Ps4, Ps5 };

struct PackageInfo {
    PackagePlatform platform = PackagePlatform::Unknown;
    bool fake = false;  // a homebrew package the launcher can open
    std::string contentId;
    std::string titleId;
    std::string title;
    std::string version;
    std::string category;          // param.sfo CATEGORY: gd a game, gp an update, ac add-on content
    std::uint64_t installSize = 0;  // the bytes of the files it installs
    std::uint64_t fileCount = 0;
    std::vector<std::uint8_t> icon;  // icon0.png, if it has one
    std::string problem;             // why it can't be installed; empty when it can

    bool IsDlc() const { return category.starts_with("ac"); }
};

// Reads a package's header, metadata and file list. Throws only when the file can't be read.
PackageInfo InspectPackage(const std::filesystem::path& package);

// Writes the game (or add-on) in a PS4 package to output: a new folder (its files, with sce_sys
// from the package's metadata), or a new .zar holding the same. Neither may exist yet.
// A folder being written holds UnfinishedExtractMarker until it is complete, and a
// failed or cancelled install deletes what it wrote.
void InstallPackage(const std::filesystem::path& package, const std::filesystem::path& output, bool asZar, JobControl& control);

}
