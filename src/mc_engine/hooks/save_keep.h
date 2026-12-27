#pragma once
// Copy the save and side files before the game drops owned cars of missing models.
// Copies go in copy_parent/Saved with mod cars/<date>, beside Backups. A state is
// mc4.sav's bytes; copies are never changed, at most five are kept, links are
// refused or skipped, and failures return a warning without throwing.

#include <algorithm>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <system_error>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace larecomp::save_keep {

namespace fs = std::filesystem;

inline constexpr int kMaxCopies = 5;
inline constexpr char kFolderName[] = "Saved with mod cars";
inline constexpr char kOwnedCarsName[] = "mc4_owned_cars.bin";
inline constexpr char kVehicleRecordsName[] = "mc4_vehicle_records.bin";

enum class Outcome { kCopied, kSameState, kLimit, kFailed };

struct Result {
    Outcome outcome = Outcome::kFailed;
    fs::path folder;
    int copies = 0;
    std::string error;
};

namespace detail {
struct Source {
    fs::path path, name;
};

inline bool IsLink(const fs::path& p) {
#if defined(_WIN32)
    // A folder of OneDrive or another sync tool can be a reparse point too, without leading elsewhere.
    WIN32_FIND_DATAW info{};
    const HANDLE search = FindFirstFileW(p.c_str(), &info);
    if (search != INVALID_HANDLE_VALUE) {
        FindClose(search);
        if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            IsReparseTagNameSurrogate(info.dwReserved0))
            return true;
    }
#endif
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    return !ec && fs::is_symlink(st);
}

inline bool SameFile(const fs::path& a, const fs::path& b, std::error_code& ec) {
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) {
        ec = std::make_error_code(std::errc::io_error);
        return false;
    }
    char ba[8192], bb[8192];
    for (;;) {
        fa.read(ba, sizeof(ba));
        fb.read(bb, sizeof(bb));
        const std::streamsize na = fa.gcount(), nb = fb.gcount();
        if (na != nb) return false;
        if (na == 0) {
            if (fa.bad() || fb.bad()) {
                ec = std::make_error_code(std::errc::io_error);
                return false;
            }
            return true;
        }
        if (std::memcmp(ba, bb, size_t(na)) != 0) return false;
    }
}

inline bool Hidden(const fs::path& p) {
    const fs::path n = p.filename();
    return !n.empty() && n.native().front() == fs::path::value_type('.');
}

inline bool SidecarName(const std::string& n) {
    return n.rfind(kOwnedCarsName, 0) == 0 || n.rfind(kVehicleRecordsName, 0) == 0;
}

inline bool Inspect(const fs::path& p, fs::file_status& st, bool& missing, std::string& why) {
    std::error_code ec;
    st = fs::symlink_status(p, ec);
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) {
        missing = true;
        return true;
    }
    if (ec) {
        why = ec.message();
        return false;
    }
    missing = st.type() == fs::file_type::not_found;
    return true;
}

inline std::string SafeDate(const std::string& date) {
    std::string out;
    for (const unsigned char c : date.empty() ? std::string("unknown-date") : date) {
        const bool bad = c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' ||
                         c == '?' || c == '"' || c == '<' || c == '>' || c == '|';
        out.push_back(bad ? '-' : char(c));
    }
    return out;
}
}  // namespace detail

// Copies save_file and every side file found in side_dirs (earlier folders win
// when a name repeats) into copy_parent / kFolderName / <date>, unless a copy
// with the same mc4.sav bytes exists or kMaxCopies copies are present.
inline Result KeepSaveBeforeDrop(const fs::path& copy_parent, const fs::path& save_file,
                                 const std::vector<fs::path>& side_dirs,
                                 const std::string& date, const char* folder_name = kFolderName) {
    Result result;
    try {
        const fs::path base = copy_parent / folder_name;
        auto fail = [&](const fs::path& folder, const std::string& why) {
            result.outcome = Outcome::kFailed;
            result.folder = folder;
            result.error = why;
            return result;
        };
        if (copy_parent.empty()) return fail({}, "no profile folder");
        std::error_code ec;
        if (!fs::is_regular_file(save_file, ec) || ec)
            return fail(base, "the save file is not there or cannot be read");
        const fs::path save_name =
            save_file.filename().empty() ? fs::path("mc4.sav") : save_file.filename();
        std::vector<detail::Source> sources{{save_file, save_name}};
        std::vector<std::string> seen;
        for (const fs::path& dir : side_dirs) {
            if (dir.empty()) continue;
            fs::file_status dst;
            bool dir_missing = false;
            std::string why;
            if (!detail::Inspect(dir, dst, dir_missing, why))
                return fail(base, "cannot inspect the side-file folder: " + why);
            if (dir_missing) continue;
            if (!fs::is_directory(dst)) return fail(base, "the side-file path is not a folder");
            ec.clear();
            fs::directory_iterator it(dir, ec), end;
            if (ec) return fail(base, "cannot list the side-file folder: " + ec.message());
            for (; it != end; it.increment(ec)) {
                if (ec) return fail(base, "cannot list the side-file folder: " + ec.message());
                const std::string name = it->path().filename().string();
                if (!detail::SidecarName(name) ||
                    std::find(seen.begin(), seen.end(), name) != seen.end())
                    continue;
                fs::file_status st;
                bool missing = false;
                std::string sub;
                if (!detail::Inspect(it->path(), st, missing, sub))
                    return fail(base, "cannot inspect " + name + ": " + sub);
                if (missing) continue;
                if (!fs::is_regular_file(st))
                    return fail(base, "side file " + name + " exists but is not a regular file");
                seen.push_back(name);
                sources.push_back({it->path(), it->path().filename()});
            }
            if (ec) return fail(base, "cannot list the side-file folder: " + ec.message());
        }
        std::sort(sources.begin() + 1, sources.end(),
                  [](const detail::Source& a, const detail::Source& b) { return a.name < b.name; });

        std::vector<fs::path> existing;
        fs::file_status bst;
        bool base_missing = false;
        std::string why;
        if (!detail::Inspect(base, bst, base_missing, why))
            return fail(base, "cannot inspect the copy folder: " + why);
        if (!base_missing) {
            if (detail::IsLink(base)) return fail(base, "the copy folder is a link");
            if (!fs::is_directory(bst)) return fail(base, "the copy path is not a folder");
            ec.clear();
            fs::directory_iterator it(base, ec), end;
            if (ec) return fail(base, "cannot list saved copies: " + ec.message());
            for (; it != end; it.increment(ec)) {
                if (ec) return fail(base, "cannot list saved copies: " + ec.message());
                if (detail::Hidden(it->path()) || detail::IsLink(it->path())) continue;
                fs::file_status st;
                bool missing = false;
                std::string sub;
                if (!detail::Inspect(it->path(), st, missing, sub))
                    return fail(base, "cannot inspect a saved copy: " + sub);
                if (!missing && fs::is_directory(st)) existing.push_back(it->path());
            }
            if (ec) return fail(base, "cannot list saved copies: " + ec.message());
            std::sort(existing.begin(), existing.end());
        }
        result.copies = int(existing.size());
        for (const fs::path& dir : existing) {
            const fs::path kept = dir / save_name;
            fs::file_status st;
            bool missing = false;
            std::string sub;
            if (!detail::Inspect(kept, st, missing, sub)) continue;
            if (missing || !fs::is_regular_file(st) || detail::IsLink(kept)) continue;
            std::error_code same_ec;
            if (detail::SameFile(save_file, kept, same_ec)) {
                result.outcome = Outcome::kSameState;
                result.folder = dir;
                return result;
            }
        }
        if (result.copies >= kMaxCopies) {
            result.outcome = Outcome::kLimit;
            result.folder = base;
            return result;
        }

        bool created_base = false;
        if (base_missing) {
            if (!fs::create_directories(base, ec) || ec)
                return fail(base, "cannot make the copy folder: " + ec.message());
            created_base = true;
        }
        const std::string label = detail::SafeDate(date);
        fs::path final_dir;
        for (int suffix = 1; suffix < 10000 && final_dir.empty(); ++suffix) {
            const std::string name = suffix == 1 ? label : label + "-" + std::to_string(suffix);
            fs::path candidate = base / name;
            std::error_code sec;
            const fs::file_status st = fs::symlink_status(candidate, sec);
            if (sec == std::errc::no_such_file_or_directory || sec == std::errc::not_a_directory ||
                (!sec && st.type() == fs::file_type::not_found)) {
                final_dir = std::move(candidate);
            } else if (sec) {
                if (created_base) fs::remove(base, ec);
                return fail(base, "cannot check the new copy folder: " + sec.message());
            }
        }
        if (final_dir.empty()) {
            if (created_base) fs::remove(base, ec);
            return fail(base, "cannot choose a new copy folder");
        }
        fs::path temp_dir;
        for (int n = 1; n < 10000 && temp_dir.empty(); ++n) {
            fs::path candidate = base / (".copying-" + std::to_string(n));
            std::error_code cec;
            if (fs::create_directory(candidate, cec) && !cec) temp_dir = std::move(candidate);
            else if (cec) {
                if (created_base) fs::remove(base, ec);
                return fail(base, "cannot make the copy folder: " + cec.message());
            }
        }
        if (temp_dir.empty()) {
            if (created_base) fs::remove(base, ec);
            return fail(base, "cannot make a temporary copy folder");
        }
        auto cleanup = [&]() {
            std::error_code rec;
            fs::remove_all(temp_dir, rec);
            if (created_base) fs::remove(base, rec);
        };
        for (const detail::Source& source : sources) {
            const fs::path dst = temp_dir / source.name;
            std::error_code cec, sec;
            fs::copy_file(source.path, dst, fs::copy_options::none, cec);
            if (cec) {
                cleanup();
                return fail(base, "cannot copy " + source.name.string() + ": " + cec.message());
            }
            if (!detail::SameFile(source.path, dst, sec)) {
                cleanup();
                return fail(base, "the copied " + source.name.string() + " did not match");
            }
        }
        std::error_code rec;
        fs::rename(temp_dir, final_dir, rec);
        if (rec) {
            cleanup();
            return fail(base, "cannot put the copy in place: " + rec.message());
        }
        result.outcome = Outcome::kCopied;
        result.folder = final_dir;
        result.copies += 1;
        return result;
    } catch (const std::exception& e) {
        result.outcome = Outcome::kFailed;
        result.error = std::string("cannot copy the save: ") + e.what();
        return result;
    } catch (...) {
        result.outcome = Outcome::kFailed;
        result.error = "cannot copy the save";
        return result;
    }
}

// A career that was there before this run wrote anything, and was never loaded, is
// about to be written over: a save that does not load makes the game start a new
// career, whose own save replaces it, and the one backup goes with the save after.
// The content store has moved the old files aside by the time the game serializes
// the new career, so they are read earlier and held.
struct HeldFile {
    std::string name;
    std::string bytes;
};

namespace detail {
inline bool ReadWhole(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char block[8192];
    out.clear();
    while (in.read(block, sizeof(block)) || in.gcount()) out.append(block, size_t(in.gcount()));
    return !in.bad();
}
}  // namespace detail

// The save, first, and its side files (earlier folders win). Empty: there is no
// save, or `error` says why it could not be read. A side file that cannot be read
// is left out: the save is what matters.
inline std::vector<HeldFile> ReadCareer(const fs::path& save_file, const std::vector<fs::path>& side_dirs,
                                        std::string& error) {
    std::vector<HeldFile> files;
    try {
        std::error_code ec;
        if (!fs::is_regular_file(save_file, ec)) return files;
        HeldFile save{save_file.filename().string(), {}};
        if (!detail::ReadWhole(save_file, save.bytes)) {
            error = "the save file cannot be read";
            return files;
        }
        files.push_back(std::move(save));
        for (const fs::path& dir : side_dirs) {
            ec.clear();
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                const std::string name = it->path().filename().string();
                std::error_code file_ec;
                HeldFile side{name, {}};
                if (!detail::SidecarName(name) || !it->is_regular_file(file_ec) ||
                    std::any_of(files.begin(), files.end(), [&](const HeldFile& f) { return f.name == name; }) ||
                    !detail::ReadWhole(it->path(), side.bytes))
                    continue;
                files.push_back(std::move(side));
            }
        }
    } catch (const std::exception& e) {
        error = e.what();
    }
    return files;
}

// KeepSaveBeforeDrop of held bytes: the same folder rules, limit and check for a
// copy of the same save.
inline Result KeepHeld(const fs::path& copy_parent, const std::vector<HeldFile>& files, const std::string& date,
                       const char* folder_name) {
    Result result;
    try {
        if (copy_parent.empty() || files.empty()) {
            result.error = "nothing to copy";
            return result;
        }
        const fs::path base = copy_parent / folder_name;
        result.folder = base;
        std::error_code ec;
        const bool had_base = fs::exists(base, ec);
        if (had_base && detail::IsLink(base)) {
            result.error = "the copy folder is a link";
            return result;
        }
        const fs::path stage = base / ".held";  // hidden: never counted as a copy
        fs::remove_all(stage, ec);
        ec.clear();
        fs::create_directories(stage, ec);
        bool written = !ec;
        for (const HeldFile& file : files) {
            if (!written) break;
            std::ofstream out(stage / file.name, std::ios::binary | std::ios::trunc);
            out.write(file.bytes.data(), std::streamsize(file.bytes.size()));
            out.close();
            written = !out.fail();
        }
        if (written)
            result = KeepSaveBeforeDrop(copy_parent, stage / files.front().name, {stage}, date, folder_name);
        else
            result.error = "cannot write the copy";
        fs::remove_all(stage, ec);
        if (!had_base && result.outcome != Outcome::kCopied) fs::remove(base, ec);
    } catch (const std::exception& e) {
        result.outcome = Outcome::kFailed;
        result.error = std::string("cannot copy the save: ") + e.what();
    }
    return result;
}

// Which profile's career is still unloaded, and what it was. Game thread.
class UnloadedCareer {
public:
    // Call before anything can write; `read` runs the first time for a profile only.
    template <class Read>
    void Look(const fs::path& profile, Read&& read) {
        if (profile.empty() || profiles_.count(profile)) return;
        State state;
        state.files = read();
        profiles_.emplace(profile, std::move(state));
    }
    // A career was loaded from this profile: replacing it is the player's own play.
    void Loaded(const fs::path& profile) {
        if (!profile.empty()) profiles_[profile] = State{};
    }
    // A save of the career is about to be written. `keep` takes the held files.
    // The result is worth a line in the log; nothing when there is nothing to say.
    // A copy that failed is tried again at the next save, without repeating it.
    template <class Keep>
    std::optional<Result> Replacing(const fs::path& profile, Keep&& keep) {
        if (profile.empty()) return std::nullopt;
        // A profile first seen here may hold what this run wrote: it is left alone.
        State& state = profiles_[profile];
        if (state.files.empty()) return std::nullopt;
        Result result = keep(state.files);
        if (result.outcome == Outcome::kCopied || result.outcome == Outcome::kSameState) {
            state = State{};
            return result;
        }
        if (state.told) return std::nullopt;
        state.told = true;
        return result;
    }

private:
    struct State {
        std::vector<HeldFile> files;
        bool told = false;
    };
    std::map<fs::path, State> profiles_;
};

}  // namespace larecomp::save_keep
