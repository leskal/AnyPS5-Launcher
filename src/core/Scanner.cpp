#include "core/Scanner.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <system_error>

#include <nlohmann/json.hpp>

#include "core/AnyPS5.hpp"
#include "core/Dlc.hpp"
#include "core/Encryption.hpp"
#include "core/FileOps.hpp"
#include "core/Install.hpp"
#include "core/Modules.hpp"
#include "core/Package.hpp"
#include "core/Utf8.hpp"

namespace launcher {

namespace {

bool HoldsModule(PackageReader& package, const std::string& folder, const std::vector<std::string>& files) {
    for (const auto& name : files) {
        if (IsSelfBackup(name) || IsGuestModule(name) || !IsModuleName(name)) continue;
        const auto head = package.ReadHead(ModuleFile(folder, name), 4);
        if (head && ModuleKindOf(*head) != ModuleKind::NotModule) return true;
    }
    return false;
}

}

std::vector<std::string> KnownModuleDirectories(PackageReader& package) {
    std::vector<std::string> found;
    try {
        if (HoldsModule(package, std::string(RootModuleFolder), package.ListFiles(""))) found.emplace_back(RootModuleFolder);
    } catch (const std::exception&) {
    }
    for (const char* folder : {"Media/Modules", "Media/Plugins"}) {
        try {
            if (package.IsDirectory(folder) && HoldsModule(package, folder, package.ListFiles(folder))) found.emplace_back(folder);
        } catch (const std::exception&) {
        }
    }
    return found;
}

std::vector<std::string> FindModuleDirectories(PackageReader& package) {
    constexpr int MaxDepth = 4;
    constexpr std::size_t MaxFolders = 4000;  // a big game's data folders aren't walked for ever
    const auto standard = ModuleFolders();
    std::vector<std::string> found;
    std::vector<std::pair<std::string, int>> pending{{std::string(), 0}};
    std::size_t visited = 0;
    std::vector<std::string> files;
    std::vector<std::string> children;
    while (!pending.empty() && visited < MaxFolders) {
        auto [folder, depth] = std::move(pending.back());
        pending.pop_back();
        ++visited;
        try {
            package.ListChildren(folder, files, children);
        } catch (const std::exception&) {
            continue;  // an unreadable folder holds nothing we can use
        }
        const auto name = folder.empty() ? std::string(RootModuleFolder) : folder;  // "." beside eboot.bin
        if (HoldsModule(package, name, files)) found.push_back(name);
        if (depth >= MaxDepth) continue;
        for (const auto& child : children) {
            std::string low = child;
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (folder.empty() && (low == "sce_sys" || std::find(standard.begin(), standard.end(), low) != standard.end())) continue;
            pending.emplace_back(folder.empty() ? child : folder + "/" + child, depth + 1);
        }
    }
    std::sort(found.begin(), found.end());
    return found;
}

namespace {

constexpr std::string_view ParamJson = "sce_sys/param.json";
constexpr std::string_view ParamSfo = "sce_sys/param.sfo";
constexpr std::string_view Icon = "sce_sys/icon0.png";
constexpr std::string_view ChangeInfo = "sce_sys/changeinfo/changeinfo.xml";
constexpr std::string_view Eboot = "eboot.bin";
constexpr std::string_view UnwrappedEboot = "eboot.elf";

bool HasZarExtension(const std::filesystem::path& path) {
    auto extension = ToUtf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".zar";
}

bool IsPartial(const std::filesystem::path& path) {
    return ToUtf8(path.extension()) == ".partial";
}

bool HasMetadata(PackageReader& package) {
    return package.FileSize(ParamJson).has_value() || package.FileSize(ParamSfo).has_value();
}

GameEntry ReadEntry(PackageReader& package, const ScanOptions& options) {
    GameEntry entry;
    if (auto json = package.ReadAll(ParamJson, options.maxMetadataSize)) {
        entry.metadata = ParseParamJson(*json, options.preferredLocale);
    } else if (auto sfo = package.ReadAll(ParamSfo, options.maxMetadataSize)) {
        entry.metadata = ParseParamSfo(*sfo);
    } else {
        throw std::runtime_error("no sce_sys/param.json or sce_sys/param.sfo");
    }
    const auto classify = [&](std::string_view file) {
        auto info = ClassifyExecutable(*package.ReadHead(file, ExecutableHeadSize));
        if (info.kind != ExecutableKind::Elf) return info;
        const auto size = package.FileSize(file);
        if (!size) return info;
        if (auto reason = ElfEncryption(*size, [&](std::uint64_t offset, std::uint64_t length) { return package.ReadRange(file, offset, length); })) {
            info = {ExecutableKind::ElfEncrypted, *reason};
        }
        return info;
    };
    if (package.ReadHead(Eboot, ExecutableHeadSize)) entry.executable = classify(Eboot);
    if (package.ReadHead(UnwrappedEboot, ExecutableHeadSize)) entry.unwrapped = classify(UnwrappedEboot);
    entry.moduleDirs = KnownModuleDirectories(package);
    for (const auto& folder : ModuleFolders(entry.moduleDirs)) {
        const auto inside = PackageFolder(folder);
        if (!package.IsDirectory(inside)) continue;
        for (const auto& name : package.ListFiles(inside)) {
            if (IsSelfBackup(name) || IsGuestModule(name) || !InModuleFolder(folder, name)) continue;
            const auto head = package.ReadHead(ModuleFile(folder, name), 4);
            if (!head) continue;
            const auto kind = ModuleKindOf(*head);
            if (kind == ModuleKind::Elf) ++entry.modules.elf;
            else if (kind == ModuleKind::Self) ++entry.modules.self;
        }
    }
    if (const auto size = package.FileSize(Icon); size && *size <= options.maxIconSize) {
        entry.icon = package.ReadRange(Icon, 0, *size);
    }
    entry.amprPack = ReadAmprPackSummary(package);
    try {  // only informative: a broken changeinfo never hides the game
        if (auto xml = package.ReadAll(ChangeInfo, options.maxMetadataSize)) {
            entry.changes = ParseChangeInfo(std::string_view(reinterpret_cast<const char*>(xml->data()), xml->size()));
        }
    } catch (const std::exception&) {
    }
    return entry;
}

// The parent of an app0 game folder or an app0.zar, which already has AnyPS5's
// layout: unless it's the games folder itself, or it holds a second app0 or
// app0.zar. Anything else in it (the player's files, devlog and temp0 from an older launcher) stays.
std::filesystem::path App0Parent(const std::filesystem::path& game, const std::filesystem::path& root) {
    if (!IsApp0Name(game.filename()) && !IsApp0ZarName(game.filename())) return {};
    const auto parent = game.parent_path();
    std::error_code error;
    if (parent.empty() || std::filesystem::equivalent(parent, root, error)) return {};
    for (std::filesystem::directory_iterator it(parent, error), end; !error && it != end; it.increment(error)) {
        const auto name = it->path().filename();
        if (name != game.filename() && (IsApp0Name(name) || IsApp0ZarName(name))) return {};
    }
    return error ? std::filesystem::path{} : parent;
}

bool IsExcluded(const std::filesystem::path& path, const std::vector<std::filesystem::path>& excluded) {
    std::error_code error;
    for (const auto& candidate : excluded) {
        if (std::filesystem::equivalent(path, candidate, error)) return true;
    }
    return false;
}

// --- Scan cache --------------------------------------------------------------------

constexpr int ScanCacheVersion = 3;  // 3: modules beside eboot.bin (moduleDirs ".")

// What a folder game's entry is read from (see ReadEntry), relative to its folder.
constexpr const char* FingerprintFiles[] = {"sce_sys/param.json", "sce_sys/param.sfo", "sce_sys/icon0.png", "sce_sys/changeinfo/changeinfo.xml", "eboot.bin", "eboot.elf", AmprIndexName};
// The module folders ReadEntry may count: ModuleFolders() and KnownModuleDirectories'.
constexpr const char* FingerprintFolders[] = {"sce_module", "sce_modules", "prx", "Media/Modules", "Media/Plugins"};

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::uint64_t Fnv1a(std::string_view text) {
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    return hash;
}

std::string Hex(std::uint64_t value) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(value));
    return text;
}

// Size and modification time, or "-" when it isn't a file.
void Stamp(std::string& out, const std::filesystem::path& file) {
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    if (error) {
        out += "-;";
        return;
    }
    const auto time = std::filesystem::last_write_time(file, error);
    out += std::to_string(size) + ":" + std::to_string(error ? 0 : static_cast<long long>(time.time_since_epoch().count())) + ";";
}

// Changes whenever a file the scan reads from a folder game changes: a few stats and a
// listing of each module folder, instead of reading the files.
std::string FolderFingerprint(const std::filesystem::path& folder) {
    std::string out;
    for (const char* file : FingerprintFiles) Stamp(out, folder / file);
    std::vector<std::pair<std::string, std::filesystem::path>> files;
    for (const char* modules : FingerprintFolders) {
        out += '|';
        out += modules;
        out += '=';
        files.clear();
        std::error_code error;
        for (std::filesystem::directory_iterator it(folder / modules, error), end; !error && it != end; it.increment(error)) {
            files.emplace_back(ToUtf8(it->path().filename()), it->path());
        }
        std::sort(files.begin(), files.end());
        for (const auto& [name, path] : files) {
            out += name;
            out += '=';
            Stamp(out, path);
        }
    }
    // The modules beside eboot.bin (KnownModuleDirectories' "."): only files named as modules.
    out += "|.=";
    files.clear();
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        auto name = ToUtf8(it->path().filename());
        if (IsModuleName(name)) files.emplace_back(std::move(name), it->path());
    }
    std::sort(files.begin(), files.end());
    for (const auto& [name, path] : files) {
        out += name;
        out += '=';
        Stamp(out, path);
    }
    return Hex(Fnv1a(out)) + Hex(out.size());
}

std::string ZarFingerprint(const std::filesystem::path& file) {
    std::string out;
    Stamp(out, file);
    return out;
}

const char* KindName(ExecutableKind kind) {
    switch (kind) {
    case ExecutableKind::Missing: return "missing";
    case ExecutableKind::Elf: return "elf";
    case ExecutableKind::ElfUnsupported: return "elf-unsupported";
    case ExecutableKind::ElfEncrypted: return "elf-encrypted";
    case ExecutableKind::Self: return "self";
    case ExecutableKind::Unknown: return "unknown";
    }
    return "unknown";
}

std::optional<ExecutableKind> KindFromName(const std::string& name) {
    for (const auto kind : {ExecutableKind::Missing, ExecutableKind::Elf, ExecutableKind::ElfUnsupported, ExecutableKind::ElfEncrypted, ExecutableKind::Self, ExecutableKind::Unknown}) {
        if (name == KindName(kind)) return kind;
    }
    return std::nullopt;
}

nlohmann::json ExecutableJson(const ExecutableInfo& info) {
    return {{"kind", KindName(info.kind)}, {"detail", info.detail}};
}

ExecutableInfo ExecutableFromJson(const nlohmann::json& json) {
    const auto kind = KindFromName(json.at("kind").get<std::string>());
    if (!kind) throw std::runtime_error("unknown executable kind");
    return {*kind, json.at("detail").get<std::string>()};
}

// What ReadEntry (and TryZar) found; the places are the walk's, not the cache's.
nlohmann::json EntryJson(const GameEntry& entry) {
    nlohmann::json json{
        {"titleId", entry.metadata.titleId},
        {"name", entry.metadata.name},
        {"contentVersion", entry.metadata.contentVersion},
        {"contentId", entry.metadata.contentId},
        {"category", entry.metadata.category},
        {"source", entry.metadata.source},
        {"executable", ExecutableJson(entry.executable)},
        {"modulesElf", entry.modules.elf},
        {"modulesSelf", entry.modules.self},
        {"moduleDirs", entry.moduleDirs},
        {"layout", static_cast<int>(entry.layout)},
        {"innerPrefix", entry.innerPrefix},
        {"iconSize", entry.icon.size()},
    };
    if (entry.unwrapped) json["unwrapped"] = ExecutableJson(*entry.unwrapped);
    if (entry.amprPack) json["amprPack"] = {{"files", entry.amprPack->files}, {"bytes", entry.amprPack->bytes}, {"problem", entry.amprPack->problem}};
    auto& changes = json["changes"] = nlohmann::json::array();
    for (const auto& note : entry.changes) changes.push_back({{"version", note.version}, {"text", note.text}});
    return json;
}

GameEntry EntryFromJson(const nlohmann::json& json) {
    GameEntry entry;
    entry.metadata.titleId = json.at("titleId").get<std::string>();
    // Folders are named after it, so it's checked as it is when read from the dump.
    if (!entry.metadata.titleId.empty() && !IsTitleId(entry.metadata.titleId)) throw std::runtime_error("not a title ID");
    entry.metadata.name = json.at("name").get<std::string>();
    entry.metadata.contentVersion = json.at("contentVersion").get<std::string>();
    entry.metadata.contentId = json.at("contentId").get<std::string>();
    entry.metadata.category = json.at("category").get<std::string>();
    entry.metadata.source = json.at("source").get<std::string>();
    entry.executable = ExecutableFromJson(json.at("executable"));
    if (const auto unwrapped = json.find("unwrapped"); unwrapped != json.end()) entry.unwrapped = ExecutableFromJson(*unwrapped);
    if (const auto ampr = json.find("amprPack"); ampr != json.end()) {
        entry.amprPack = AmprPackSummary{ampr->at("files").get<int>(), ampr->at("bytes").get<std::uint64_t>(), ampr->at("problem").get<std::string>()};
    }
    entry.modules.elf = json.at("modulesElf").get<int>();
    entry.modules.self = json.at("modulesSelf").get<int>();
    entry.moduleDirs = json.at("moduleDirs").get<std::vector<std::string>>();
    const auto layout = json.at("layout").get<int>();
    if (layout < 0 || layout > static_cast<int>(ZarLayout::Nested)) throw std::runtime_error("unknown layout");
    entry.layout = static_cast<ZarLayout>(layout);
    entry.innerPrefix = json.at("innerPrefix").get<std::string>();
    for (const auto& note : json.at("changes")) entry.changes.push_back({note.at("version").get<std::string>(), note.at("text").get<std::string>()});
    return entry;
}

// The cache of one scan: read at the start, written at the end with only the games
// this scan found, so games that are gone drop out. Icons are kept as files beside the
// index (icons\<hash of the game's place>.png). Any trouble with it only means reading
// the games again.
class ScanCache {
public:
    explicit ScanCache(const ScanOptions& options) : folder_(options.cacheFolder) {
        if (folder_.empty()) return;
        header_ = {{"version", ScanCacheVersion}, {"tag", options.cacheTag}, {"locale", options.preferredLocale}};
        std::ifstream in(folder_ / ScanCacheIndex, std::ios::binary);
        if (!in) return;
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto document = nlohmann::json::parse(text, nullptr, false);
        if (!document.is_object()) return;
        for (const auto& [key, value] : header_.items()) {
            if (document.value(key, nlohmann::json()) != value) return;  // another version or language
        }
        if (auto games = document.find("games"); games != document.end() && games->is_object()) old_ = std::move(*games);
    }

    // The cached entry for this place, if its fingerprint still matches.
    std::optional<GameEntry> Find(const std::filesystem::path& location, const std::string& fingerprint) {
        if (folder_.empty()) return std::nullopt;
        const auto key = ToUtf8(location);
        const auto found = old_.find(key);
        if (found == old_.end() || !found->is_object()) return std::nullopt;
        try {
            if (found->value("fingerprint", std::string()) != fingerprint) return std::nullopt;
            auto entry = EntryFromJson(found->at("entry"));
            const auto iconSize = found->at("entry").at("iconSize").get<std::uint64_t>();
            if (iconSize > 0) {
                std::ifstream in(IconFile(key), std::ios::binary);
                entry.icon.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                if (entry.icon.size() != iconSize) return std::nullopt;
            }
            new_[key] = *found;
            return entry;
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }

    void Put(const std::filesystem::path& location, const std::string& fingerprint, const GameEntry& entry) {
        if (folder_.empty()) return;
        const auto key = ToUtf8(location);
        try {
            if (!entry.icon.empty()) {
                std::filesystem::create_directories(folder_ / "icons");
                WriteFileAtomically(IconFile(key), std::string_view(reinterpret_cast<const char*>(entry.icon.data()), entry.icon.size()));
            }
            nlohmann::json value{{"fingerprint", fingerprint}, {"entry", EntryJson(entry)}};
            // Text that isn't UTF-8 (a folder's name on Linux can be) throws here, so it
            // costs this game its place in the cache and not all of them theirs in Save.
            static_cast<void>(nlohmann::json(key).dump());
            static_cast<void>(value.dump());
            new_[key] = std::move(value);
        } catch (const std::exception&) {
            // Not kept: read again next time.
        }
    }

    void Save() {
        if (folder_.empty()) return;
        try {
            std::filesystem::create_directories(folder_);
            auto document = header_;
            document["games"] = new_;
            WriteFileAtomically(folder_ / ScanCacheIndex, document.dump());
            // Icons of games that are gone.
            std::set<std::string> kept;
            for (const auto& [key, value] : new_.items()) kept.insert(ToUtf8(IconFile(key).filename()));
            std::error_code error;
            for (std::filesystem::directory_iterator it(folder_ / "icons", error), end; !error && it != end; it.increment(error)) {
                if (!kept.contains(ToUtf8(it->path().filename()))) std::filesystem::remove(it->path(), error);
            }
        } catch (const std::exception&) {
        }
    }

private:
    std::filesystem::path IconFile(const std::string& key) const {
        return folder_ / "icons" / (Hex(Fnv1a(key)) + ".png");
    }

    std::filesystem::path folder_;
    nlohmann::json header_;
    nlohmann::json old_ = nlohmann::json::object();
    nlohmann::json new_ = nlohmann::json::object();
};

class Scanner {
public:
    explicit Scanner(const ScanOptions& options) : options_(options), cache_(options) {}

    ScanResult Run() {
        for (const auto& root : options_.roots) ScanRoot(root);
        cache_.Save();
        std::sort(result_.folders.begin(), result_.folders.end());
        result_.folders.erase(std::unique(result_.folders.begin(), result_.folders.end()), result_.folders.end());
        std::sort(result_.games.begin(), result_.games.end(), [](const GameEntry& left, const GameEntry& right) {
            if (left.metadata.name != right.metadata.name) return left.metadata.name < right.metadata.name;
            return left.location < right.location;
        });
        return std::move(result_);
    }

private:
    void ScanRoot(const std::filesystem::path& root) {
        std::error_code error;
        if (!std::filesystem::is_directory(root, error)) {
            Problem(root, "games folder does not exist or is not a folder");
            return;
        }
        if (IsExcluded(root, options_.excluded)) return;
        root_ = root;
        result_.folders.push_back(root);
        if (TryFolder(root)) return;
        std::filesystem::recursive_directory_iterator walker(root, std::filesystem::directory_options::skip_permission_denied, error);
        if (error) {
            Problem(root, error.message());
            return;
        }
        const std::filesystem::recursive_directory_iterator end;
        while (walker != end) {
            const auto& item = *walker;
            if (item.is_symlink(error)) {
                walker.disable_recursion_pending();
            } else if (item.is_directory(error)) {
                if (IsPartial(item.path()) || IsExcluded(item.path(), options_.excluded) || TryFolder(item.path())) walker.disable_recursion_pending();
                else result_.folders.push_back(item.path());
            } else if (item.is_regular_file(error) && HasZarExtension(item.path())) {
                TryZar(item.path());
            }
            const auto current = item.path();
            walker.increment(error);
            if (error) {
                Problem(current, "scan stopped here: " + error.message());
                return;
            }
        }
    }

    bool TryFolder(const std::filesystem::path& folder) {
        std::error_code error;
        if (std::filesystem::is_regular_file(folder / UnfinishedExtractMarker, error)) {
            Problem(folder, "an unfinished .zar to folder conversion (it was interrupted); delete this folder and convert again");
            return true;
        }
        if (std::filesystem::is_regular_file(folder / GameHomeMarker, error)) {
            if (std::filesystem::is_regular_file(folder / "app0.zar", error)) TryZar(folder / "app0.zar", folder);
            else if (!TryGameFolder(folder / "app0", folder)) Problem(folder, "set up for AnyPS5, but app0\\ holds no game");
            return true;
        }
        return TryGameFolder(folder, {});
    }

    bool TryGameFolder(const std::filesystem::path& folder, const std::filesystem::path& home) {
        FolderPackage package(folder);
        try {
            if (!HasMetadata(package) || !package.FileSize(Eboot)) return false;
            Watch(folder);
            Watch(folder / "sce_sys");
            for (const char* modules : FingerprintFolders) Watch(folder / modules);
            Watch(home);
            const auto fingerprint = FolderFingerprint(folder);
            auto cached = cache_.Find(folder, fingerprint);
            if (cached) ++result_.fromCache;
            auto entry = cached ? std::move(*cached) : ReadEntry(package, options_);
            if (!cached) cache_.Put(folder, fingerprint, entry);
            entry.location = folder;
            entry.home = home;
            if (home.empty()) entry.app0Parent = App0Parent(folder, root_);
            Watch(entry.app0Parent);
            entry.format = PackageFormat::Folder;
            result_.games.push_back(std::move(entry));
        } catch (const std::exception& failure) {
            Problem(folder, failure.what());
        }
        return true;
    }

    void TryZar(const std::filesystem::path& file, const std::filesystem::path& home = {}) {
        Watch(home);
        Watch(file.parent_path());
        const auto fingerprint = ZarFingerprint(file);
        if (auto cached = cache_.Find(file, fingerprint)) {
            ++result_.fromCache;
            cached->location = file;
            cached->home = home;
            if (home.empty()) cached->app0Parent = App0Parent(file, root_);
            cached->format = PackageFormat::Zar;
            result_.games.push_back(std::move(*cached));
            return;
        }
        try {
            const auto archive = ZarArchive::Open(file);
            std::string prefix;
            auto layout = ZarLayout::Root;
            {
                ZarPackage rootPackage(archive, {});
                if (!HasMetadata(rootPackage)) {
                    std::vector<std::string> candidates;
                    for (const auto& name : archive->RootDirectories()) {
                        ZarPackage nested(archive, name + "/");
                        if (HasMetadata(nested)) candidates.push_back(name + "/");
                    }
                    if (candidates.empty()) throw std::runtime_error("no sce_sys/param.json at the archive root or one folder down");
                    if (candidates.size() > 1) throw std::runtime_error("more than one top-level folder holds a game");
                    prefix = candidates.front();
                    layout = ZarLayout::Nested;
                }
            }
            ZarPackage package(archive, prefix);
            auto entry = ReadEntry(package, options_);
            entry.location = file;
            entry.home = home;
            if (home.empty()) entry.app0Parent = App0Parent(file, root_);
            entry.format = PackageFormat::Zar;
            entry.layout = layout;
            entry.innerPrefix = prefix;
            cache_.Put(file, fingerprint, entry);
            result_.games.push_back(std::move(entry));
        } catch (const std::exception& failure) {
            Problem(file, failure.what());
        }
    }

    void Problem(const std::filesystem::path& location, std::string message) {
        result_.problems.push_back({location, std::move(message)});
    }

    void Watch(const std::filesystem::path& folder) {
        std::error_code error;
        if (!folder.empty() && std::filesystem::is_directory(folder, error)) result_.folders.push_back(folder);
    }

    const ScanOptions& options_;
    ScanCache cache_;
    ScanResult result_;
    std::filesystem::path root_;
};

}

ScanResult Scan(const ScanOptions& options) {
    auto result = Scanner(options).Run();
    for (auto& game : result.games) game.dlc = DlcCount(HomeFor(game));
    return result;
}

bool SameScan(const ScanResult& left, const ScanResult& right) {
    return left.games == right.games && left.problems == right.problems;
}

namespace {

bool SameName(std::string_view left, std::string_view right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
}

// The parts of path below folder ("a/b" for folder/a/b, none for folder itself), or
// nothing when it isn't in folder. Names compare ignoring ASCII case, as Windows does.
std::optional<std::vector<std::string>> Below(const std::filesystem::path& path, const std::filesystem::path& folder) {
    if (folder.empty()) return std::nullopt;
    const auto child = path.lexically_normal();
    const auto parent = folder.lexically_normal();
    auto at = child.begin();
    for (const auto& part : parent) {
        if (part.empty()) continue;  // a trailing separator
        if (at == child.end() || !SameName(ToUtf8(*at), ToUtf8(part))) return std::nullopt;
        ++at;
    }
    std::vector<std::string> rest;
    for (; at != child.end(); ++at) {
        if (!at->empty()) rest.push_back(ToUtf8(*at));
    }
    return rest;
}

bool StartsWithFolder(const std::vector<std::string>& rest, std::string_view folder) {
    // True also when rest is the start of folder: "Media" made on the way to Media/Modules.
    std::size_t index = 0;
    while (!folder.empty() && index < rest.size()) {
        const auto slash = folder.find('/');
        if (!SameName(rest[index], folder.substr(0, slash))) return false;
        folder = slash == std::string_view::npos ? std::string_view() : folder.substr(slash + 1);
        ++index;
    }
    return true;
}

// The add-ons' list or one of their folders, whose number GameEntry::dlc holds.
bool IsDlcName(std::string_view name) { return name == DlcListName || name.starts_with("addcont"); }

// A change at rest inside the game's own files.
bool InsideGameMatters(const GameEntry& game, const std::vector<std::string>& rest) {
    if (game.format == PackageFormat::Zar || rest.empty()) return true;
    const auto first = Lower(rest.front());
    if (first == Eboot || first == UnwrappedEboot || first == "sce_sys" || first == UnfinishedExtractMarker || first == AmprIndexName) return true;
    if (rest.size() == 1 && IsModuleName(first)) return true;  // a module beside eboot.bin
    if (rest.size() == 1 && IsDlcName(first)) return true;     // a game folder that isn't set up keeps its add-ons here
    for (const auto& folder : ModuleFolders(game.moduleDirs)) {
        if (StartsWithFolder(rest, folder)) return true;
    }
    for (const char* folder : FingerprintFolders) {
        if (StartsWithFolder(rest, folder)) return true;
    }
    return false;
}

}

bool AffectsScan(const std::filesystem::path& changed, const ScanResult& known, const std::vector<std::filesystem::path>& excluded) {
    for (const auto& folder : excluded) {
        if (Below(changed, folder)) return false;
    }
    // The most specific first: a set-up folder game's files are in its home's app0\.
    for (const auto& game : known.games) {
        if (const auto rest = Below(changed, game.location)) return InsideGameMatters(game, *rest);
    }
    for (const auto& game : known.games) {
        // Only the folder itself and what the scan looks for in it; not the exe, the
        // logs or the saves that sit beside the exe while the game runs.
        const auto rest = Below(changed, game.home);
        if (!rest) continue;
        if (rest->size() > 1) return false;
        if (rest->empty()) return true;
        const auto name = Lower(rest->front());
        return name == Lower(GameHomeMarker) || name == "app0" || name == "app0.zar" || name == UnfinishedExtractMarker || IsDlcName(name);
    }
    // Anything else can be a new game, a game going away, or a folder an app0 game
    // shares (which stops it being that game's set-up folder).
    return true;
}

std::map<std::string, std::vector<std::size_t>> GroupByTitleId(const std::vector<GameEntry>& games) {
    std::map<std::string, std::vector<std::size_t>> groups;
    for (std::size_t index = 0; index < games.size(); ++index) groups[games[index].metadata.titleId].push_back(index);
    return groups;
}

bool IsApp0Name(const std::filesystem::path& name) {
    const auto text = ToUtf8(name);
    return TargetIsWindows ? Lower(text) == "app0" : text == "app0";
}

bool IsApp0ZarName(const std::filesystem::path& name) {
    const auto text = ToUtf8(name);
    return TargetIsWindows ? Lower(text) == "app0.zar" : text == "app0.zar";
}

std::string_view ToString(PackageFormat format) {
    return format == PackageFormat::Zar ? "zar" : "folder";
}

std::string_view ToString(ZarLayout layout) {
    switch (layout) {
    case ZarLayout::NotApplicable: return "";
    case ZarLayout::Root: return "app0 at root";
    case ZarLayout::Nested: return "nested folder";
    }
    return "";
}

std::unique_ptr<PackageReader> OpenGamePackage(const GameEntry& game) {
    if (game.format == PackageFormat::Zar) return std::make_unique<ZarPackage>(ZarArchive::Open(game.location), game.innerPrefix);
    return std::make_unique<FolderPackage>(game.location);
}

}
