// Which folders of the content directory the game can load, and keeping the rest away from it. The game mounts every
// folder it is handed and stops with "Cannot load archive" when one has no archive.
#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace mc::modloader {

// The longest file name the game's content list holds. A longer folder name reaches the game cut short.
inline constexpr size_t kContentNameBytes = 42;
// The content manager copies a package here first and renames it when the copy is complete.
inline constexpr std::string_view kInstallingSuffix = ".installing";
// Where a folder that cannot be hidden is moved, beside the content directory.
inline constexpr std::string_view kSkippedFolder = "00000002.skipped";

inline bool SameNameAnyCase(std::u8string_view name, std::string_view lower) {
    if (name.size() != lower.size()) return false;
    for (size_t i = 0; i < name.size(); ++i) {
        const char c = static_cast<char>(name[i]);
        if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) != lower[i]) return false;
    }
    return true;
}

// The package's archive, under whatever capitals it has: the game finds it under any. The suffix is the region letter
// the game builds the name with; 'a' is every region but Japan.
inline std::optional<std::filesystem::path> PackageArchive(const std::filesystem::path& package, std::error_code& ec) {
    for (std::filesystem::directory_iterator it(package, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code child;
        if (SameNameAnyCase(it->path().filename().u8string(), "xarchive_dlc_a.rpf") && it->is_regular_file(child) &&
            it->file_size(child) > 0 && !child)
            return it->path();
    }
    return std::nullopt;
}

enum class PackageState { Playable, NoArchive, HalfInstalled };

inline PackageState PackageStateOf(const std::filesystem::path& package) {
    const std::u8string name = package.filename().u8string();
    if (name.size() > kInstallingSuffix.size() &&
        SameNameAnyCase(std::u8string_view(name).substr(name.size() - kInstallingSuffix.size()), kInstallingSuffix))
        return PackageState::HalfInstalled;
    std::error_code ec;
    if (PackageArchive(package, ec)) return PackageState::Playable;
    // A folder that cannot be read is left as it is: nothing says that it is incomplete.
    return ec ? PackageState::Playable : PackageState::NoArchive;
}

struct SkippedPackage {
    std::string name;
    PackageState state = PackageState::NoArchive;
    bool moved = false;  // to kSkippedFolder; else hidden where it is
    bool failed = false;  // neither worked: the game will still be handed it
};

// Goes over the content directory before the game lists it. `set_enabled(name, enabled)` is the content manager's
// switch for one package, which a name past kContentNameBytes cannot use. A package that has its archive (again) is
// switched back on.
inline std::vector<SkippedPackage> HideUnplayablePackages(
    const std::filesystem::path& content_dir, const std::function<bool(const std::string&, bool)>& set_enabled) {
    std::error_code ec;
    std::vector<std::filesystem::path> packages;
    for (std::filesystem::directory_iterator it(content_dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code child;
        if (it->is_directory(child)) packages.push_back(it->path());
    }

    std::vector<SkippedPackage> skipped;
    for (const std::filesystem::path& package : packages) {
        const std::u8string utf8 = package.filename().u8string();
        const std::string name(utf8.begin(), utf8.end());
        const PackageState state = PackageStateOf(package);
        const bool fits = name.size() <= kContentNameBytes;
        if (state == PackageState::Playable) {
            if (fits) set_enabled(name, true);
            continue;
        }
        SkippedPackage result{name, state};
        if (!fits || !set_enabled(name, false)) {
            const std::filesystem::path aside = content_dir.parent_path() / kSkippedFolder;
            std::filesystem::create_directories(aside, ec);
            std::filesystem::path to = aside / package.filename();
            for (int n = 2; std::filesystem::exists(to, ec); ++n) {
                to = aside / package.filename();
                to += "-" + std::to_string(n);
            }
            std::filesystem::rename(package, to, ec);
            result.moved = !ec;
            result.failed = !!ec;
        }
        skipped.push_back(std::move(result));
    }
    return skipped;
}

}  // namespace mc::modloader
