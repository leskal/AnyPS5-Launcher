#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace launcher {

// The folders the relinker reads modules from: the standard ones, then a title's
// own --module-dir folders, without repeats.
std::vector<std::string> ModuleFolders(const std::vector<std::string>& extra = {});

// The game's own folder, beside eboot.bin, as a module folder: some games keep modules
// there (PPSA03671's libcohtml.Prospero.prx). The relinker takes it as "--module-dir .".
inline constexpr std::string_view RootModuleFolder = ".";

// A module folder as a path inside a package: the root is "".
std::string PackageFolder(const std::string& folder);
// A file of a module folder as a path inside a package, with "/".
std::string ModuleFile(const std::string& folder, const std::string& name);

// .prx, .sprx and .suprx, in any case.
bool IsModuleName(std::string_view name);
// Whether a file of a module folder is one of its modules (when it's ELF or SELF): in the
// game's own folder only files named as modules, so eboot.bin and the data stay out.
bool InModuleFolder(const std::string& folder, std::string_view name);

// "Convert SELF to ELF" keeps each original SELF module as <name>.self.
inline constexpr std::string_view SelfBackupSuffix = ".self";
bool IsSelfBackup(std::string_view name);

// The relinker writes each converted module beside the original as
// <name>.guest.prx.
inline constexpr std::string_view GuestModuleSuffix = ".guest.prx";
bool IsGuestModule(std::string_view name);

enum class ModuleKind {
    NotModule,
    Elf,
    Self,
};

// From a file's first four bytes, the way title_run.py's is_module() decides.
ModuleKind ModuleKindOf(std::span<const std::uint8_t> head);

}
