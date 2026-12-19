#pragma once

#include "catalog_identity.h"
#include "catalog_file_lock.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <system_error>

namespace larecomp::settings_ui {

struct CatalogStamp {
    bool exists = false;
    int64_t modified = 0;
    uintmax_t size = 0;
    bool operator==(const CatalogStamp&) const = default;
};

inline CatalogStamp ReadCatalogStamp(const std::filesystem::path& path) {
    std::error_code error;
    const auto modified = std::filesystem::last_write_time(path, error);
    if (error) return {};
    const auto size = std::filesystem::file_size(path, error);
    if (error) return {};
    return {true, static_cast<int64_t>(modified.time_since_epoch().count()), size};
}

// A changed snapshot or catalog starts a fresh attempt; repeated failures
// back off and stop until one of those inputs changes. A reader that prevents
// all three replacements leaves a successfully reset catalog unknown for that
// run unless an input changes. Conditional shortcuts reflect only the last
// published run.
class PublicationSchedule {
public:
    bool should_publish(const KeyboardAvailability& current, CatalogStamp stamp, int64_t now_seconds) {
        if (!observed_ || snapshot_ != current || stamp_ != stamp) {
            observed_ = true;
            snapshot_ = current;
            stamp_ = stamp;
            failures_ = 0;
            published_ = false;
            next_ = 0;
        }
        return !published_ && failures_ < 3 && now_seconds >= next_;
    }

    void finished(bool success, CatalogStamp stamp, int64_t now_seconds) {
        if (success) {
            published_ = true;
            stamp_ = stamp;
        } else {
            ++failures_;
            next_ = now_seconds + (int64_t{1} << failures_);
        }
    }

private:
    bool observed_ = false, published_ = false;
    unsigned failures_ = 0;
    int64_t next_ = 0;
    CatalogStamp stamp_;
    KeyboardAvailability snapshot_;
};

// Compare the bytes again immediately before replacing the file. Callers
// report a changed or unreadable catalog as a failed attempt.
inline bool PublishCatalogAvailability(const CatalogIdentity& identity, const KeyboardAvailability& snapshot,
                                       const auto& read, const auto& write) {
    const auto bytes = read();
    if (!bytes || !CatalogMatchesBuild(*bytes, identity)) return false;
    const auto updated = PatchKeyboardAvailability(*bytes, snapshot.unsupported, snapshot.reserved,
                                                   snapshot.reserved_bindings);
    if (!updated) return false;
    if (*updated == *bytes) return true;
    const auto before_write = read();
    if (!before_write || *before_write != *bytes) return false;
    // A writer that does not take the catalog lock can replace the target
    // after the comparison. Atomic replacement cannot exclude such a writer.
    write(*updated);
    return true;
}

// Return the stamp of this publication, not one a subsequent writer produced.
inline std::optional<CatalogStamp> PublishCatalogLocked(
    const std::filesystem::path& path, const CatalogIdentity& identity, const KeyboardAvailability& snapshot,
    const auto& read, const auto& write, const auto& after_unlock) {
    CatalogStamp stamp;
    {
        CatalogFileLock lock(path);
        if (!lock.acquired()) return std::nullopt;
        CatalogWriteGuard guard(path);
        if (!guard.acquired()) return std::nullopt;
        if (!PublishCatalogAvailability(identity, snapshot, read, write)) return std::nullopt;
        stamp = ReadCatalogStamp(path);
    }
    after_unlock();
    return stamp.exists ? std::optional{stamp} : std::nullopt;
}

}  // namespace larecomp::settings_ui
