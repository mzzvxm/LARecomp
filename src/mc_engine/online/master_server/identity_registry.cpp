#include "identity_registry.h"
#include "identity_display.h"
#include "../log_address.h"
#include "../durable_file.h"

#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace larecomp::identity {

namespace {

constexpr const char* kKeyFile = "identity_master.key";
constexpr const char* kDbFile = "identity_db.txt";
constexpr const char* kDbHeader = "# larecomp nick registry v1";

// Per caller IP: requests per minute of any kind, then recovery attempts.
constexpr int kRequestsPerIpPerMinute = 30;
constexpr int kRecoverPerIpPerHour = 10;
constexpr int kRecoverPerNickPerHour = 5;
constexpr int kRegistrationsPerIpPerDay = 3;

#ifndef _WIN32
const char* KeyFileProblem(const struct stat& info) {
    if (S_ISLNK(info.st_mode)) return "symbolic link";
    if (!S_ISREG(info.st_mode)) return "not a regular file";
    if (info.st_uid != geteuid()) return "owned by another user";
    return nullptr;
}
#endif

std::string Field(const std::map<std::string, std::string>& f, const char* k) {
    auto it = f.find(k);
    return it == f.end() ? std::string() : it->second;
}

std::string Reply(std::initializer_list<std::pair<const char*, std::string>> kv) {
    std::string s;
    for (const auto& [k, v] : kv) s += std::string(k) + "=" + v + "\n";
    return s;
}

bool Zero(const uint8_t (&k)[32]) {
    for (uint8_t b : k)
        if (b) return false;
    return true;
}

std::vector<std::string> SplitTabs(const std::string& line) {
    const size_t first = line.find('\t');
    if (first == std::string::npos) return {};
    std::vector<std::string> out(8);
    out[0] = line.substr(0, first);
    size_t end = line.size();
    for (size_t i = 7; i >= 2; --i) {
        const size_t t = line.rfind('\t', end == 0 ? 0 : end - 1);
        if (t == std::string::npos || t <= first) return {};
        out[i] = line.substr(t + 1, end - t - 1);
        end = t;
    }
    out[1] = line.substr(first + 1, end - first - 1);
    return out;
}

}  // namespace

bool Registry::Open(const RegistryConfig& config, std::string* error) {
    std::lock_guard<std::mutex> lk(mtx_);
    config_ = config;

    // Master key: made once, then kept. Losing it means every relay must pin
    // the new public key and every ticket in the wild stops working.
    uint8_t seed[32];
    {
        const std::filesystem::path path = config_.dir + kKeyFile;
        std::error_code ec;
#ifndef _WIN32
        struct stat key_info{};
        if (lstat(path.c_str(), &key_info) == 0) {
            if (const char* problem = KeyFileProblem(key_info)) {
                if (error) *error = "cannot protect " + path.string() + ": " + problem;
                return false;
            }
        } else if (errno != ENOENT) {
            if (error) *error = "cannot inspect " + path.string();
            return false;
        }
#endif
        const bool exists = std::filesystem::exists(path, ec);
        if (ec) { if (error) *error = "cannot inspect " + path.string(); return false; }
        std::ifstream in(path);
        std::string hex;
        if (exists && in && (in >> hex) && FromHex(hex, seed, sizeof(seed))) {
#ifndef _WIN32
            struct stat info{};
            if (lstat(path.c_str(), &info) != 0) {
                if (error) *error = "cannot inspect " + path.string();
                return false;
            }
            if (const char* problem = KeyFileProblem(info)) {
                if (error) *error = "cannot protect " + path.string() + ": " + problem;
                return false;
            }
            if (chmod(path.c_str(), 0600) != 0) {
                if (error) *error = "cannot protect " + path.string() + ": cannot set owner-only permissions";
                return false;
            }
#endif
        } else if (!exists) {
            if (std::filesystem::exists(path.string() + ".bak", ec) || ec) {
                if (error) *error = "missing " + path.string() + "; check its backup before starting";
                return false;
            }
            RandomBytes(seed, sizeof(seed));
            hex = ToHex(seed, sizeof(seed));
            if (!larecomp::online::DurableWrite(path, hex + "\n", true)) {
                if (error) *error = "cannot write " + config_.dir + kKeyFile;
                return false;
            }
        } else {
            if (error) *error = config_.dir + kKeyFile + " is unreadable; refusing to replace it";
            return false;
        }
        in.close();
        // The signing seed normally never changes; create its backup even on
        // first use, rather than waiting for a rewrite that may never happen.
        if (!std::filesystem::exists(path.string() + ".bak", ec) &&
            !larecomp::online::DurableWrite(path, hex + "\n", true)) {
            if (error) *error = "cannot back up " + path.string();
            return false;
        }
        if (ec) { if (error) *error = "cannot inspect backup of " + path.string(); return false; }
#ifndef _WIN32
        const std::string backup = path.string() + ".bak";
        struct stat backup_info{};
        if (lstat(backup.c_str(), &backup_info) != 0) {
            if (error) *error = "cannot inspect " + backup;
            return false;
        }
        if (const char* problem = KeyFileProblem(backup_info)) {
            if (error) *error = "cannot protect " + backup + ": " + problem;
            return false;
        }
        if (chmod(backup.c_str(), 0600) != 0) {
            if (error) *error = "cannot protect " + backup + ": cannot set owner-only permissions";
            return false;
        }
#endif
    }
    keys_ = KeyPairFromSeed(seed);
    crypto_wipe(seed, sizeof(seed));

    db_.clear();
    std::ifstream in(config_.dir + kDbFile);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        // norm, display, pub, created, last_seen, recovery_hash, pending_pub, pending_until
        const auto c = SplitTabs(line);
        if (c.size() != 8) continue;
        Record r;
        r.display = CleanStoredDisplay(c[1]);
        if (!FromHex(c[2], r.pub, 32)) continue;
        r.created = std::atoll(c[3].c_str());
        r.last_seen = std::atoll(c[4].c_str());
        r.recovery_hash = c[5];
        if (!c[6].empty() && !FromHex(c[6], r.pending_pub, 32)) continue;
        r.pending_until = std::atoll(c[7].c_str());
        db_[c[0]] = r;
    }
    return true;
}

size_t Registry::size() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return db_.size();
}

bool Registry::Save() const {
    const std::string path = config_.dir + kDbFile;
    std::ostringstream out;
    out << kDbHeader << "\n";
    for (const auto& [norm, r] : db_) {
        out << norm << '\t' << r.display << '\t' << ToHex(r.pub, 32) << '\t' << r.created << '\t'
            << r.last_seen << '\t' << r.recovery_hash << '\t'
            << (Zero(r.pending_pub) ? std::string() : ToHex(r.pending_pub, 32)) << '\t'
            << r.pending_until << "\n";
    }
    if (larecomp::online::DurableWrite(path, out.str())) return true;
    std::printf("identity: cannot save %s\n", path.c_str());
    return false;
}

bool Registry::RateLimited(std::unordered_map<std::string, std::pair<int64_t, int>>& table,
                           const std::string& key, int64_t window_sec, int max, int64_t now) {
    if (table.size() > 65536) table.clear();
    auto& slot = table[key];
    // The window starts at the first try counted in it, not at the clock's hour or day.
    if (slot.second == 0 || now < slot.first || now - slot.first >= window_sec) slot = {now, 0};
    return ++slot.second > max;
}

bool Registry::Expired(const Record& r, int64_t now) const {
    return now - r.last_seen > config_.expire_sec;
}

std::string Registry::IssueTicket(const Record& r, int64_t now) const {
    Ticket t{};
    t.body.version = kTicketVersion;
    SetTicketNick(t.body, r.display);
    std::memcpy(t.body.pubkey, r.pub, 32);
    t.body.expires = uint64_t(now + kTicketLifetimeSec);
    Sign(t.sig, keys_, TicketMessage(t.body));
    return ToHex(reinterpret_cast<const uint8_t*>(&t), sizeof(t));
}

std::string Registry::Authenticate(const std::map<std::string, std::string>& f,
                                   const std::string& op, const std::string& extra, int64_t now,
                                   std::string& nick, uint8_t (&pub)[32]) {
    nick = Field(f, "nick");
    const std::string pub_hex = Field(f, "pubkey");
    const std::string sig_hex = Field(f, "sig");
    const int64_t time = std::atoll(Field(f, "time").c_str());
    uint8_t sig[64];
    if (!ValidNick(nick)) return Reply({{"status", "bad_nick"}});
    if (!FromHex(pub_hex, pub, 32) || !FromHex(sig_hex, sig, 64)) return Reply({{"status", "bad_request"}});
    if (time < now - kClockSkewSec || time > now + kClockSkewSec)
        return Reply({{"status", "bad_clock"}, {"server_time", std::to_string(now)}});
    const std::string salt = Field(f, "salt");
    if (salt.size() != 16) return Reply({{"status", "bad_request"}});
    if (!CheckSignature(sig, pub, RequestMessage(op, nick, pub_hex, time, salt, extra)))
        return Reply({{"status", "bad_signature"}});
    // A captured request can't be sent again (the clock window bounds how
    // long the guard has to remember it).
    for (auto it = seen_sigs_.begin(); it != seen_sigs_.end();) {
        if (now - it->second > 2 * kClockSkewSec)
            it = seen_sigs_.erase(it);
        else
            ++it;
    }
    if (!seen_sigs_.emplace(sig_hex, now).second) return Reply({{"status", "replay"}});
    return {};
}

std::string Registry::Handle(const std::string& body, const std::string& peer_ip) {
    std::map<std::string, std::string> f;
    ParseFields(body, f);
    const int64_t now = NowUnix();
    std::lock_guard<std::mutex> lk(mtx_);
    if (RateLimited(ip_rate_, peer_ip, 60, kRequestsPerIpPerMinute, now))
        return Reply({{"status", "rate_limited"}});
    const std::string op = Field(f, "op");
    if (op == "claim") return Claim(f, now, peer_ip);
    if (op == "recover") return Recover(f, now, peer_ip);
    if (op == "cancel") return Cancel(f, now);
    return Reply({{"status", "bad_request"}});
}

std::string Registry::Claim(const std::map<std::string, std::string>& f, int64_t now,
                            const std::string& peer_ip) {
    std::string nick;
    uint8_t pub[32];
    if (std::string err = Authenticate(f, "claim", "", now, nick, pub); !err.empty()) return err;
    const std::string norm = NormalizeNick(nick);
    auto it = db_.find(norm);

    if (it == db_.end() || (Expired(it->second, now) && std::memcmp(it->second.pub, pub, 32) != 0)) {
        // Squatting guard: few new nicks per caller IP per day.
        if (RateLimited(register_ip_rate_, peer_ip, 86400, kRegistrationsPerIpPerDay, now))
            return Reply({{"status", "rate_limited"}});
        if (it != db_.end())
            std::printf("identity: \"%s\" expired (unused %lld days), now \"%s\"\n",
                        it->second.display.c_str(),
                        static_cast<long long>((now - it->second.last_seen) / 86400), nick.c_str());
        Record r;
        r.display = nick;
        std::memcpy(r.pub, pub, 32);
        r.created = now;
        r.last_seen = now;
        const std::string code = NewRecoveryCode();
        r.recovery_hash = RecoveryHash(norm, code);
        const bool had_record = it != db_.end();
        const Record old = had_record ? it->second : Record{};
        db_[norm] = r;
        if (!Save()) {
            if (had_record) db_[norm] = old;
            else db_.erase(norm);
            return Reply({{"status", "storage_error"}});
        }
        std::printf("identity: registered \"%s\" key %s\n", nick.c_str(), Fingerprint(pub).c_str());
        return Reply({{"status", "ok"}, {"ticket", IssueTicket(r, now)}, {"recovery", code}});
    }

    Record& r = it->second;
    if (std::memcmp(r.pub, pub, 32) == 0) {
        const Record old = r;
        r.last_seen = now;
        r.display = nick;  // the owner may change case or spacing
        if (!Save()) { r = old; return Reply({{"status", "storage_error"}}); }
        std::string reply = Reply({{"status", "ok"}, {"ticket", IssueTicket(r, now)}});
        if (r.pending_until) reply += Reply({{"transfer_pending_until", std::to_string(r.pending_until)}});
        return reply;
    }

    if (r.pending_until && std::memcmp(r.pending_pub, pub, 32) == 0) {
        if (now < r.pending_until)
            return Reply({{"status", "pending"}, {"until", std::to_string(r.pending_until)}});
        // The hold ran out and the owner never cancelled: the nick moves.
        std::printf("identity: \"%s\" moved to key %s (recovery code, hold over)\n", nick.c_str(),
                    Fingerprint(pub).c_str());
        const Record old = r;
        std::memcpy(r.pub, pub, 32);
        std::memset(r.pending_pub, 0, 32);
        r.pending_until = 0;
        r.display = nick;
        r.last_seen = now;
        const std::string code = NewRecoveryCode();
        r.recovery_hash = RecoveryHash(norm, code);
        if (!Save()) { r = old; return Reply({{"status", "storage_error"}}); }
        return Reply({{"status", "ok"}, {"ticket", IssueTicket(r, now)}, {"recovery", code},
                      {"transferred", "1"}});
    }

    return Reply({{"status", "taken"}, {"owner_nick", r.display}});
}

std::string Registry::Recover(const std::map<std::string, std::string>& f, int64_t now,
                              const std::string& peer_ip) {
    const std::string code = Field(f, "code");
    std::string nick;
    uint8_t pub[32];
    if (std::string err = Authenticate(f, "recover", CanonicalCode(code), now, nick, pub); !err.empty())
        return err;
    const std::string norm = NormalizeNick(nick);
    if (RateLimited(recover_ip_rate_, peer_ip, 3600, kRecoverPerIpPerHour, now) ||
        RateLimited(recover_nick_rate_, norm, 3600, kRecoverPerNickPerHour, now))
        return Reply({{"status", "rate_limited"}});
    auto it = db_.find(norm);
    if (it == db_.end()) return Reply({{"status", "unknown_nick"}});
    Record& r = it->second;
    if (std::memcmp(r.pub, pub, 32) == 0) return Reply({{"status", "already_yours"}});
    if (r.recovery_hash != RecoveryHash(norm, code)) {
        std::printf("identity: wrong recovery code for \"%s\" from %s\n", r.display.c_str(),
                    larecomp::online::LogAddress(peer_ip, config_.log_full_addresses).c_str());
        return Reply({{"status", "bad_code"}});
    }
    const Record old = r;
    std::memcpy(r.pending_pub, pub, 32);
    r.pending_until = now + config_.transfer_hold_sec;
    if (!Save()) { r = old; return Reply({{"status", "storage_error"}}); }
    std::printf("identity: transfer of \"%s\" to key %s pending until %lld\n", r.display.c_str(),
                Fingerprint(pub).c_str(), static_cast<long long>(r.pending_until));
    return Reply({{"status", "pending"}, {"until", std::to_string(r.pending_until)}});
}

std::string Registry::Cancel(const std::map<std::string, std::string>& f, int64_t now) {
    std::string nick;
    uint8_t pub[32];
    if (std::string err = Authenticate(f, "cancel", "", now, nick, pub); !err.empty()) return err;
    auto it = db_.find(NormalizeNick(nick));
    if (it == db_.end() || std::memcmp(it->second.pub, pub, 32) != 0)
        return Reply({{"status", "not_owner"}});
    Record& r = it->second;
    if (!r.pending_until) return Reply({{"status", "nothing_pending"}});
    // Whoever asked had the code, so it is no secret any more: a new one.
    const Record old = r;
    std::memset(r.pending_pub, 0, 32);
    r.pending_until = 0;
    r.last_seen = now;
    const std::string code = NewRecoveryCode();
    r.recovery_hash = RecoveryHash(it->first, code);
    if (!Save()) { r = old; return Reply({{"status", "storage_error"}}); }
    std::printf("identity: owner of \"%s\" cancelled a transfer\n", r.display.c_str());
    return Reply({{"status", "ok"}, {"recovery", code}});
}

}  // namespace larecomp::identity
