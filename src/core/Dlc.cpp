#include "core/Dlc.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

#include <nlohmann/json.hpp>

#include "core/FileOps.hpp"
#include "core/I18n.hpp"
#include "core/Metadata.hpp"
#include "core/PkgCrypto.hpp"
#include "core/PkgInstall.hpp"
#include "core/Utf8.hpp"

namespace launcher {

namespace {

constexpr std::string_view FolderPrefix = "addcont";
constexpr std::size_t LongestLabel = 16;

bool Exists(const std::filesystem::path& path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (status.type() == std::filesystem::file_type::none) throw std::system_error(error, "cannot read " + ToUtf8(path));
    return std::filesystem::exists(status);
}

// addcont and a number, as AnyPS5 names them: nothing else in the list may reach a path.
bool IsDlcFolder(std::string_view name) {
    if (!name.starts_with(FolderPrefix)) return false;
    const auto number = name.substr(FolderPrefix.size());
    return !number.empty() && number.size() <= 6 && std::all_of(number.begin(), number.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool IsLabel(std::string_view label) {
    return !label.empty() && label.size() <= LongestLabel && std::all_of(label.begin(), label.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_';
    });
}

std::string ReadText(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) throw std::runtime_error("cannot open " + ToUtf8(file));
    std::string text{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    if (stream.bad()) throw std::runtime_error("cannot read " + ToUtf8(file));
    return text;
}

nlohmann::json ReadList(const std::filesystem::path& home) {
    const auto file = home / DlcListName;
    if (!Exists(file)) return {{"dlc", nlohmann::json::array()}};
    auto document = nlohmann::json::parse(ReadText(file), nullptr, false);
    if (document.is_discarded() || !document.is_object() || !document.contains("dlc") || !document["dlc"].is_array()) {
        throw std::runtime_error(ToUtf8(file) + " can't be read");
    }
    return document;
}

// The folders of replaced add-ons that couldn't be deleted yet (a file in them was in use).
std::vector<std::string> ReadLeftovers(const std::filesystem::path& home) {
    const auto document = ReadList(home);
    std::vector<std::string> leftovers;
    const auto found = document.find("leftovers");
    if (found == document.end() || !found->is_array()) return leftovers;
    for (const auto& item : *found) {
        if (!item.is_string()) continue;
        const auto name = item.get<std::string>();
        if (IsDlcFolder(name) && Exists(home / name)) leftovers.push_back(name);
    }
    return leftovers;
}

void WriteDlc(const std::filesystem::path& home, const std::vector<InstalledDlc>& installed, const std::vector<std::string>& leftovers) {
    nlohmann::json list = nlohmann::json::array();
    for (const auto& dlc : installed) {
        list.push_back({{"folder", dlc.folder}, {"label", dlc.label}, {"contentId", dlc.contentId}, {"title", dlc.title}, {"version", dlc.version}});
    }
    nlohmann::json document{{"version", 1}, {"dlc", list}};
    if (!leftovers.empty()) document["leftovers"] = leftovers;
    WriteFileAtomically(home / DlcListName, document.dump(4) + "\n");
}

// Deletes the leftovers. One that still can't be deleted stays noted for the next time, and
// isn't a failure of the task that has just worked.
void ClearLeftovers(const std::filesystem::path& home, const std::vector<InstalledDlc>& installed, std::vector<std::string> leftovers) {
    const auto cleared = std::erase_if(leftovers, [&](const std::string& folder) {
        try {
            RemoveTree(home / folder);
            return true;
        } catch (const std::exception&) {
            return false;
        }
    });
    if (cleared == 0) return;
    try {
        WriteDlc(home, installed, leftovers);
    } catch (const std::exception&) {  // a folder that is gone is dropped at the next read
    }
}

}

std::string DlcLabel(std::string_view contentId) {
    const auto underscore = contentId.find('_');
    const auto dash = underscore == std::string_view::npos ? underscore : contentId.find('-', underscore);
    if (dash == std::string_view::npos) return {};
    const auto label = contentId.substr(dash + 1);
    return IsLabel(label) ? std::string(label) : std::string();
}

std::vector<InstalledDlc> ReadDlc(const std::filesystem::path& home) {
    const auto document = ReadList(home);
    std::vector<InstalledDlc> installed;
    for (const auto& item : document["dlc"]) {
        if (!item.is_object()) continue;
        const auto text = [&](const char* key) {
            const auto found = item.find(key);
            return found != item.end() && found->is_string() ? found->get<std::string>() : std::string();
        };
        InstalledDlc dlc{text("folder"), text("label"), text("contentId"), text("title"), text("version")};
        std::error_code error;
        if (!IsDlcFolder(dlc.folder) || !IsLabel(dlc.label) || !std::filesystem::is_directory(home / dlc.folder, error)) continue;
        installed.push_back(std::move(dlc));
    }
    return installed;
}

std::vector<std::string> DlcNames(const std::filesystem::path& home) {
    std::vector<std::string> names{DlcListName};
    try {
        for (auto& dlc : ReadDlc(home)) names.push_back(std::move(dlc.folder));
        for (auto& folder : ReadLeftovers(home)) names.push_back(std::move(folder));
    } catch (const std::exception&) {
    }
    return names;
}

int DlcCount(const std::filesystem::path& home) {
    try {
        return static_cast<int>(ReadDlc(home).size());
    } catch (const std::exception&) {
        return 0;
    }
}

InstalledDlc InstallDlc(const std::filesystem::path& package, const std::filesystem::path& home, JobControl& control) {
    const auto info = InspectPackage(package);
    if (!info.problem.empty()) throw std::runtime_error(info.problem);
    if (!info.IsDlc()) throw std::runtime_error("the package isn't an add-on");
    std::error_code error;
    if (!std::filesystem::is_directory(home, error)) throw std::runtime_error(ToUtf8(home) + " isn't there");
    auto installed = ReadDlc(home);
    auto leftovers = ReadLeftovers(home);
    InstalledDlc dlc{{}, DlcLabel(info.contentId), info.contentId, info.title, info.version};
    // A folder that isn't in the list is the player's own: it is left alone.
    for (int number = 0; dlc.folder.empty(); ++number) {
        const auto name = std::string(FolderPrefix) + std::to_string(number);
        if (!Exists(home / name)) dlc.folder = name;
    }
    InstallPackage(package, home / dlc.folder, false, control);

    std::erase_if(installed, [&](const InstalledDlc& old) {
        if (old.label != dlc.label) return false;
        leftovers.push_back(old.folder);
        return true;
    });
    installed.push_back(dlc);
    try {
        WriteDlc(home, installed, leftovers);
    } catch (...) {
        try {
            RemoveTree(home / dlc.folder);
        } catch (const std::exception&) {  // the first failure says more
        }
        throw;
    }
    ClearLeftovers(home, installed, std::move(leftovers));
    return dlc;
}

std::string DlcName(const InstalledDlc& dlc) { return dlc.title.empty() ? dlc.label : dlc.title; }

std::vector<DlcDetails> ListDlc(const std::filesystem::path& home) {
    std::vector<DlcDetails> list;
    for (auto& dlc : ReadDlc(home)) {
        DlcDetails details;
        const auto folder = home / dlc.folder;
        const auto icon = folder / "sce_sys" / "icon0.png";
        std::error_code error;
        if (std::filesystem::is_regular_file(icon, error)) details.icon = icon;
        const auto options = std::filesystem::directory_options::skip_permission_denied;
        for (std::filesystem::recursive_directory_iterator it(folder, options, error), end; !error && it != end; it.increment(error)) {
            std::error_code unread;
            if (!it->is_regular_file(unread)) continue;
            const auto size = it->file_size(unread);
            if (!unread) details.size += size;
            const auto inside = it->path().lexically_relative(folder);
            if (inside.begin() != inside.end() && *inside.begin() != "sce_sys") details.hasFiles = true;
        }
        details.dlc = std::move(dlc);
        list.push_back(std::move(details));
    }
    return list;
}

void RemoveDlc(const std::filesystem::path& home, std::string_view label) {
    auto installed = ReadDlc(home);
    const auto found = std::find_if(installed.begin(), installed.end(), [&](const InstalledDlc& dlc) { return dlc.label == label; });
    if (found == installed.end()) throw std::runtime_error("the add-on isn't installed any more");
    RemoveTree(home / found->folder);
    installed.erase(found);
    auto leftovers = ReadLeftovers(home);
    WriteDlc(home, installed, leftovers);
    ClearLeftovers(home, installed, std::move(leftovers));
}

std::filesystem::path KeptDlcFolder(const std::filesystem::path& userdata, std::string_view serial) { return userdata / "dlc-packages" / FromUtf8(std::string(serial)); }

std::filesystem::path KeepDlcPackage(const std::filesystem::path& package, const std::filesystem::path& userdata, JobControl& control) {
    const auto info = InspectPackage(package);
    if (!info.problem.empty()) throw std::runtime_error(info.problem);
    // Both go into the path.
    const bool plain = std::all_of(info.contentId.begin(), info.contentId.end(), [](char c) { return c == '-' || IsLabel(std::string_view(&c, 1)); });
    if (!info.IsDlc() || !IsTitleId(info.titleId) || DlcLabel(info.contentId).empty() || !plain) throw std::runtime_error("the package isn't an add-on");
    const auto folder = KeptDlcFolder(userdata, info.titleId);
    const auto target = folder / (info.contentId + ".pkg"), partial = folder / (info.contentId + ".pkg.partial");
    std::error_code error;
    if (std::filesystem::equivalent(package, target, error) && !error) return target;

    std::filesystem::create_directories(folder);
    const auto size = std::filesystem::file_size(package);
    RequireFreeSpace(folder, size);
    control.SetTotal(control.Done() + size * 2);
    control.BeginStep(2, 2, N("Keeping a copy of the package"), size * 2);
    std::vector<char> buffer(1 << 20);
    const auto digestOf = [&](const std::filesystem::path& file, std::ofstream* copy) {
        std::ifstream stream(file, std::ios::binary);
        if (!stream) throw std::runtime_error("cannot open " + ToUtf8(file));
        Sha256Stream hash;
        while (stream) {
            ThrowIfCancelled(control);
            stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto count = static_cast<std::size_t>(stream.gcount());
            hash.Update({reinterpret_cast<const std::uint8_t*>(buffer.data()), count});
            if (copy != nullptr && !copy->write(buffer.data(), static_cast<std::streamsize>(count))) throw std::runtime_error("cannot write " + ToUtf8(partial));
            control.Advance(count);
        }
        if (!stream.eof()) throw std::runtime_error("cannot read " + ToUtf8(file));
        return hash.Finish();
    };
    try {
        std::ofstream copy(partial, std::ios::binary | std::ios::trunc);
        if (!copy) throw std::runtime_error("cannot write " + ToUtf8(partial));
        const auto digest = digestOf(package, &copy);
        copy.close();
        if (!copy) throw std::runtime_error("cannot write " + ToUtf8(partial));
        if (digestOf(partial, nullptr) != digest) throw std::runtime_error("the copy of the package isn't the same as the package");
        if (Exists(target)) ReplaceExistingFile(partial, target);
        else RenameNew(partial, target);
    } catch (...) {
        RemoveTreeIfPossible(partial);
        throw;
    }
    return target;
}

std::vector<KeptDlc> ListKeptDlc(const std::filesystem::path& userdata, std::string_view serial) {
    std::vector<KeptDlc> list;
    if (!IsTitleId(serial)) return list;
    std::error_code error;
    for (std::filesystem::directory_iterator it(KeptDlcFolder(userdata, serial), error), end; !error && it != end; it.increment(error)) {
        std::error_code unread;
        if (it->path().extension() != ".pkg" || !it->is_regular_file(unread)) continue;
        try {
            auto info = InspectPackage(it->path());
            if (!info.problem.empty() || !info.IsDlc() || info.titleId != serial) continue;
            KeptDlc kept{it->path(), {{}, DlcLabel(info.contentId), info.contentId, info.title, info.version}, it->file_size(unread), std::move(info.icon)};
            if (unread) kept.size = 0;
            list.push_back(std::move(kept));
        } catch (const std::exception&) {  // damaged: nothing to install
        }
    }
    std::sort(list.begin(), list.end(), [](const KeptDlc& a, const KeptDlc& b) { return a.package < b.package; });
    return list;
}

std::string EntitlementsFor(const std::vector<InstalledDlc>& installed, const std::filesystem::path& home, const std::filesystem::path& own) {
    std::string text = "# Written by AnyPS5 Launcher at each start of the game. Add your own lines to\n# anyps5-entitlements.ini instead.\n";
    std::vector<std::string> placed;  // labels the player gave a folder
    const auto leftovers = ReadLeftovers(home);
    // The same folder however it is written ("addcont1/", or in other letters on Windows).
    const auto same = [&](const std::string& name, const std::string& folder) {
        std::error_code error;
        return std::filesystem::equivalent(home / FromUtf8(name), home / folder, error) && !error;
    };
    if (Exists(own)) {
        auto lines = ReadText(own);
        if (lines.starts_with("\xEF\xBB\xBF")) lines.erase(0, 3);
        std::size_t index = 0;
        for (std::size_t start = 0; start < lines.size();) {
            const auto end = std::min(lines.find('\n', start), lines.size());
            auto line = lines.substr(start, end - start);
            start = end + 1;
            // As AnyPS5 reads them: "LABEL", "LABEL=/folder" or "LABEL /folder".
            line.erase(std::min(line.find_first_of("#;"), line.size()));
            const auto first = line.find_first_not_of(" \t\r");
            if (first == std::string::npos) continue;
            line = line.substr(first, line.find_last_not_of(" \t\r") + 1 - first);
            const auto number = index++;
            const auto delimiter = std::min(line.find_first_of("= \t"), line.size());
            const auto label = line.substr(0, delimiter);
            const bool ours = std::any_of(installed.begin(), installed.end(), [&](const InstalledDlc& dlc) { return dlc.label == label; });
            if (const auto target = line.find_first_not_of("= \t", delimiter); target != std::string::npos) {
                const auto name = line.substr(std::min(line.find_first_not_of('/', target), line.size()));
                std::error_code error;
                const bool usable = !name.empty() && std::filesystem::is_directory(home / FromUtf8(name), error) &&
                                    std::none_of(installed.begin(), installed.end(), [&](const InstalledDlc& dlc) { return dlc.label != label && same(name, dlc.folder); }) &&
                                    std::none_of(leftovers.begin(), leftovers.end(), [&](const std::string& folder) { return same(name, folder); });
                if (ours && !usable) continue;  // listed below, with its folder
                placed.push_back(label);
                text += line + "\n";
                continue;
            }
            if (ours) continue;
            // Without a folder, AnyPS5 takes addcont<place in the file>: another add-on's
            // files when that one is installed there.
            const auto folder = std::string(FolderPrefix) + std::to_string(number);
            const bool taken = std::any_of(installed.begin(), installed.end(), [&](const InstalledDlc& dlc) { return dlc.folder == folder; }) ||
                               std::find(leftovers.begin(), leftovers.end(), folder) != leftovers.end();
            text += label + "=/" + (taken ? "nofiles" + std::to_string(number) : folder) + "\n";
        }
    }
    for (const auto& dlc : installed) {
        if (std::find(placed.begin(), placed.end(), dlc.label) == placed.end()) text += dlc.label + "=/" + dlc.folder + "\n";
    }
    return text;
}

}
