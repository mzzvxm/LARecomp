#pragma once
// Per-relay-address online version range cache. Pure (no sockets or platform
// headers): relay_info.cpp wraps it with a mutex and its network query; the
// host test drives it with a fake clock.
#include <chrono>
#include <cstddef>
#include <map>
#include <optional>
#include <string>

#include "online_version.h"

namespace larecomp::online_version {

class RangeCache {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    // An answer from a new relay is re-checked at the pop-up's poll cadence; an
    // old relay's timeout is kept for a minute so the poll does not pay it again.
    static constexpr auto kKnownTtl = std::chrono::seconds(3);
    static constexpr auto kUnknownTtl = std::chrono::seconds(60);
    static constexpr std::size_t kMaxEntries = 512;

    std::optional<Range> Lookup(const std::string& key, TimePoint now) const {
        const auto it = entries_.find(key);
        if (it == entries_.end()) return std::nullopt;
        const auto ttl = it->second.range.known ? kKnownTtl : kUnknownTtl;
        if (now - it->second.at >= ttl) return std::nullopt;
        return it->second.range;
    }

    void Store(const std::string& key, const Range& range, TimePoint now) {
        if (entries_.size() >= kMaxEntries) entries_.clear();
        entries_[key] = Entry{range, now};
    }

    std::size_t size() const { return entries_.size(); }
    void Clear() { entries_.clear(); }

private:
    struct Entry {
        Range range;
        TimePoint at{};
    };
    std::map<std::string, Entry> entries_;
};

}  // namespace larecomp::online_version
