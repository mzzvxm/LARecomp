// Where EXPORT PHOTO and EXPORT ALBUM write, and the words the game's boxes use for it.
//
// The folder is "LARecomp" in the player's Pictures folder on every system. The caller
// looks up what only the system knows (the Windows known folder, the text of Linux's
// user-dirs.dirs); the rules are here, on UTF-8 strings, so one test program can check
// all three systems.

#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace larecomp::photo_folder {

enum class Os { kWindows, kMac, kLinux };

struct Places {
    Os os = Os::kLinux;
    std::string home;       // HOME; USERPROFILE on Windows
    std::string pictures;   // Windows: the Pictures known folder, empty if it has none
    std::string user_dirs;  // Linux: the text of user-dirs.dirs, empty if there is none
    std::string user_root;  // the folder of the saves
};

inline bool IsSeparator(Os os, char c) { return c == '/' || (os == Os::kWindows && c == '\\'); }

inline std::string Join(Os os, std::string_view left, std::string_view right) {
    std::string out(left);
    if (!out.empty() && !IsSeparator(os, out.back())) out += os == Os::kWindows ? '\\' : '/';
    out += right;
    return out;
}

// XDG_PICTURES_DIR from user-dirs.dirs. The file's lines are shell assignments whose value
// is "$HOME/..." or an absolute path. Empty when the file does not name a folder of its
// own; "$HOME/" is how the file says there is none.
inline std::string XdgPicturesDir(std::string_view text, std::string_view home) {
    constexpr std::string_view kKey = "XDG_PICTURES_DIR=\"";
    std::string found;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
        if (!line.starts_with(kKey)) continue;
        line.remove_prefix(kKey.size());

        std::string value;
        if (line.starts_with("$HOME")) {
            value = home;
            line.remove_prefix(5);
            if (!line.empty() && line.front() != '/' && line.front() != '"') continue;
        } else if (!line.starts_with('/')) {
            continue;
        }
        size_t i = 0;
        for (; i < line.size() && line[i] != '"'; ++i) {
            if (line[i] == '\\' && i + 1 < line.size()) ++i;
            value += line[i];
        }
        if (i == line.size()) continue;  // no closing quote
        while (value.size() > 1 && value.back() == '/') value.pop_back();
        found = value == home ? std::string() : value;  // the last line counts, as in a shell
    }
    return found;
}

// "LARecomp" in the Pictures folder, empty when the system names no such folder.
inline std::string InPictures(const Places& places) {
    std::string pictures;
    if (places.os == Os::kWindows) {
        pictures = places.pictures;
    } else if (!places.home.empty()) {
        if (places.os == Os::kLinux) pictures = XdgPicturesDir(places.user_dirs, places.home);
        if (pictures.empty()) pictures = Join(places.os, places.home, "Pictures");
    }
    return pictures.empty() ? std::string() : Join(places.os, pictures, "LARecomp");
}

// The folder used before, beside the saves. It stays for a Pictures folder that cannot
// be written.
inline std::string BesideSaves(const Places& places) {
    return Join(places.os, places.user_root.empty() ? std::string_view(".") : std::string_view(places.user_root),
                "photos");
}

// `writable` creates the folder it is given if need be and says whether a file can be
// written there.
template <typename Writable>
std::string ExportFolder(const Places& places, Writable&& writable) {
    std::string folder = InPictures(places);
    if (!folder.empty() && writable(folder)) return folder;
    return BesideSaves(places);
}

// Upper and lower case ASCII letters count as the same, which is as far as this needs to go.
inline bool SameText(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    for (size_t i = 0; i < left.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
        if (lower(left[i]) != lower(right[i])) return false;
    }
    return true;
}

// Whether a folder name carries the name of the home folder, which is the user's name.
// "Pictures" and "LARecomp" never count, and a name of three letters or fewer only as a
// whole, or half the folders there are would count.
inline bool CarriesName(std::string_view folder, std::string_view user) {
    if (user.empty() || SameText(folder, "Pictures") || SameText(folder, "LARecomp")) return false;
    if (user.size() <= 3) return SameText(folder, user);
    for (size_t at = 0; at + user.size() <= folder.size(); ++at)
        if (SameText(folder.substr(at, user.size()), user)) return true;
    return false;
}

// The names in a path, without separators and without a drive letter.
inline std::vector<std::string_view> Names(Os os, std::string_view path) {
    std::vector<std::string_view> names;
    size_t start = 0;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i < path.size() && !IsSeparator(os, path[i])) continue;
        const std::string_view name = path.substr(start, i - start);
        const bool drive = os == Os::kWindows && start == 0 && name.size() == 2 && name[1] == ':';
        if (!name.empty() && !drive) names.push_back(name);
        start = i + 1;
    }
    return names;
}

// Cuts at a character boundary.
inline std::string CutUtf8(std::string text, size_t max_bytes) {
    if (text.size() <= max_bytes) return text;
    size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80) --n;
    text.resize(n);
    return text;
}

// The folder as a player finds it in Explorer, Finder or a file manager. Inside the home
// folder it is named from there ("Pictures/LARecomp"; a hidden folder keeps the "~" in
// front). Anywhere else, and when that is too long for the game's box, only the last two
// names are shown. The box ends up in screenshots, so the user's name never appears in it.
// The game's font has no letters beyond Latin-1; a folder that needs them is called
// "Pictures/LARecomp" here, and the log has the real path.
inline std::string DisplayFolder(std::string_view folder, const Places& places, size_t max_bytes = 48) {
    const Os os = places.os;
    const std::string separator(1, os == Os::kWindows ? '\\' : '/');
    std::string path(folder);
    if (os == Os::kWindows)
        for (char& c : path)
            if (c == '/') c = '\\';
    while (path.size() > 1 && path.back() == separator[0]) path.pop_back();

    std::string home = places.home;
    while (home.size() > 1 && IsSeparator(os, home.back())) home.pop_back();
    const std::vector<std::string_view> home_names = Names(os, home);
    const std::string_view user = home_names.empty() ? std::string_view() : home_names.back();
    const auto carries = [&](std::string_view name) { return CarriesName(name, user); };

    std::string shown;
    if (!home.empty() && path.size() > home.size() + 1 && path[home.size()] == separator[0]) {
        const std::string_view start = std::string_view(path).substr(0, home.size());
        std::string wanted = home;
        if (os == Os::kWindows)
            for (char& c : wanted)
                if (c == '/') c = '\\';
        if (os == Os::kWindows ? SameText(start, wanted) : start == wanted) {
            const std::string_view rest = std::string_view(path).substr(home.size() + 1);
            const std::vector<std::string_view> names = Names(os, rest);
            if (std::none_of(names.begin(), names.end(), carries)) {
                shown = rest;
                if (shown.front() == '.') shown = "~" + separator + shown;
                if (shown.size() > max_bytes) shown.clear();
            }
        }
    }
    if (shown.empty()) {
        const std::vector<std::string_view> names = Names(os, path);
        const size_t count = names.size();
        if (count == 1 && !carries(names[0])) {
            shown = path;  // "E:\shots"
        } else if (count >= 2 && !carries(names[count - 2]) && !carries(names[count - 1])) {
            shown = std::string(names[count - 2]) + separator + std::string(names[count - 1]);
        } else if (count >= 1 && !carries(names[count - 1])) {
            shown = names[count - 1];
        } else {
            shown = "...";
        }
    }
    // In UTF-8 every letter beyond Latin-1 starts with a byte of 0xC4 or more.
    for (char c : shown)
        if (static_cast<unsigned char>(c) >= 0xC4) return "Pictures" + separator + "LARecomp";
    return shown;
}

}  // namespace larecomp::photo_folder
