// What a mod name and a mod file path from a server have to look like before
// they become folder and file names on this machine.
//
// Windows drops a trailing dot or space from a name part and maps the device
// names (CON, NUL, COM1 ...) to devices whatever the extension, so a check that
// reads the extension of the name as sent does not see the file that is
// written. Those names are refused on every system: a mod has to install the
// same everywhere.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace larecomp::browser {

// ASCII letters only, so the result does not depend on the locale.
inline std::string FoldAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return out;
}

inline bool IsDeviceName(std::string_view part) {
    std::string_view base = part.substr(0, part.find('.'));
    while (!base.empty() && base.back() == ' ') base.remove_suffix(1);
    const std::string name = FoldAscii(base);
    static constexpr std::string_view kNames[] = {"con",    "prn",     "aux",   "nul",
                                                  "conin$", "conout$", "clock$"};
    for (std::string_view device : kNames)
        if (name == device) return true;
    if (name.size() >= 4 && (name.starts_with("com") || name.starts_with("lpt"))) {
        const std::string_view number = std::string_view(name).substr(3);
        if (number.size() == 1 && number[0] >= '0' && number[0] <= '9') return true;
        // The superscript digits 1, 2 and 3, in UTF-8.
        if (number == "\xC2\xB9" || number == "\xC2\xB2" || number == "\xC2\xB3") return true;
    }
    return false;
}

// One folder or file name.
inline bool ValidPart(std::string_view part) {
    if (part.empty() || part.front() == '.' || part.back() == '.' || part.back() == ' ') return false;
    for (const char c : part) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos)
            return false;
    }
    return !IsDeviceName(part);
}

inline bool ValidModName(std::string_view name) {
    if (name.empty() || name.size() > 64) return false;
    for (const char c : name)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
              c == '-' || c == '.'))
            return false;
    return ValidPart(name);
}

// A path inside a mod folder, parts separated by '/'. It must stay inside that
// folder and must not name a file Windows would run.
inline bool ValidModPath(std::string_view path) {
    if (path.empty() || path.size() > 400) return false;
    size_t start = 0;
    std::string_view last;
    for (;;) {
        const size_t slash = path.find('/', start);
        last = path.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (!ValidPart(last)) return false;
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    const size_t dot = last.rfind('.');
    if (dot == std::string_view::npos) return true;
    const std::string extension = FoldAscii(last.substr(dot));
    static constexpr std::string_view kBlocked[] = {
        ".exe", ".dll",       ".bat",         ".cmd",    ".com", ".ps1", ".psm1", ".psd1",
        ".vbs", ".vbe",       ".js",          ".jse",    ".wsf", ".wsh", ".hta",  ".msi",
        ".msp", ".mst",       ".scr",         ".pif",    ".cpl", ".msc", ".jar",  ".reg",
        ".lnk", ".url",       ".scf",         ".inf",    ".sys", ".sh",  ".appref-ms",
        ".gadget",            ".application"};
    for (std::string_view blocked : kBlocked)
        if (extension == blocked) return false;
    return true;
}

}  // namespace larecomp::browser
