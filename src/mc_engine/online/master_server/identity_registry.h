#pragma once
//
// The master's nick registry (../protocol/identity_protocol.h): nick -> the
// public key that registered it first, a recovery code per nick, and tickets
// signed with the master's own key.
//
// No admin path: a nick changes hands only by its recovery code or, when its owner
// allowed that (site-allow, signed by the nick's key), by the website account it is
// linked to; both after a hold the current owner can cancel from the game. Or by
// sitting unused past the expiry. Everything lives in two files next to
// the exe:
//   identity_master.key  the master's signing seed (hex); made on first run
//   identity.sqlite3     the nicks, one row each
// and, only where the website may recover nicks:
//   identity_site.pub    the website's public key (hex). Read at each of its requests, so
//                        removing the file turns this off at once.
// A server from before the database kept them in identity_db.txt, one nick per
// line. The first start without identity.sqlite3 imports that file (or its .bak
// when it is damaged) and leaves it as it was. It is never read as data again: a
// later start only checks that it did not change, since a change means an older
// server registered nicks the database does not have.
//

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../protocol/identity_protocol.h"

namespace larecomp::identity {

// New nicks per caller address per day: a carrier-grade NAT can hold dozens of
// players who all register on launch day.
inline constexpr int kDefaultRegistrationsPerIpPerDay = 50;
// New nicks per day across every address: no cap, the limit per address is the guard.
inline constexpr int kDefaultRegistrationsPerDay = 0;
// An owner claiming a nick it already holds only moves last_seen; that is
// written to disk when the stored value is this old. Expiry allows for this gap even
// after a restart.
inline constexpr int64_t kLastSeenSaveGapSec = 6 * 3600;

struct RegistryConfig {
    std::string dir;                              // with a trailing slash; empty = cwd
    int64_t transfer_hold_sec = 7 * 24 * 3600;    // recovery code -> new key, cancelable
    int64_t site_hold_sec = 7 * 24 * 3600;        // the same for a move the website started
    int64_t site_block_sec = 7 * 24 * 3600;       // after the owner cancels, the website may not start another
    int64_t expire_sec = 90 * 24 * 3600;          // unused this long = free again
    bool log_full_addresses = false;
    // Abuse limits; larger defaults for players behind one carrier address.
    int requests_per_ip_per_minute = 120;
    int recover_per_ip_per_hour = 20;
    int recover_per_nick_per_hour = 5;
    // Moves the website may start: the second bounds what a stolen website key can do.
    int site_recover_per_nick_per_day = 3;
    int site_recover_per_day = 30;
    int registrations_per_ip_per_day = kDefaultRegistrationsPerIpPerDay;
    int registrations_per_day = kDefaultRegistrationsPerDay;  // global daily cap; 0 = no global cap
    int64_t last_seen_save_gap_sec = kLastSeenSaveGapSec;
};

class Registry {
public:
    Registry();
    ~Registry();

    // Loads (or creates) the master key and the database. False = cannot run.
    bool Open(const RegistryConfig& config, std::string* error);

    const uint8_t (&public_key() const)[32] { return keys_.pub; }
    size_t size() const;
    bool SaveNow() const;

    // One POST to kMasterPath: `body` is the request text, `peer_ip` the
    // caller's address (rate limits). Returns the response text.
    std::string Handle(const std::string& body, const std::string& peer_ip);

    // Read-only figures for the admin panel (no secrets, no keys). Counts are
    // since start; the per-day list is rebuilt at most every 30 s.
    struct Stats {
        size_t nicks = 0;
        size_t pending_transfers = 0;
        int64_t day_window_start = 0;  // unix seconds; 0 = no window open
        int day_count = 0;             // new nicks counted in that window
        int day_cap = 0;
        int ip_cap = 0;
        size_t tracked_ips = 0;
        uint64_t requests = 0;
        std::vector<std::pair<std::string, uint64_t>> replies;  // status -> count
        std::vector<std::pair<int64_t, int>> created_per_day;   // day start (unix), nicks created
    };
    Stats GetStats() const;

    struct NickInfo {
        bool found = false;
        std::string display;
        std::string fingerprint;  // short hash of the key, never the key
        int64_t created = 0;
        int64_t last_seen = 0;
        int64_t pending_until = 0;
        bool expired = false;
    };
    NickInfo Lookup(const std::string& nick) const;

    // Rate limits: each key counts tries in a window that starts at its first
    // counted try and lasts window_sec from there; a try after the window opens
    // a new one. table maps key -> {window start (unix seconds), tries in it}.
    // True = the try is over max (and counted). The table is cleared when it
    // holds more than 65536 keys.
    static bool RateLimited(std::unordered_map<std::string, std::pair<int64_t, int>>& table,
                            const std::string& key, int64_t window_sec, int max, int64_t now);

 private:
    enum class DbRead { kOk, kInvalid, kReadError };
    enum class Found { kYes, kNo, kError };
    struct Store;  // the open database and its statements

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
    // site-allow and site-forbid: the owner's word on whether the website may move the nick.
    std::string AllowSite(const std::map<std::string, std::string>& f, const std::string& op, int64_t now);
    // site-recover, site-cancel and site-status.
    std::string FromSite(const std::map<std::string, std::string>& f, const std::string& op, int64_t now);
    // False when this signature was seen before.
    bool FreshSignature(const uint8_t (&sig)[64], int64_t now);
    std::string HandleRequest(const std::string& body, const std::string& peer_ip);

    // The text file of a server from before the database.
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
    // "site=allowed" or "site=open" for the owner's claim; nothing where the website moves no nicks.
    std::string SiteLine(const std::string& norm, const Record& r) const;
    // The website's public key. False = there is none, so the website may do nothing.
    bool SiteKey(uint8_t (&key)[32]) const;
    bool Expired(const Record& r, int64_t now) const;
    // Writes what was refused, one line with a count per reason, at most once a minute (mtx_ held). The counts of a
    // quiet minute wait for the next request.
    void LogRefusals(int64_t now);

    bool OpenStore(std::string* error);
    // What a first start puts in the database: the old text file's records, and
    // the size and hash that tell later whether that file changed.
    bool ReadLegacy(std::map<std::string, Record>* records, std::map<std::string, std::string>* meta,
                    std::string* error) const;
    bool LegacyUnchanged(std::string* error) const;
    static bool CreateStoreFile(const std::filesystem::path& path, const std::map<std::string, Record>& records,
                                const std::map<std::string, std::string>& meta, std::string* error);
    Found Find(const std::string& norm, Record* out) const;
    // Writes one nick and returns when it is on disk. False = nothing changed.
    // site_blocked_until other than 0 is kept with it (SiteBlockedUntil).
    bool Put(const std::string& norm, const Record& r, bool is_new, int64_t site_blocked_until = 0);
    // Whether the key that has the nick now allowed the website to move it. Another key's word does not count.
    Found SiteAllowed(const std::string& norm, const Record& r) const;
    // Until when the website may not start a move of this nick; 0 = it may. False = the database could not be read.
    bool SiteBlockedUntil(const std::string& norm, int64_t now, int64_t* until) const;

    mutable std::mutex mtx_;
    RegistryConfig config_;
    KeyPair keys_{};
    std::unique_ptr<Store> store_;
    size_t nick_count_ = 0;
    std::unordered_map<std::string, int64_t> seen_sigs_;  // replay guard: sig hex -> time
    std::unordered_map<std::string, std::pair<int64_t, int>> ip_rate_;
    std::unordered_map<std::string, std::pair<int64_t, int>> recover_ip_rate_;
    std::unordered_map<std::string, std::pair<int64_t, int>> recover_nick_rate_;
    std::unordered_map<std::string, std::pair<int64_t, int>> site_nick_rate_;
    std::unordered_map<std::string, std::pair<int64_t, int>> site_day_rate_;
    int64_t opened_at_ = 0;  // the replay guard remembers nothing from before
    std::unordered_map<std::string, std::pair<int64_t, int>> register_ip_rate_;
    std::unordered_map<std::string, std::pair<int64_t, int>> register_day_rate_;
    int64_t global_cap_logged_window_ = 0;
    std::map<std::string, uint64_t> reply_counts_;  // status -> count (admin panel)
    uint64_t request_count_ = 0;
    std::map<std::string, uint64_t> refused_;  // reason -> count since the last line
    int64_t refused_logged_at_ = 0;
    mutable int64_t per_day_at_ = 0;
    mutable std::vector<std::pair<int64_t, int>> per_day_;
    mutable size_t pending_cache_ = 0;
    friend struct RegistryLimitsProbe;
};

}  // namespace larecomp::identity
