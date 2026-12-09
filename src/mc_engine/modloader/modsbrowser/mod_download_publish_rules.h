#pragma once

#include "local_mod_switch_rules.h"
#include "mod_path_rules.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace larecomp::browser::download {

namespace fs = std::filesystem;

inline std::string Utf8(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

inline fs::path ModSibling(const fs::path& final_dir, const char* prefix) {
    fs::path name(prefix);
    name += final_dir.filename();
    return final_dir.parent_path() / name;
}

inline std::string_view NumberedModName(std::string_view folder, std::string_view prefix) {
    if (!folder.starts_with(prefix)) return {};
    folder.remove_prefix(prefix.size());
    for (int field = 0; field < 2; ++field) {
        const auto separator = folder.rfind('_');
        if (separator == std::string_view::npos) return {};
        const auto number = folder.substr(separator + 1);
        if (number.empty() || number.find_first_not_of("0123456789") != std::string_view::npos) return {};
        folder = folder.substr(0, separator);
    }
    return ValidModName(folder) ? folder : std::string_view{};
}

inline bool SameModName(std::string_view a, std::string_view b) {
#if defined(_WIN32)
    return FoldAscii(a) == FoldAscii(b);
#else
    return a == b;
#endif
}

inline void SweepStaleModDownloads(const fs::path& root, std::string_view mod = {}) {
    constexpr std::string_view prefix = ".download_";
    std::error_code walk_error;
    std::vector<fs::path> candidates;
    for (fs::directory_iterator it(root, walk_error), end; !walk_error && it != end; it.increment(walk_error)) {
        try {
            const auto leaf = Utf8(it->path().filename());
            auto name = NumberedModName(leaf, prefix);
            if (name.empty() && leaf.starts_with(prefix)) {
                const auto legacy_name = std::string_view(leaf).substr(prefix.size());
                if (ValidModName(legacy_name)) name = legacy_name;
            }
            if (!name.empty() && (mod.empty() || SameModName(name, mod))) candidates.push_back(it->path());
        } catch (const std::system_error&) {
            // An unrepresentable name cannot be a download staging folder.
        }
    }
    const auto now = fs::file_time_type::clock::now();
    for (const auto& path : candidates) {
        std::error_code error;
        if (!fs::is_directory(fs::symlink_status(path, error))) continue;
        const auto written = fs::last_write_time(path, error);
        if (!error && now - written >= std::chrono::hours(2)) fs::remove_all(path, error);
    }
}

class ModDownloadAttempt {
public:
    ModDownloadAttempt(const fs::path& final_dir, std::error_code& error) {
        fs::create_directories(final_dir.parent_path(), error);
        if (error) return;

        static std::atomic<unsigned long long> sequence{0};
        const auto stamp = static_cast<unsigned long long>(std::chrono::system_clock::now().time_since_epoch().count());
        for (int retry = 0; retry < 64; ++retry) {
            const auto suffix = "_" + std::to_string(stamp) + "_" +
                                std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));
            auto candidate = ModSibling(final_dir, ".download_");
            candidate += suffix;
            if (!fs::create_directory(candidate, error)) {
                if (error && error != std::errc::file_exists) return;
                continue;
            }
            scratch_dir_ = std::move(candidate);
            staged_dir_ = scratch_dir_ / "files";
            backup_dir_ = ModSibling(final_dir, ".old_");
            backup_dir_ += suffix;
            if (!fs::create_directory(staged_dir_, error) && !error) {
                error = std::make_error_code(std::errc::file_exists);
            }
            return;
        }
        error = std::make_error_code(std::errc::file_exists);
    }

    ModDownloadAttempt(const ModDownloadAttempt&) = delete;
    ModDownloadAttempt& operator=(const ModDownloadAttempt&) = delete;

    ~ModDownloadAttempt() {
        if (scratch_dir_.empty()) return;
        std::error_code ignored;
        fs::remove_all(scratch_dir_, ignored);
    }

    const fs::path& StagedDir() const { return staged_dir_; }
    const fs::path& BackupDir() const { return backup_dir_; }

    void NoteActivity() {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_activity_ < std::chrono::minutes(1)) return;
        last_activity_ = now;
        std::error_code ignored;
        fs::last_write_time(scratch_dir_, fs::file_time_type::clock::now(), ignored);
    }

private:
    fs::path scratch_dir_;
    fs::path staged_dir_;
    fs::path backup_dir_;
    std::chrono::steady_clock::time_point last_activity_ = std::chrono::steady_clock::now();
};

// Record only the backup from this failed restore so a later download leaves older backups alone.
inline std::error_code RecordPendingRestore(const fs::path& final_dir, const fs::path& backup) {
    const auto pending = ModSibling(final_dir, ".restore_");
    std::error_code error;
    if (!fs::create_directory(pending, error) &&
        (error || !fs::is_directory(fs::symlink_status(pending, error)))) {
        return error ? error : std::make_error_code(std::errc::not_a_directory);
    }
    fs::create_directory(pending / backup.filename(), error);
    return error;
}

inline std::vector<fs::path> ReadRestoreMarkers(const fs::path& final_dir, std::error_code& error) {
    const auto pending = ModSibling(final_dir, ".restore_");
    const auto type = fs::symlink_status(pending, error).type();
    if (type == fs::file_type::not_found) {
        error.clear();
        return {};
    }
    if (error) return {};
    if (type != fs::file_type::directory) {
        error = std::make_error_code(std::errc::not_a_directory);
        return {};
    }
    std::vector<fs::path> markers;
    const auto mod = Utf8(final_dir.filename());
    for (fs::directory_iterator it(pending, error), end; !error && it != end; it.increment(error)) {
        try {
            const auto leaf = Utf8(it->path().filename());
            if (fs::is_directory(it->symlink_status(error)) && SameModName(NumberedModName(leaf, ".old_"), mod)) {
                markers.push_back(it->path());
            }
        } catch (const std::system_error& failure) {
            error = failure.code();
            break;
        }
    }
    return markers;
}

inline std::error_code RemoveRestoreMarker(const fs::path& marker) {
    std::error_code error;
    fs::remove(marker, error);
    if (error) return error;
    fs::remove(marker.parent_path(), error);
    return {};
}

inline std::error_code DeleteModBackup(const fs::path& backup) {
    const auto leaf = Utf8(backup.filename());
    const auto name = NumberedModName(leaf, ".old_");
    std::error_code error;
    if (name.empty()) {
        fs::remove_all(backup, error);
        return error;
    }

    const auto final_dir = backup.parent_path() / name;
    const auto markers = ReadRestoreMarkers(final_dir, error);
    if (error) return error;

    // Move the copy out of reach of a concurrent restore before deleting its files.
    const ModDownloadAttempt discard(final_dir, error);
    if (error) return error;
    const auto discarded = discard.StagedDir() / "backup";
    error = mc::modloader::RenameLocalModNoReplace(backup, discarded);
    if (error && error != std::errc::no_such_file_or_directory) return error;
    fs::remove_all(discarded, error);
    if (error) return error;

    for (const auto& marker : markers) {
        if (SameModName(Utf8(marker.filename()), leaf)) return RemoveRestoreMarker(marker);
    }
    return {};
}

template <class Rename>
std::string RestoreMarkedMod(const fs::path& final_dir, const fs::path& marker, const Rename& rename,
                             bool* restored = nullptr) {
    std::error_code error;
    const auto backup = final_dir.parent_path() / marker.filename();
    const auto backup_status = fs::symlink_status(backup, error);
    if (backup_status.type() != fs::file_type::not_found) {
        if (error || (!fs::is_directory(backup_status) && !fs::is_symlink(backup_status))) {
            return "Cannot read the previous installation at '" + Utf8(backup) + "'.";
        }
        const auto restore_error = rename(backup, final_dir);
        if (restore_error) {
            return "Cannot restore the previous installation from '" + Utf8(backup) + "' to '" +
                   Utf8(final_dir) + "' (" + restore_error.message() + ").";
        }
        if (restored) *restored = true;
    }
    error = RemoveRestoreMarker(marker);
    if (error) return "Cannot remove restore record '" + Utf8(marker) + "' (" + error.message() + ").";
    return {};
}

template <class Rename = decltype(&mc::modloader::RenameLocalModNoReplace)>
std::string RestorePendingMod(const fs::path& final_dir, const Rename& rename = mc::modloader::RenameLocalModNoReplace,
                              bool* restored = nullptr) {
    std::error_code error;
    const auto markers = ReadRestoreMarkers(final_dir, error);
    if (error) return "Cannot check pending restores for " + Utf8(final_dir.filename()) + " (" + error.message() + ").";
    if (markers.empty()) return {};
    if (markers.size() == 1) return RestoreMarkedMod(final_dir, markers.front(), rename, restored);

    std::string message = "Choose a backup in Installed Mods for " + Utf8(final_dir.filename()) + ":";
    for (const auto& marker : markers) message += " " + Utf8(marker.filename());
    return message;
}

inline bool RestorePendingMods(const fs::path& root) {
    std::vector<fs::path> mods;
    std::error_code error;
    constexpr std::string_view prefix = ".restore_";
    for (fs::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        try {
            const auto leaf = Utf8(it->path().filename());
            const auto name = std::string_view(leaf);
            if (name.starts_with(prefix) && ValidModName(name.substr(prefix.size()))) {
                mods.push_back(root / name.substr(prefix.size()));
            }
        } catch (const std::system_error&) {
            // An unrepresentable name cannot be a restore directory.
        }
    }
    bool restored = false;
    for (const auto& mod : mods) RestorePendingMod(mod, mc::modloader::RenameLocalModNoReplace, &restored);
    return restored;
}

inline std::string RestoreSelectedMod(const fs::path& final_dir, const fs::path& backup) {
    std::error_code error;
    const auto markers = ReadRestoreMarkers(final_dir, error);
    if (error) return "Cannot check the restore record (" + error.message() + ").";
    const auto selected = ModSibling(final_dir, ".restore_") / backup.filename();
    for (const auto& marker : markers) {
        if (marker != selected) continue;
        bool restored = false;
        auto message = RestoreMarkedMod(final_dir, marker, mc::modloader::RenameLocalModNoReplace, &restored);
        if (message.empty() && !restored) return "The selected backup is missing.";
        if (message.empty()) {
            // Resolve this choice while keeping every other backup available.
            for (const auto& other : markers) if (other != selected) fs::remove(other, error);
            fs::remove(selected.parent_path(), error);
        }
        return message;
    }
    return "This backup has no pending restore.";
}

template <class Rename = decltype(&mc::modloader::RenameLocalModNoReplace)>
std::string PublishDownloadedMod(const ModDownloadAttempt& attempt, const fs::path& final_dir,
                                 const Rename& rename = mc::modloader::RenameLocalModNoReplace) {
    if (auto restore = RestorePendingMod(final_dir, rename); !restore.empty()) return restore;
    std::error_code error;
    const auto active = fs::status(final_dir, error);
    const auto name = Utf8(final_dir.filename());
    if (error && active.type() != fs::file_type::not_found) {
        return "Cannot check the existing " + name + " installation (" + error.message() + ").";
    }

    const bool has_previous = fs::is_directory(active);
    const auto& backup = attempt.BackupDir();
    if (has_previous) {
        if (const auto aside_error = rename(final_dir, backup)) {
            return "Cannot move the old " + name + " aside (" + aside_error.message() + ").";
        }
    }

    const auto publish_error = rename(attempt.StagedDir(), final_dir);
    if (!publish_error) return {};
    std::string message = "Cannot put " + name + " in place (" + publish_error.message() + ").";
    if (!has_previous) return message;
    const auto restore_error = rename(backup, final_dir);
    if (!restore_error) return message + " Previous installation restored.";

    const auto record_error = RecordPendingRestore(final_dir, backup);
    message += " Could not restore the previous installation (" + restore_error.message() +
               "). Its files are kept at '" + Utf8(backup) + "'.";
    if (record_error) return message + " Move the backup to '" + Utf8(final_dir) + "' when that folder is available.";
    return message + " Retry the restore from Installed Mods.";
}

}  // namespace larecomp::browser::download
