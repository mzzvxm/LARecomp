#include "identity_registry.h"
#include "identity_display.h"
#include "identity_key_file.h"
#include "../log_address.h"
#include "../durable_file.h"
#include "../log_writer.h"

#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace larecomp::identity {

namespace {

constexpr const char* kKeyFile = "identity_master.key";
constexpr const char* kDbFile = "identity_db.txt";
constexpr const char* kDbHeader = "# larecomp nick registry v1";
constexpr uint64_t kMaxDbFileBytes = 64ull * 1024 * 1024;
// Addresses followed at once by the daily limit: a day of launch, some 100 MB at most.
constexpr size_t kMaxDailyAddresses = 1'000'000;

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

bool ParseInt64(const std::string& text, int64_t* out) {
    if (text.empty()) return false;
    int64_t value = 0;
    const char* first = text.data();
    const char* last = first + text.size();
    const auto result = std::from_chars(first, last, value);
    if (result.ec != std::errc{} || result.ptr != last) return false;
    *out = value;
    return true;
}

bool IsHexOfSize(const std::string& text, size_t bytes) {
    if (text.size() != bytes * 2) return false;
    uint8_t scratch[32];
    if (bytes > sizeof(scratch)) return false;
    return FromHex(text, scratch, bytes);
}

using RateTable = std::unordered_map<std::string, std::pair<int64_t, int>>;

bool RateLimitReached(RateTable& table, const std::string& key, int64_t window_sec, int max,
                      int64_t now) {
    if (table.size() > kMaxDailyAddresses) {
        std::erase_if(table, [&](const auto& kv) {
            return now < kv.second.first || now - kv.second.first >= window_sec;
        });
        if (table.size() > kMaxDailyAddresses) table.clear();
    }
    const auto it = table.find(key);
    if (it == table.end() || it->second.second == 0 || now < it->second.first ||
        now - it->second.first >= window_sec)
        return false;
    return it->second.second >= max;
}

void CountRate(RateTable& table, const std::string& key, int64_t window_sec, int64_t now) {
    auto& slot = table[key];
    if (slot.second == 0 || now < slot.first || now - slot.first >= window_sec) slot = {now, 0};
    ++slot.second;
}

}  // namespace

bool Registry::ParseDbText(const std::string& text, std::map<std::string, Record>* records,
                           std::string* why) {
    records->clear();
    size_t pos = 0;
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) pos = 3;
    int line_number = 0;
    bool header_seen = false;
    while (pos < text.size()) {
        const size_t newline = text.find('\n', pos);
        const size_t end = newline == std::string::npos ? text.size() : newline;
        std::string line = text.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ++line_number;
        if (!header_seen) {
            std::string header = line;
            while (!header.empty() && (header.back() == ' ' || header.back() == '\t')) header.pop_back();
            if (header != kDbHeader) {
                if (why) *why = "line " + std::to_string(line_number) + ": missing or unknown registry header";
                return false;
            }
            header_seen = true;
        } else {
            // norm, display, pub, created, last_seen, recovery_hash, pending_pub, pending_until
            if (line.empty()) {
                if (newline == std::string::npos) break;
                pos = newline + 1;
                continue;
            }
            if (line[0] == '#' && line.find('\t') == std::string::npos) {
                if (newline == std::string::npos) break;
                pos = newline + 1;
                continue;
            }
            const auto c = SplitTabs(line);
            if (c.size() != 8) {
                if (why) *why = "line " + std::to_string(line_number) + ": expected 8 tab-separated fields";
                return false;
            }
            Record r;
            if (c[0].empty() || !ValidNick(c[0]) || NormalizeNick(c[0]) != c[0]) {
                if (why) *why = "line " + std::to_string(line_number) + ": invalid normalized nick";
                return false;
            }
            r.display = CleanStoredDisplay(c[1]);
            if (!ValidNick(r.display)) {
                if (why) *why = "line " + std::to_string(line_number) + ": invalid display nick";
                return false;
            }
            if (!FromHex(c[2], r.pub, 32)) {
                if (why) *why = "line " + std::to_string(line_number) + ": invalid public key";
                return false;
            }
            if (!ParseInt64(c[3], &r.created) || !ParseInt64(c[4], &r.last_seen)) {
                if (why) *why = "line " + std::to_string(line_number) + ": invalid timestamp";
                return false;
            }
            if (!IsHexOfSize(c[5], 32)) {
                if (why) *why = "line " + std::to_string(line_number) + ": invalid recovery hash";
                return false;
            }
            r.recovery_hash = c[5];
            if (!c[6].empty() && !FromHex(c[6], r.pending_pub, 32)) {
                if (why) *why = "line " + std::to_string(line_number) + ": invalid pending public key";
                return false;
            }
            if (!ParseInt64(c[7], &r.pending_until)) {
                if (why) *why = "line " + std::to_string(line_number) + ": invalid pending time";
                return false;
            }
            if (!records->emplace(c[0], std::move(r)).second) {
                if (why) *why = "line " + std::to_string(line_number) + ": duplicate nick";
                return false;
            }
        }
        if (newline == std::string::npos) break;
        pos = newline + 1;
    }
    if (!header_seen) {
        if (why) *why = "empty file (missing registry header)";
        return false;
    }
    return true;
}

Registry::DbRead Registry::ReadDbFile(const std::filesystem::path& path, std::string* bytes,
                                      std::map<std::string, Record>* records, std::string* why) {
    bytes->clear();
    records->clear();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        if (why) *why = "cannot read " + path.string() + " (not a regular file)";
        return DbRead::kReadError;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (why) *why = "cannot open " + path.string();
        return DbRead::kReadError;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0 || static_cast<uint64_t>(size) > kMaxDbFileBytes) {
        if (why) *why = "cannot read " + path.string() + " (file size out of range)";
        return DbRead::kReadError;
    }
    in.seekg(0, std::ios::beg);
    bytes->resize(static_cast<size_t>(size));
    if (size > 0) in.read(bytes->data(), size);
    if (!in) {
        if (why) *why = "cannot read " + path.string();
        return DbRead::kReadError;
    }
    return ParseDbText(*bytes, records, why) ? DbRead::kOk : DbRead::kInvalid;
}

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
    global_cap_logged_window_ = 0;
    const std::filesystem::path path = config_.dir + kDbFile;
    const std::filesystem::path backup = path.string() + ".bak";
    std::error_code ec;
    const bool primary_exists = std::filesystem::exists(path, ec);
    if (ec) {
        if (error) *error = "cannot inspect " + path.string();
        return false;
    }
    const bool backup_exists = std::filesystem::exists(backup, ec);
    if (ec) {
        if (error) *error = "cannot inspect " + backup.string();
        return false;
    }
    // A fresh installation has neither file; it starts with an empty registry.
    if (!primary_exists && !backup_exists) return true;

    auto refuse = [&](const std::string& why) {
        db_.clear();
        if (error) *error = why;
        return false;
    };
    auto restore = [&](const std::string& bytes, std::map<std::string, Record>&& records) {
        // Restore the good copy without rotating the damaged primary over the backup.
        if (!larecomp::online::DurableWrite(path, bytes, false, false)) {
            return refuse("cannot restore " + path.string() + " from " + backup.string());
        }
        online::WriteLogf("identity: restored %s from %s\n", path.string().c_str(), backup.string().c_str());
        db_ = std::move(records);
        return true;
    };
    auto move_damaged_aside = [&]() {
        std::filesystem::path damaged = path;
        damaged += ".damaged-" + std::to_string(NowUnix());
        std::error_code exists_ec;
        if (std::filesystem::exists(damaged, exists_ec)) {
            for (int i = 1; i < 1000; ++i) {
                std::filesystem::path candidate = damaged;
                candidate += "-" + std::to_string(i);
                std::error_code candidate_ec;
                if (!std::filesystem::exists(candidate, candidate_ec) && !candidate_ec) {
                    damaged = candidate;
                    break;
                }
            }
        }
        std::error_code rename_ec;
        std::filesystem::rename(path, damaged, rename_ec);
        if (rename_ec) {
            if (error) {
                *error = "cannot move damaged " + path.string() + " to " + damaged.string() + ": " +
                         rename_ec.message();
            }
            return false;
        }
        online::WriteLogf("identity: moved damaged %s to %s\n", path.string().c_str(), damaged.string().c_str());
        return true;
    };

    if (primary_exists) {
        std::string primary_bytes, primary_why;
        std::map<std::string, Record> records;
        const DbRead primary_state = ReadDbFile(path, &primary_bytes, &records, &primary_why);
        if (primary_state == DbRead::kOk) {
            db_ = std::move(records);
            return true;
        }
        if (primary_state == DbRead::kReadError) {
            return refuse("cannot read " + path.string() + " (" + primary_why + "); refusing to start");
        }
        if (!backup_exists) {
            return refuse(path.string() + " is damaged (" + primary_why + ") and " + backup.string() +
                          " does not exist; refusing to start");
        }
        std::string backup_bytes, backup_why;
        std::map<std::string, Record> backup_records;
        if (ReadDbFile(backup, &backup_bytes, &backup_records, &backup_why) != DbRead::kOk) {
            return refuse(path.string() + " is damaged (" + primary_why + ") and " + backup.string() +
                          " cannot be used (" + backup_why + "); refusing to start");
        }
        if (!move_damaged_aside()) return false;
        return restore(backup_bytes, std::move(backup_records));
    }

    // Primary is missing but a backup exists: restore from it rather than start empty.
    std::string backup_bytes, backup_why;
    std::map<std::string, Record> backup_records;
    if (ReadDbFile(backup, &backup_bytes, &backup_records, &backup_why) != DbRead::kOk) {
        return refuse(path.string() + " is missing and " + backup.string() + " cannot be used (" +
                      backup_why + "); refusing to start");
    }
    return restore(backup_bytes, std::move(backup_records));
}

size_t Registry::size() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return db_.size();
}

bool Registry::SaveNow() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return Save();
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
    const std::string text = out.str();
    if (static_cast<uint64_t>(text.size()) > kMaxDbFileBytes) {
        online::WriteLogf("identity: cannot save %s (database would exceed %llu bytes)\n", path.c_str(),
                    static_cast<unsigned long long>(kMaxDbFileBytes));
        return false;
    }
    if (larecomp::online::DurableWrite(path, text)) return true;
    online::WriteLogf("identity: cannot save %s\n", path.c_str());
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
    return now - r.last_seen - config_.last_seen_save_gap_sec > config_.expire_sec;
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
    std::string reply = HandleRequest(body, peer_ip);
    // Counted by the status line of the answer: the vocabulary is fixed in this file.
    std::string status = "other";
    if (reply.compare(0, 7, "status=") == 0) status = reply.substr(7, reply.find('\n') - 7);
    std::lock_guard<std::mutex> lk(mtx_);
    ++request_count_;
    ++reply_counts_[status.size() > 24 ? "other" : status];
    return reply;
}

std::string Registry::HandleRequest(const std::string& body, const std::string& peer_ip) {
    std::map<std::string, std::string> f;
    ParseFields(body, f);
    const int64_t now = NowUnix();
    std::lock_guard<std::mutex> lk(mtx_);
    if (RateLimited(ip_rate_, peer_ip, 60, config_.requests_per_ip_per_minute, now))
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
        if (RateLimitReached(register_ip_rate_, peer_ip, 86400, config_.registrations_per_ip_per_day, now))
            return Reply({{"status", "rate_limited"}});
        if (config_.registrations_per_day > 0 &&
            RateLimitReached(register_day_rate_, "all", 86400, config_.registrations_per_day, now)) {
            const auto day = register_day_rate_.find("all");
            const int64_t window = day == register_day_rate_.end() ? now : day->second.first;
            if (global_cap_logged_window_ != window) {
                global_cap_logged_window_ = window;
                online::WriteLogf("identity: global new-nick cap (%d per day) reached; refusing new nicks until the window resets\n",
                            config_.registrations_per_day);
            }
            return Reply({{"status", "rate_limited"}});
        }
        if (it != db_.end())
            online::WriteLogf("identity: \"%s\" expired (unused %lld days), now \"%s\"\n",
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
        CountRate(register_ip_rate_, peer_ip, 86400, now);
        CountRate(register_day_rate_, "all", 86400, now);
        online::WriteLogf("identity: registered \"%s\" key %s\n", nick.c_str(), Fingerprint(pub).c_str());
        return Reply({{"status", "ok"}, {"ticket", IssueTicket(r, now)}, {"recovery", code}});
    }

    Record& r = it->second;
    if (std::memcmp(r.pub, pub, 32) == 0) {
        // Nothing but last_seen would change, and the stored one is recent: the
        // claim is answered without rewriting the database.
        if (r.display == nick && now - r.last_seen < config_.last_seen_save_gap_sec) {
            std::string reply = Reply({{"status", "ok"}, {"ticket", IssueTicket(r, now)}});
            if (r.pending_until) reply += Reply({{"transfer_pending_until", std::to_string(r.pending_until)}});
            return reply;
        }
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
        online::WriteLogf("identity: \"%s\" moved to key %s (recovery code, hold over)\n", nick.c_str(),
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
    if (RateLimited(recover_ip_rate_, peer_ip, 3600, config_.recover_per_ip_per_hour, now) ||
        RateLimited(recover_nick_rate_, norm, 3600, config_.recover_per_nick_per_hour, now))
        return Reply({{"status", "rate_limited"}});
    auto it = db_.find(norm);
    if (it == db_.end()) return Reply({{"status", "unknown_nick"}});
    Record& r = it->second;
    if (std::memcmp(r.pub, pub, 32) == 0) return Reply({{"status", "already_yours"}});
    if (r.recovery_hash != RecoveryHash(norm, code)) {
        online::WriteLogf("identity: wrong recovery code for \"%s\" from %s\n", r.display.c_str(),
                    larecomp::online::LogAddress(peer_ip, config_.log_full_addresses).c_str());
        return Reply({{"status", "bad_code"}});
    }
    const Record old = r;
    std::memcpy(r.pending_pub, pub, 32);
    r.pending_until = now + config_.transfer_hold_sec;
    if (!Save()) { r = old; return Reply({{"status", "storage_error"}}); }
    online::WriteLogf("identity: transfer of \"%s\" to key %s pending until %lld\n", r.display.c_str(),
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
    online::WriteLogf("identity: owner of \"%s\" cancelled a transfer\n", r.display.c_str());
    return Reply({{"status", "ok"}, {"recovery", code}});
}

Registry::Stats Registry::GetStats() const {
    std::lock_guard<std::mutex> lk(mtx_);
    const int64_t now = NowUnix();
    Stats s;
    s.nicks = db_.size();
    s.day_cap = config_.registrations_per_day;
    s.ip_cap = config_.registrations_per_ip_per_day;
    s.tracked_ips = register_ip_rate_.size();
    s.requests = request_count_;
    const auto day = register_day_rate_.find("all");
    if (day != register_day_rate_.end() && day->second.second > 0 && now >= day->second.first &&
        now - day->second.first < 86400) {
        s.day_window_start = day->second.first;
        s.day_count = day->second.second;
    }
    for (const auto& kv : reply_counts_) s.replies.emplace_back(kv.first, kv.second);
    if (now - per_day_at_ >= 30 || per_day_.empty()) {
        per_day_at_ = now;
        const int64_t today = now - now % 86400;
        per_day_.assign(14, {0, 0});
        for (int i = 0; i < 14; ++i) per_day_[i].first = today - int64_t(13 - i) * 86400;
        for (const auto& kv : db_) {
            const int64_t c = kv.second.created;
            if (c >= per_day_[0].first && c < today + 86400) ++per_day_[size_t((c - per_day_[0].first) / 86400)].second;
        }
        pending_cache_ = 0;
        for (const auto& kv : db_) pending_cache_ += kv.second.pending_until > now ? 1 : 0;
    }
    s.created_per_day = per_day_;
    s.pending_transfers = pending_cache_;
    return s;
}

Registry::NickInfo Registry::Lookup(const std::string& nick) const {
    NickInfo out;
    if (!ValidNick(nick)) return out;
    std::lock_guard<std::mutex> lk(mtx_);
    const auto it = db_.find(NormalizeNick(nick));
    if (it == db_.end()) return out;
    const Record& r = it->second;
    out.found = true;
    out.display = r.display;
    out.fingerprint = Fingerprint(r.pub);
    out.created = r.created;
    out.last_seen = r.last_seen;
    out.pending_until = r.pending_until;
    out.expired = Expired(r, NowUnix());
    return out;
}

}  // namespace larecomp::identity
