#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace launcher {

void WriteFileAtomically(const std::filesystem::path& target, std::string_view contents);

// The whole file, or nullopt when there is none. One that is there but can't be read
// (an antivirus holds it for a moment) is tried again shortly, then throws: a caller
// that takes it for a missing one would write over what it holds.
std::optional<std::string> ReadFileIfThere(const std::filesystem::path& file);

// The date and time a name starts with, as in the launcher's logs and backups
// ("2026-12-22_10-58-03"); empty when it doesn't start with one.
std::string_view StampOf(std::string_view name);

// True when the path is a folder, false when there is none; throws when that can't be told.
bool FolderThere(const std::filesystem::path& path);

// Everything under a folder, each folder before what is in it; links aren't followed.
// Throws, naming it, when a folder in it can't be read, so nothing is left out unnoticed.
std::vector<std::filesystem::directory_entry> EntriesUnder(const std::filesystem::path& folder);

// A file's time as Unix milliseconds.
std::int64_t UnixMilliseconds(std::filesystem::file_time_type time);

void ReplaceExistingFile(const std::filesystem::path& source, const std::filesystem::path& target);

void RenameNew(const std::filesystem::path& source, const std::filesystem::path& target);

// Gives a file or folder the date (last write) of another, read-only ones too. False when it can't.
bool CopyDate(const std::filesystem::path& from, const std::filesystem::path& to);

// Copies a file or folder tree, replacing files of the same name. The copies keep the
// dates of the originals: PS4 trophies, for one, are dated by their file.
void CopyTree(const std::filesystem::path& source, const std::filesystem::path& target, std::error_code& error);

// Moves a file or folder to a new path. On the same drive this is a rename; to
// another drive the tree is copied (CopyTree) and the source deleted once the copy is
// complete. Never overwrites: the target must not exist.
void MoveTree(const std::filesystem::path& source, const std::filesystem::path& target);

// Moves every file under `source` to the same place under `target`, replacing a
// file of the same name there; folders are merged, and `source` is deleted at the
// end. Works across drives (copies, then deletes). Can be run again after a failure.
void MergeTree(const std::filesystem::path& source, const std::filesystem::path& target);

// Deletes a file or folder tree, retrying for a few seconds while something still
// holds a file and clearing read-only flags. Throws when it can't.
void RemoveTree(const std::filesystem::path& path);

// RemoveTree for a temporary folder: one that can't be deleted now is left behind.
void RemoveTreeIfPossible(const std::filesystem::path& path);

// True when every file under `original` is also under `copy`, byte for byte
// (`copy` may hold more).
bool HoldsCopyOf(const std::filesystem::path& copy, const std::filesystem::path& original);

void RequireFreeSpace(const std::filesystem::path& folder, std::uint64_t bytes);

std::string FormatBytes(std::uint64_t bytes);

// Windows' own error texts arrive in the system's ANSI code page (Greek, for
// example), not UTF-8, and a game's title can hold broken characters. These give text
// the window can show and JSON can hold (nlohmann's dump throws on anything else).
std::string ReadableText(std::string text);
std::string ReadableError(const std::error_code& error);

}
