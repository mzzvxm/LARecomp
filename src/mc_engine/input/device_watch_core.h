#pragma once
//
// The pure half of the device watcher (device_watch.h): what a HID interface's symbolic link says
// about the device, the table of present links that arrival and removal notifications keep
// current, and the retry schedule and cancellable wait. This code runs without any HID or SDL calls.
//

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace larecomp::devwatch {

// A symbolic link, lower-cased (the links are ASCII: a device path, hex ids and a class guid).
inline std::wstring LowerLink(std::wstring link) {
    for (wchar_t& c : link) {
        if (c >= L'A' && c <= L'Z') c = wchar_t(c - L'A' + L'a');
    }
    return link;
}

struct LinkInfo {
    bool sony = false;       // a Sony HID interface (vendor 054C), over USB or Bluetooth
    bool dualsense = false;  // a DualSense or DualSense Edge
    bool bluetooth = false;  // named for the HID service ({0000...}): the 78-byte output report
};

// What a lower-case HID interface link says, from the name alone (no I/O).
//   USB:       \\?\hid#vid_054c&pid_0ce6&mi_03#...
//   Bluetooth: \\?\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002054c_pid&0ce6#...
inline LinkInfo ClassifyLink(const std::wstring& link) {
    LinkInfo info;
    info.sony = link.find(L"vid_054c") != std::wstring::npos || link.find(L"vid&0002054c") != std::wstring::npos;
    // 0CE6 = DualSense, 0DF2 = DualSense Edge
    info.dualsense = info.sony && (link.find(L"0ce6") != std::wstring::npos || link.find(L"0df2") != std::wstring::npos);
    info.bluetooth = link.find(L"#{0000") != std::wstring::npos;
    return info;
}

// During a scan, the last notification for each link overrides the snapshot. The first window
// starts before registration, and its events become visible when the scan finishes, even if the
// scan fails. After that, notifications also update the known devices immediately.
// Not thread-safe: the caller holds its own lock.
class DeviceTable {
 public:
    struct Summary {
        bool sony = false;                    // any Sony HID interface
        std::vector<std::wstring> dualsense;  // the DualSense interfaces, sorted
        bool operator==(const Summary& o) const { return sony == o.sony && dualsense == o.dualsense; }
        bool operator!=(const Summary& o) const { return !(*this == o); }
    };

    // True if the summary changed or the first successful list landed.
    bool Arrival(const std::wstring& link) { return Event(true, link); }
    bool Removal(const std::wstring& link) { return Event(false, link); }

    void BeginSnapshot() { scanning_ = true; }

    bool FinishSnapshot(bool listed, const std::vector<std::wstring>& links) {
        const bool first = listed && !ready_;
        if (listed) {
            present_.clear();
            for (const std::wstring& link : links) present_.insert(LowerLink(link));
            ready_ = true;
        }
        if (listed || !initial_scan_finished_) {
            for (const auto& [link, arrival] : scan_events_) UpdatePresent(arrival, link);
        }
        scan_events_.clear();
        scanning_ = false;
        initial_scan_finished_ = true;
        const bool changed = Recompute();
        if (first || changed) ++generation_;
        return first || changed;
    }

    bool ready() const { return ready_; }
    const Summary& summary() const { return summary_; }
    // Moves on every change of the summary and when the first list lands.
    uint32_t generation() const { return generation_; }
    // How many HID interfaces are present (what the list and the events add up to).
    size_t count() const { return present_.size(); }

 private:
    bool Event(bool arrival, const std::wstring& link) {
        const std::wstring lowered = LowerLink(link);
        if (scanning_) scan_events_.insert_or_assign(lowered, arrival);
        if (!initial_scan_finished_) return false;
        UpdatePresent(arrival, lowered);
        const bool changed = Recompute();
        if (changed) ++generation_;
        return changed;
    }

    void UpdatePresent(bool arrival, const std::wstring& link) {
        if (arrival) {
            present_.insert(link);
        } else {
            present_.erase(link);
        }
    }

    bool Recompute() {
        Summary next;
        for (const std::wstring& link : present_) {  // a std::set: already sorted
            const LinkInfo info = ClassifyLink(link);
            if (info.sony) next.sony = true;
            if (info.dualsense) next.dualsense.push_back(link);
        }
        if (next == summary_) return false;
        summary_ = std::move(next);
        return true;
    }

    std::set<std::wstring> present_;
    std::map<std::wstring, bool> scan_events_;  // last arrival or removal for each link
    Summary summary_;
    bool scanning_ = true;
    bool initial_scan_finished_ = false;
    bool ready_ = false;
    uint32_t generation_ = 0;
};

inline constexpr std::chrono::seconds kFallbackRescan{30};

enum class SnapshotStatus { kListed, kFailed, kStopped };

// After three quick retries, keep polling at the normal interval. A good list ends polling when
// notifications are available. Polling without notifications keeps a fresh retry budget after success.
template <typename Scan, typename Wait>
void WatchSnapshots(bool registered, Scan scan, Wait wait) {
    unsigned quick_retries = 0;
    const char* what = "initial list";
    for (;;) {
        const SnapshotStatus status = scan(what);
        if (status == SnapshotStatus::kStopped) return;
        const bool listed = status == SnapshotStatus::kListed;
        if (listed && registered) return;

        auto delay = kFallbackRescan;
        if (listed) {
            quick_retries = 0;
        } else if (quick_retries < 3) {
            ++quick_retries;
            delay = std::chrono::seconds(1);
        }
        if (!wait(delay)) return;
        what = listed ? "rescan" : "list retry";
    }
}

// All calls use the watcher's mutex so shutdown cannot race the start of a wait.
class SnapshotWait {
 public:
    bool stopped() const { return stopped_; }

    bool WaitFor(std::unique_lock<std::mutex>& lock, std::chrono::seconds delay) {
        return !wake_.wait_for(lock, delay, [this] { return stopped_; });
    }

    void Stop() {
        stopped_ = true;
        wake_.notify_one();
    }

 private:
    std::condition_variable wake_;
    bool stopped_ = false;
};

// When to try again after something failed (opening a pad). A key may fail `max_tries` times, each
// retry due `delay_ms` after the failure; after that it is left alone until Clear(key) (a device
// change). All times are milliseconds on one clock chosen by the caller.
class RetryBackoff {
 public:
    explicit RetryBackoff(int max_tries = 3) : max_tries_(max_tries) {}

    bool Allowed(const std::wstring& key, int64_t now_ms) const {
        const auto it = entries_.find(key);
        if (it == entries_.end()) return true;
        return it->second.failures < max_tries_ && now_ms >= it->second.due_ms;
    }
    void Failed(const std::wstring& key, int64_t now_ms, int64_t delay_ms) {
        Entry& entry = entries_[key];
        ++entry.failures;
        entry.due_ms = now_ms + delay_ms;
    }
    void Clear(const std::wstring& key) { entries_.erase(key); }
    void ClearAll() { entries_.clear(); }
    // Keeps only the entries of the keys in `present` (a pad that left has nothing left to retry).
    void Retain(const std::vector<std::wstring>& present) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (std::find(present.begin(), present.end(), it->first) == present.end()) {
                it = entries_.erase(it);
            } else {
                ++it;
            }
        }
    }
    // Milliseconds until the soonest retry that is still allowed (0 = due now); -1 = nothing waits.
    int64_t NextDueMs(int64_t now_ms) const {
        int64_t soonest = -1;
        for (const auto& entry : entries_) {
            if (entry.second.failures >= max_tries_) continue;
            const int64_t wait = std::max<int64_t>(0, entry.second.due_ms - now_ms);
            if (soonest < 0 || wait < soonest) soonest = wait;
        }
        return soonest;
    }
    int Failures(const std::wstring& key) const {
        const auto it = entries_.find(key);
        return it == entries_.end() ? 0 : it->second.failures;
    }

 private:
    struct Entry {
        int failures = 0;
        int64_t due_ms = 0;
    };
    std::map<std::wstring, Entry> entries_;
    int max_tries_;
};

}  // namespace larecomp::devwatch
