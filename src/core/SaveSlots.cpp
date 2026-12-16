#include "core/SaveSlots.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

#include <nlohmann/json.hpp>

#include "core/FileOps.hpp"
#include "core/SaveBackup.hpp"
#include "core/Utf8.hpp"
#include "core/ZipStore.hpp"

namespace launcher {

namespace {

// AnyPS5's SaveDataParam, as its .param files hold it (libSceSaveData.native).
constexpr std::size_t ParamTitle = 0;
constexpr std::size_t ParamSubTitle = 128;
constexpr std::size_t ParamDetail = 256;
constexpr std::size_t ParamTime = 1288;  // after user_param and its padding
constexpr std::size_t ParamSize = 1328;

struct Param {
    std::string title;
    std::string subTitle;
    std::string detail;
    std::int64_t time = 0;
};

std::string Field(const std::vector<char>& bytes, std::size_t offset, std::size_t size) {
    const auto* start = bytes.data() + offset;
    const auto* end = std::find(start, start + size, '\0');
    return {start, end};
}

std::optional<Param> ReadParam(const std::filesystem::path& file) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error) || std::filesystem::file_size(file, error) != ParamSize || error) return std::nullopt;
    std::ifstream stream(file, std::ios::binary);
    std::vector<char> bytes(ParamSize);
    if (!stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return std::nullopt;
    Param param;
    param.title = Field(bytes, ParamTitle, 128);
    param.subTitle = Field(bytes, ParamSubTitle, 128);
    param.detail = Field(bytes, ParamDetail, 1024);
    std::memcpy(&param.time, bytes.data() + ParamTime, sizeof(param.time));  // little-endian, as on the PC
    return param;
}

std::int64_t UnixTime(std::filesystem::file_time_type time) {
    // No clock_cast in GCC 12: go through the two clocks' "now".
    const auto system = std::chrono::system_clock::now() + std::chrono::duration_cast<std::chrono::system_clock::duration>(time - std::filesystem::file_time_type::clock::now());
    return std::chrono::duration_cast<std::chrono::seconds>(system.time_since_epoch()).count();
}

// Every file under folder, as (prefix + relative path with forward slashes, file).
void AddTree(std::vector<std::pair<std::string, std::filesystem::path>>& files, const std::string& prefix, const std::filesystem::path& folder) {
    std::error_code error;
    if (!std::filesystem::is_directory(folder, error)) return;
    for (std::filesystem::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        if (!it->is_regular_file(error)) continue;
        auto relative = ToUtf8(it->path().lexically_relative(folder));
        std::replace(relative.begin(), relative.end(), '\\', '/');
        files.emplace_back(prefix + relative, it->path());
    }
}

void AddFile(std::vector<std::pair<std::string, std::filesystem::path>>& files, const std::string& name, const std::filesystem::path& file) {
    std::error_code error;
    if (std::filesystem::is_regular_file(file, error)) files.emplace_back(name, file);
}

// A save's place, relative to the game's saves folder: the folders and files
// that make it up, whether there or not.
std::vector<std::string> SlotPlaces(const SaveSlot& slot) {
    if (slot.kind == SaveSlot::Kind::Memory) return {"_sd_mem/" + slot.name + ".bin", "_sd_mem/" + slot.name + ".param", "_sd_mem/" + slot.name + ".journal"};
    return {"_sd/" + slot.name, "_sd/" + slot.name + ".param", "_sd/" + slot.name + ".blocks", "_sd_backup/" + slot.name};
}

bool PlainName(std::string_view name) {
    return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:") == std::string_view::npos;
}

bool Digits(std::string_view text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// "u1/slot0": the name of a memory save.
bool MemoryName(std::string_view name) {
    const auto slash = name.find('/');
    if (slash == std::string_view::npos) return false;
    const auto user = name.substr(0, slash);
    const auto slot = name.substr(slash + 1);
    return user.size() > 1 && user[0] == 'u' && (Digits(user.substr(1)) || (user[1] == '-' && Digits(user.substr(2)))) && slot.starts_with("slot") && Digits(slot.substr(4));
}

bool ValidSlot(const SaveSlot& slot) {
    return slot.kind == SaveSlot::Kind::Memory ? MemoryName(slot.name) : PlainName(slot.name);
}

bool SlotThere(const std::filesystem::path& saves, const SaveSlot& slot) {
    std::error_code error;
    for (const auto& place : SlotPlaces(slot)) {
        if (std::filesystem::exists(std::filesystem::symlink_status(saves / FromUtf8(place), error))) return true;
    }
    return false;
}

void RemoveSlot(const std::filesystem::path& saves, const SaveSlot& slot) {
    std::error_code error;
    for (const auto& place : SlotPlaces(slot)) {
        const auto path = saves / FromUtf8(place);
        if (std::filesystem::exists(std::filesystem::symlink_status(path, error))) RemoveTree(path);
    }
}

void Fill(SaveSlot& slot, const Layout& layout, std::string_view serial) {
    const auto saves = layout.Saves(serial);
    std::error_code error;
    std::filesystem::file_time_type newest{};
    bool any = false;
    if (slot.kind == SaveSlot::Kind::Folder) {
        slot.gameBackup = std::filesystem::is_directory(saves / "_sd_backup" / FromUtf8(slot.name), error);
        const auto icon = saves / "_sd" / FromUtf8(slot.name) / "sce_sys" / "icon0.png";
        if (std::filesystem::is_regular_file(icon, error)) slot.icon = icon;
    }
    for (const auto& [name, file] : SaveSlotFiles(layout, serial, slot)) {
        slot.size += std::filesystem::file_size(file, error);
        ++slot.files;
        const auto time = std::filesystem::last_write_time(file, error);
        if (!error && (!any || time > newest)) {
            newest = time;
            any = true;
        }
    }
    const auto param = ReadParam(saves / (slot.kind == SaveSlot::Kind::Memory ? "_sd_mem" : "_sd") / FromUtf8(slot.name + ".param"));
    if (param) {
        slot.title = param->title;
        slot.subTitle = param->subTitle;
        slot.detail = param->detail;
        slot.savedAt = param->time;
    }
    if (slot.savedAt <= 0 && any) slot.savedAt = UnixTime(newest);
}

// The game's saves folder in a profile, beside which work in progress is kept.
std::filesystem::path Staging(const Layout& layout, std::string_view serial) {
    return layout.Saves(serial).parent_path() / (std::string(serial) + ".restoring");
}

nlohmann::json ReadJson(ZipReader& reader, const std::string& name) {
    const auto* entry = reader.Find(name);
    if (entry == nullptr || entry->size > 64 * 1024) return nlohmann::json();
    const auto bytes = reader.ReadAll(*entry);
    return nlohmann::json::parse(bytes.begin(), bytes.end(), nullptr, false);
}

// Whether a zip entry belongs to the save, by its name.
bool InSlot(const std::string& name, const ExportedSave& save) {
    if (save.kind == SaveSlot::Kind::Memory) {
        return name == "_sd_mem/" + save.name + ".bin" || name == "_sd_mem/" + save.name + ".param" || name == "_sd_mem/" + save.name + ".journal";
    }
    return name.starts_with("_sd/" + save.name + "/") || name == "_sd/" + save.name + ".param" || name == "_sd/" + save.name + ".blocks" ||
           name.starts_with("_sd_backup/" + save.name + "/");
}

// Moves what staging holds into the game's saves, in place of the save's current files.
void PutInPlace(const std::filesystem::path& staging, const std::filesystem::path& saves, const SaveSlot& slot) {
    RemoveSlot(saves, slot);
    std::filesystem::create_directories(saves);
    MergeTree(staging, saves);
    if (slot.kind == SaveSlot::Kind::Folder) std::filesystem::create_directories(saves / "_sd" / FromUtf8(slot.name));
}

}

std::vector<SaveSlot> ListSaveSlots(const Layout& layout, std::string_view serial) {
    std::vector<SaveSlot> slots;
    const auto saves = layout.Saves(serial);
    std::error_code error;
    for (std::filesystem::directory_iterator it(saves / "_sd", error), end; !error && it != end; it.increment(error)) {
        if (!it->is_directory(error)) continue;
        SaveSlot slot;
        slot.name = ToUtf8(it->path().filename());
        if (!PlainName(slot.name)) continue;
        Fill(slot, layout, serial);
        slots.push_back(std::move(slot));
    }
    error.clear();
    for (std::filesystem::directory_iterator users(saves / "_sd_mem", error), end; !error && users != end; users.increment(error)) {
        if (!users->is_directory(error)) continue;
        std::error_code inner;
        for (std::filesystem::directory_iterator it(users->path(), inner), stop; !inner && it != stop; it.increment(inner)) {
            if (!it->is_regular_file(inner) || it->path().extension() != ".bin") continue;
            SaveSlot slot;
            slot.kind = SaveSlot::Kind::Memory;
            slot.name = ToUtf8(users->path().filename()) + "/" + ToUtf8(it->path().stem());
            if (!MemoryName(slot.name)) continue;
            Fill(slot, layout, serial);
            slots.push_back(std::move(slot));
        }
    }
    std::sort(slots.begin(), slots.end(), [](const SaveSlot& a, const SaveSlot& b) { return a.savedAt != b.savedAt ? a.savedAt > b.savedAt : a.name < b.name; });
    return slots;
}

std::vector<std::pair<std::string, std::filesystem::path>> SaveSlotFiles(const Layout& layout, std::string_view serial, const SaveSlot& slot) {
    std::vector<std::pair<std::string, std::filesystem::path>> files;
    if (!ValidSlot(slot)) return files;
    const auto saves = layout.Saves(serial);
    if (slot.kind == SaveSlot::Kind::Memory) {
        for (const char* ext : {".bin", ".param", ".journal"}) AddFile(files, "_sd_mem/" + slot.name + ext, saves / "_sd_mem" / FromUtf8(slot.name + ext));
    } else {
        AddTree(files, "_sd/" + slot.name + "/", saves / "_sd" / FromUtf8(slot.name));
        AddFile(files, "_sd/" + slot.name + ".param", saves / "_sd" / FromUtf8(slot.name + ".param"));
        AddFile(files, "_sd/" + slot.name + ".blocks", saves / "_sd" / FromUtf8(slot.name + ".blocks"));
        AddTree(files, "_sd_backup/" + slot.name + "/", saves / "_sd_backup" / FromUtf8(slot.name));
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::vector<SavedGame> ListSavedGames(const Layout& layout) {
    std::vector<SavedGame> games;
    std::error_code error;
    for (std::filesystem::directory_iterator it(layout.Profile() / "saves", error), end; !error && it != end; it.increment(error)) {
        if (!it->is_directory(error)) continue;
        const auto serial = ToUtf8(it->path().filename());
        if (serial.ends_with(".restoring")) continue;
        const auto slots = ListSaveSlots(layout, serial);
        if (slots.empty()) continue;
        SavedGame game;
        game.serial = serial;
        game.saves = static_cast<int>(slots.size());
        for (const auto& slot : slots) {
            game.size += slot.size;
            game.savedAt = std::max(game.savedAt, slot.savedAt);
        }
        game.backups = static_cast<int>(ListSaveBackups(layout, serial).size());
        games.push_back(std::move(game));
    }
    std::sort(games.begin(), games.end(), [](const SavedGame& a, const SavedGame& b) { return a.savedAt != b.savedAt ? a.savedAt > b.savedAt : a.serial < b.serial; });
    return games;
}

std::filesystem::path DeleteSaveSlot(const Layout& layout, std::string_view serial, const SaveSlot& slot, JobControl& control) {
    if (!ValidSlot(slot)) throw std::runtime_error("\"" + slot.name + "\" isn't the name of a save");
    const auto saves = layout.Saves(serial);
    if (!SlotThere(saves, slot)) throw std::runtime_error("the save " + slot.name + " is no longer there");
    const auto kept = BackUpSaves(layout, serial, control);
    RemoveSlot(saves, slot);
    return kept;
}

std::optional<std::filesystem::path> CopySaveSlot(const Layout& layout, std::string_view serial, const SaveSlot& slot, const std::string& toProfile,
                                                  JobControl& control) {
    if (!ValidSlot(slot)) throw std::runtime_error("\"" + slot.name + "\" isn't the name of a save");
    if (!IsValidProfileName(toProfile) || toProfile == layout.profile) throw std::runtime_error("\"" + toProfile + "\" isn't another profile");
    const Layout target{layout.userdata, layout.library, toProfile};
    std::error_code error;
    if (!std::filesystem::is_directory(target.Profile(), error)) throw std::runtime_error("there is no profile " + toProfile);
    if (!std::filesystem::exists(target.ProfileFile(), error)) CreateProfile(target);
    const auto files = SaveSlotFiles(layout, serial, slot);
    if (files.empty()) throw std::runtime_error("the save " + slot.name + " is no longer there");

    std::uint64_t total = 0;
    for (const auto& [name, file] : files) total += std::filesystem::file_size(file, error);
    control.SetTotal(total + 1);
    const auto staging = Staging(target, serial);
    std::filesystem::remove_all(staging, error);
    try {
        for (const auto& [name, file] : files) {
            ThrowIfCancelled(control);
            const auto destination = staging / FromUtf8(name);
            std::filesystem::create_directories(destination.parent_path());
            std::filesystem::copy_file(file, destination, std::filesystem::copy_options::overwrite_existing);
            std::filesystem::last_write_time(destination, std::filesystem::last_write_time(file));
            if (FileMd5(file) != FileMd5(destination)) throw std::runtime_error("the copy of " + name + " isn't the same as the original");
            control.Advance(std::filesystem::file_size(file, error));
        }
        std::optional<std::filesystem::path> kept;
        if (SlotThere(target.Saves(serial), slot) && HasSaves(target, serial)) kept = BackUpSaves(target, serial, control);
        PutInPlace(staging, target.Saves(serial), slot);
        std::filesystem::remove_all(staging, error);
        control.Advance(1);
        return kept;
    } catch (...) {
        std::filesystem::remove_all(staging, error);
        throw;
    }
}

void ExportSaveSlot(const Layout& layout, std::string_view serial, const SaveSlot& slot, const std::filesystem::path& target, JobControl& control) {
    auto files = SaveSlotFiles(layout, serial, slot);
    if (files.empty()) throw std::runtime_error("the save " + slot.name + " is no longer there");
    const nlohmann::json info{{"version", 1},
                              {"titleId", std::string(serial)},
                              {"kind", slot.kind == SaveSlot::Kind::Memory ? "memory" : "folder"},
                              {"name", slot.name},
                              {"title", slot.title},
                              {"subTitle", slot.subTitle},
                              {"savedAt", slot.savedAt}};
    auto infoFile = target;
    infoFile += ".info";
    WriteFileAtomically(infoFile, info.dump(4) + "\n");
    files.emplace_back(SaveExportInfo, infoFile);
    std::error_code error;
    try {
        ZipFilesTo(files, target, control);
    } catch (...) {
        std::filesystem::remove(infoFile, error);
        throw;
    }
    std::filesystem::remove(infoFile, error);
}

ExportedSave ReadExportedSave(const std::filesystem::path& zip) {
    ZipReader reader(zip);
    const auto info = ReadJson(reader, SaveExportInfo);
    if (!info.is_object() || !info.contains("titleId") || !info["titleId"].is_string() || !info.contains("name") || !info["name"].is_string()) {
        throw std::runtime_error("this zip isn't a save exported by the launcher (it has no " + std::string(SaveExportInfo) + ")");
    }
    ExportedSave save;
    save.serial = info["titleId"].get<std::string>();
    save.name = info["name"].get<std::string>();
    save.kind = info.value("kind", std::string()) == "memory" ? SaveSlot::Kind::Memory : SaveSlot::Kind::Folder;
    if (info.contains("title") && info["title"].is_string()) save.title = info["title"].get<std::string>();
    SaveSlot slot;
    slot.kind = save.kind;
    slot.name = save.name;
    if (!ValidSlot(slot) || !PlainName(save.serial)) throw std::runtime_error("the exported save has a name that can't be used: " + save.name);
    for (const auto& entry : reader.Entries()) {
        if (entry.name == SaveExportInfo) continue;
        if (!SafeZipName(entry.name) || !InSlot(entry.name, save)) throw std::runtime_error("the exported save holds a file that isn't part of it: " + entry.name);
        save.size += entry.size;
    }
    return save;
}

std::optional<std::filesystem::path> ImportSaveSlot(const Layout& layout, std::string_view serial, const std::filesystem::path& zip, JobControl& control) {
    const auto save = ReadExportedSave(zip);
    if (save.serial != serial) throw std::runtime_error("this save belongs to " + save.serial + ", not to " + std::string(serial));
    SaveSlot slot;
    slot.kind = save.kind;
    slot.name = save.name;
    ZipReader reader(zip);
    control.SetTotal(save.size + 1);
    const auto staging = Staging(layout, serial);
    std::error_code error;
    std::filesystem::remove_all(staging, error);
    try {
        // Every file unpacked and its CRC-32 checked before anything is replaced.
        for (const auto& entry : reader.Entries()) {
            if (entry.name == SaveExportInfo) continue;
            const auto target = staging / FromUtf8(entry.name);
            std::filesystem::create_directories(target.parent_path());
            reader.Extract(entry, target, control);
        }
        std::optional<std::filesystem::path> kept;
        if (SlotThere(layout.Saves(serial), slot) && HasSaves(layout, serial)) kept = BackUpSaves(layout, serial, control);
        PutInPlace(staging, layout.Saves(serial), slot);
        std::filesystem::remove_all(staging, error);
        control.Advance(1);
        return kept;
    } catch (...) {
        std::filesystem::remove_all(staging, error);
        throw;
    }
}

}
