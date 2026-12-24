// Where EXPORT PHOTO and EXPORT ALBUM write, and the words the game's boxes use for it.
//
// The folder is "LARecomp" in the player's Pictures folder on every system. The caller
// looks up what only the system knows (the Windows known folder, the text of Linux's
// user-dirs.dirs); the rules are here, on UTF-8 strings, so one test program can check
// all three systems.

#pragma once

#include <string>
#include <string_view>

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

// The folder as a player finds it in Explorer, Finder or a file manager: from the home
// folder when it is inside it ("Pictures/LARecomp"), in full when it is not. A hidden
// folder keeps the "~" in front, and a long one is cut to its last two names, because the
// whole path does not fit the game's box.
inline std::string DisplayFolder(std::string_view folder, const Places& places, size_t max_bytes = 48) {
    const Os os = places.os;
    const char separator = os == Os::kWindows ? '\\' : '/';
    std::string path(folder);
    if (os == Os::kWindows)
        for (char& c : path)
            if (c == '/') c = '\\';
    while (path.size() > 1 && path.back() == separator) path.pop_back();

    std::string home = places.home;
    while (home.size() > 1 && IsSeparator(os, home.back())) home.pop_back();
    std::string shown = path;
    if (!home.empty() && path.size() > home.size() + 1 && path.compare(0, home.size(), home) == 0 &&
        path[home.size()] == separator) {
        shown = path.substr(home.size() + 1);
        if (shown.front() == '.') shown = std::string("~") + separator + shown;
    }
    if (shown.size() <= max_bytes) return shown;

    const size_t last = path.rfind(separator);
    if (last == std::string::npos || last == 0) return shown;
    const size_t before = path.rfind(separator, last - 1);
    if (before == std::string::npos) return shown;
    return std::string("...") + separator + path.substr(before + 1);
}

}  // namespace larecomp::photo_folder
