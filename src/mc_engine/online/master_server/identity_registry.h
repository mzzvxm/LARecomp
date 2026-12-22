#pragma once
//
// The master's nick registry (../protocol/identity_protocol.h): nick -> the
// public key that registered it first, a recovery code per nick, and tickets
// signed with the master's own key.
//
// No admin path: a nick changes hands only by its recovery code (after a hold
// the current owner can cancel from the game) or by sitting unused past the
// expiry. Everything lives in two files next to the exe:
//   identity_master.key  the master's signing seed (hex); made on first run
//   identity_db.txt      one nick per line, rewritten on every change
//

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

#include "../protocol/identity_protocol.h"

namespace larecomp::identity {

// New nicks per caller address per day: a carrier-grade NAT can hold dozens of
// players who all register on launch day.
inline constexpr int kDefaultRegistrationsPerIpPerDay = 50;
// New nicks per day across every address. A guard against a runaway, not a
// ceiling a launch day should reach.
inline constexpr int kDefaultRegistrationsPerDay = 20000;
// An owner claiming a nick it already holds only moves last_seen; that is
// written to disk when the stored value is this old. A nick expires after
// weeks, so the stored value being this stale does not matter.
inline constexpr int64_t kLastSeenSaveGapSec = 6 * 3600;

struct RegistryConfig {
    std::string dir;                              // with a trailing slash; empty = cwd
    int64_t transfer_hold_sec = 7 * 24 * 3600;    // recovery code -> new key, cancelable
    int64_t expire_sec = 90 * 24 * 3600;          // unused this long = free again
    bool log_full_addresses = false;
    // Abuse limits; larger defaults for players behind one carrier address.
    int requests_per_ip_per_minute = 120;
    int recover_per_ip_per_hour = 20;
    int recover_per_nick_per_hour = 5;
    int registrations_per_ip_per_day = kDefaultRegistrationsPerIpPerDay;
    int registrations_per_day = kDefaultRegistrationsPerDay;  // global daily cap; 0 = no global cap
    int64_t last_seen_save_gap_sec = kLastSeenSaveGapSec;
};

class Registry {
public:
    // Loads (or creates) the master key and the database. False = cannot run.
    bool Open(const RegistryConfig& config, std::string* error);

    const uint8_t (&public_key() const)[32] { return keys_.pub; }
    size_t size() const;
    bool SaveNow() const;

    // One POST to kMasterPath: `body` is the request text, `peer_ip` the
    // caller's address (rate limits). Returns the response text.
    std::string Handle(const std::string& body, const std::string& peer_ip);

    // Rate limits: each key counts tries in a window that starts at its first
    // counted try and lasts window_sec from there; a try after the window opens
    // a new one. table maps key -> {window start (unix seconds), tries in it}.
    // True = the try is over max (and counted). The table is cleared when it
    // holds more than 65536 keys.
    static bool RateLimited(std::unordered_map<std::string, std::pair<int64_t, int>>& table,
                            const std::string& key, int64_t window_sec, int max, int64_t now);

 private:
    enum class DbRead { kOk, kInvalid, kReadError };

    struct Record {
        std::string display;  // as last claimed
        uint8_t pub[32] = {};
        int64_t created = 0;
        int64_t last_seen = 0;
        std::string recovery_hash;  // RecoveryHash(normalized, code)
        uint8_t pending_pub[32] = {};
        int64_t pending_until = 0;  // 0 = no transfer pending
    };

    std::string Claim(const std::map<std::string, std::string>& f, int64_t now,
                      const std::string& peer_ip);
    std::string Recover(const std::map<std::string, std::string>& f, int64_t now,
                        const std::string& peer_ip);
    std::string Cancel(const std::map<std::string, std::string>& f, int64_t now);

    static bool ParseDbText(const std::string& text, std::map<std::string, Record>* records,
                            std::string* why);
    static DbRead ReadDbFile(const std::filesystem::path& path, std::string* bytes,
                             std::map<std::string, Record>* records, std::string* why);

    // Signature, clock and replay checks shared by every op. On failure
    // returns the response to send; empty = the request is genuine.
    std::string Authenticate(const std::map<std::string, std::string>& f, const std::string& op,
                             const std::string& extra, int64_t now, std::string& nick,
                             uint8_t (&pub)[32]);

    std::string IssueTicket(const Record& r, int64_t now) const;
    bool Expired(const Record& r, int64_t now) const;
    bool Save() const;

    mutable std::mutex mtx_;
    RegistryConfig config_;
    KeyPair keys_{};
    std::map<std::string, Record> db_;  // key = NormalizeNick
    std::unordered_map<std::string, int64_t> seen_sigs_;  // replay guard: sig hex -> time
    std::unordered_map<std::string, std::pair<int64_t, int>> ip_rate_;
    std::unordered_map<std::string, std::pair<int64_t, int>> recover_ip_rate_;
    std::unordered_map<std::string, std::pair<int64_t, int>> recover_nick_rate_;
    std::unordered_map<std::string, std::pair<int64_t, int>> register_ip_rate_;
    std::unordered_map<std::string, std::pair<int64_t, int>> register_day_rate_;
    int64_t global_cap_logged_window_ = 0;
    friend struct RegistryLimitsProbe;
};

}  // namespace larecomp::identity
