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
    std::error_code walk_error;
    std::vector<fs::path> candidates;
    for (fs::directory_iterator it(root, walk_error), end; !walk_error && it != end; it.increment(walk_error)) {
        try {
            const auto leaf = Utf8(it->path().filename());
            const auto name = NumberedModName(leaf, ".download_");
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

inline bool IsRestoreMarker(const fs::directory_entry& entry, const fs::path& final_dir, std::error_code& error) {
    if (!fs::is_directory(entry.symlink_status(error))) return false;
    auto name = Utf8(entry.path().filename());
    auto prefix = ".old_" + Utf8(final_dir.filename()) + "_";
#if defined(_WIN32)
    name = FoldAscii(name);
    prefix = FoldAscii(prefix);
#endif
    if (!name.starts_with(prefix)) return false;
    const auto suffix = std::string_view(name).substr(prefix.size());
    const auto separator = suffix.find('_');
    const auto number = [](std::string_view text) {
        return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
    };
    return separator != std::string_view::npos && number(suffix.substr(0, separator)) &&
           number(suffix.substr(separator + 1));
}

// A retry puts a pending backup back before preparing or publishing an update.
// A directory that appeared in the meantime keeps its place until the player moves it.
template <class Rename = decltype(&mc::modloader::RenameLocalModNoReplace)>
std::string RestorePendingMod(const fs::path& final_dir, const Rename& rename = mc::modloader::RenameLocalModNoReplace) {
    const auto pending = ModSibling(final_dir, ".restore_");
    std::error_code error;
    const auto pending_type = fs::symlink_status(pending, error).type();
    if (pending_type == fs::file_type::not_found) return {};
    const auto check_error = "Cannot check the pending restore for " + Utf8(final_dir.filename());
    if (error || pending_type != fs::file_type::directory) return check_error + ".";

    fs::directory_iterator it(pending, error), end;
    if (error) return check_error + " (" + error.message() + ").";
    if (it == end) return {};
    if (!IsRestoreMarker(*it, final_dir, error)) return check_error + ".";
    const auto marker = it->path();
    it.increment(error);
    if (error || it != end) return check_error + ". Resolve the backups before retrying.";

    const auto backup = final_dir.parent_path() / marker.filename();
    const auto backup_status = fs::symlink_status(backup, error);
    if (backup_status.type() != fs::file_type::not_found) {
        if (error || (!fs::is_directory(backup_status) && !fs::is_symlink(backup_status))) return check_error + ".";
        const auto restore_error = rename(backup, final_dir);
        if (restore_error) {
            return "Cannot restore the previous installation from '" + Utf8(backup) + "' (" +
                   restore_error.message() + "). Make '" + Utf8(final_dir) + "' available and retry.";
        }
    }

    fs::remove(marker, error);
    if (error) return check_error + " (" + error.message() + ").";
    fs::remove(pending, error);  // A concurrent restore record keeps the folder nonempty.
    return {};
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
    return message + " Make '" + Utf8(final_dir) + "' available and retry.";
}

}  // namespace larecomp::browser::download
