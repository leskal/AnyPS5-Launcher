#include "core/Shortcut.hpp"

#include <algorithm>
#include <cctype>

#include "core/Utf8.hpp"

namespace launcher {

namespace {

void Put(std::string& out, std::uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out += static_cast<char>((value >> (8 * i)) & 0xFF);
}

// Names Windows keeps for devices, with any extension.
bool ReservedName(std::string_view name) {
    std::string stem(name.substr(0, name.find('.')));
    std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return true;
    if (!stem.starts_with("COM") && !stem.starts_with("LPT")) return false;
    const auto number = stem.substr(3);
    return (number.size() == 1 && number[0] >= '1' && number[0] <= '9') || number == "\xC2\xB9" || number == "\xC2\xB2" || number == "\xC2\xB3";  // also ¹ ² ³
}

// A path as a desktop entry's value: it must stay as it is, control characters included.
std::string EscapedPath(std::string_view path) {
    std::string out;
    for (const char c : path) {
        if (c == '\\') out += "\\\\";
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out += c;
    }
    return out;
}

// A program's path (or name) between the quotes of an Exec line.
std::string ExecPath(std::string_view path) {
    std::string quoted;
    for (const char c : path) {
        if (c == '"' || c == '`' || c == '$' || c == '\\') quoted += '\\';
        if (c == '%') quoted += '%';  // a field code otherwise
        quoted += c;
    }
    return EscapedPath(quoted);
}

}

std::string IcoFile(std::span<const IconImage> images) {
    std::string out;
    Put(out, 0, 2);
    Put(out, 1, 2);  // an icon
    Put(out, static_cast<std::uint32_t>(images.size()), 2);
    auto offset = static_cast<std::uint32_t>(6 + 16 * images.size());
    for (const auto& image : images) {
        const auto side = static_cast<std::uint32_t>(image.side >= 256 ? 0 : image.side);  // 0 stands for 256
        Put(out, side, 1);
        Put(out, side, 1);
        Put(out, 0, 2);  // no palette
        Put(out, 1, 2);
        Put(out, 32, 2);
        Put(out, static_cast<std::uint32_t>(image.png.size()), 4);
        Put(out, offset, 4);
        offset += static_cast<std::uint32_t>(image.png.size());
    }
    for (const auto& image : images) out.append(reinterpret_cast<const char*>(image.png.data()), image.png.size());
    return out;
}

std::string ShortcutFileName(std::string_view gameName, std::string_view fallback) {
    std::string name;
    for (const char c : gameName) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) {
            // "Game: Part" becomes "Game Part".
            if (!name.empty() && name.back() != ' ') name += ' ';
            continue;
        }
        if (c == ' ' && (name.empty() || name.back() == ' ')) continue;
        name += c;
    }
    if (name.size() > 120) {
        std::size_t end = 120;
        while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) --end;  // not inside a character
        name.resize(end);
    }
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    if (name.empty() || ReservedName(name)) return std::string(fallback);
    return name;
}

bool DesktopEntryStarts(std::string_view entry, std::string_view exeName, std::string_view serial) {
    const std::string end = "/" + ExecPath(exeName) + "\" --play " + std::string(serial);
    while (!entry.empty()) {
        const auto line = entry.substr(0, entry.find('\n'));
        if (line.starts_with("Exec=")) {
            constexpr std::string_view start = "Exec=\"";
            if (!line.starts_with(start) || !line.ends_with(end) || line.size() < start.size() + end.size()) return false;
            // One quoted program and nothing before it: a quote inside its path is escaped.
            const auto program = line.substr(start.size(), line.size() - start.size() - end.size());
            for (auto quote = program.find('"'); quote != std::string_view::npos; quote = program.find('"', quote + 1)) {
                if (quote == 0 || program[quote - 1] != '\\') return false;
            }
            return true;
        }
        entry.remove_prefix(std::min(entry.size(), line.size() + 1));
    }
    return false;
}

std::string GameDesktopEntry(std::string_view gameName, const std::filesystem::path& exe, std::string_view serial, const std::filesystem::path& icon) {
    // A value's own escapes: "\" is written "\\"; a line can't be broken.
    const auto value = [](std::string_view text) {
        std::string out;
        for (const char c : text) {
            if (c == '\\') out += "\\\\";
            else out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
        }
        return out;
    };
    return "[Desktop Entry]\nType=Application\nName=" + value(gameName) + "\nExec=\"" + ExecPath(ToUtf8(exe)) + "\" --play " + std::string(serial) + "\nIcon=" + EscapedPath(ToUtf8(icon)) +
           "\nTerminal=false\nCategories=Game;\n";
}

}
