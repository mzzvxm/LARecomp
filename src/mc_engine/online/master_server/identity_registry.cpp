#include "identity_registry.h"
#include "identity_display.h"
#include "identity_key_file.h"
#include "../log_address.h"
#include "../durable_file.h"
#include "../log_writer.h"
#include "../sqlite_store.h"

#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace larecomp::identity {

namespace {

constexpr const char* kKeyFile = "identity_master.key";
constexpr const char* kDbFile = "identity.sqlite3";
constexpr const char* kSiteKeyFile = "identity_site.pub";
// The text file of a server from before the database, its header and the size it could reach.
constexpr const char* kLegacyFile = "identity_db.txt";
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

// The columns of a nick, in the order Read and Write take them.
#define NICK_COLUMNS "display, pub, created, last_seen, recovery_hash, pending_pub, pending_until"

struct Registry::Store {
    online::SqliteDb db;  // first, so it closes after its statements
    online::SqliteStatement find, put, blocked, block, allowed, allow, forbid;

    bool Prepare(std::string* why) {
        return db.Prepare(find, "SELECT " NICK_COLUMNS " FROM nicks WHERE norm = ?;", why) &&
               db.Prepare(put, "INSERT INTO nicks(norm, " NICK_COLUMNS ") VALUES (?, ?, ?, ?, ?, ?, ?, ?)"
                               " ON CONFLICT(norm) DO UPDATE SET display = excluded.display, pub = excluded.pub,"
                               " created = excluded.created, last_seen = excluded.last_seen,"
                               " recovery_hash = excluded.recovery_hash, pending_pub = excluded.pending_pub,"
                               " pending_until = excluded.pending_until;", why) &&
               db.Prepare(blocked, "SELECT until FROM site_blocks WHERE norm = ?;", why) &&
               db.Prepare(block, "INSERT OR REPLACE INTO site_blocks(norm, until) VALUES (?, ?);", why) &&
               db.Prepare(allowed, "SELECT pub FROM site_allowed WHERE norm = ?;", why) &&
               db.Prepare(allow, "INSERT OR REPLACE INTO site_allowed(norm, pub, since) VALUES (?, ?, ?);", why) &&
               db.Prepare(forbid, "DELETE FROM site_allowed WHERE norm = ?;", why);
    }

    bool Block(const std::string& norm, int64_t until, std::string* why) {
        block.Reset();
        const bool ok = block.BindText(1, norm) && block.BindInt(2, until) && block.StepDone(why);
        block.Reset();
        return ok;
    }

    bool Write(const std::string& norm, const Record& r, std::string* why) {
        put.Reset();
        const bool ok = put.BindText(1, norm) && put.BindText(2, r.display) && put.BindBlob(3, r.pub, 32) &&
                        put.BindInt(4, r.created) && put.BindInt(5, r.last_seen) && put.BindText(6, r.recovery_hash) &&
                        put.BindBlob(7, r.pending_pub, Zero(r.pending_pub) ? 0 : 32) &&
                        put.BindInt(8, r.pending_until) && put.StepDone(why);
        put.Reset();
        return ok;
    }

    static bool Read(const online::SqliteStatement& s, int first, Record* out) {
        const std::vector<uint8_t> pub = s.ColumnBlob(first + 1), pending = s.ColumnBlob(first + 5);
        if (pub.size() != 32 || (!pending.empty() && pending.size() != 32)) return false;
        Record r;
        r.display = s.ColumnText(first);
        std::memcpy(r.pub, pub.data(), 32);
        r.created = s.ColumnInt(first + 2);
        r.last_seen = s.ColumnInt(first + 3);
        r.recovery_hash = s.ColumnText(first + 4);
        if (!pending.empty()) std::memcpy(r.pending_pub, pending.data(), 32);
        r.pending_until = s.ColumnInt(first + 6);
        *out = std::move(r);
        return true;
    }

    // One number; `at` is the statement's only parameter, when it has one.
    bool Count(const char* sql, const int64_t* at, int64_t* out, std::string* why) {
        online::SqliteStatement s;
        bool row = false;
        if (!db.Prepare(s, sql, why) || (at && !s.BindInt(1, *at)) || !s.Step(&row, why) || !row) return false;
        *out = s.ColumnInt(0);
        return true;
    }
};

namespace {

constexpr const char* kSchema =
    "CREATE TABLE meta (key TEXT PRIMARY KEY NOT NULL, value TEXT NOT NULL) WITHOUT ROWID;"
    "INSERT INTO meta(key, value) VALUES ('schema_version', '1');"
    "CREATE TABLE nicks (norm TEXT PRIMARY KEY NOT NULL, display TEXT NOT NULL, pub BLOB NOT NULL,"
    " created INTEGER NOT NULL, last_seen INTEGER NOT NULL, recovery_hash TEXT NOT NULL,"
    " pending_pub BLOB NOT NULL, pending_until INTEGER NOT NULL) WITHOUT ROWID;"
    "CREATE INDEX nicks_created ON nicks(created);"
    "CREATE INDEX nicks_pending ON nicks(pending_until) WHERE pending_until > 0;";

// What the website may do with a nick. Tables of their own, made when they are missing, so the version stays 1 and an
// older server still opens the database.
//   site_blocks   the owner cancelled a move: until when the website may not start another
//   site_allowed  the owner allowed moves: the key that said so, and when
constexpr const char* kSiteTables =
    "CREATE TABLE IF NOT EXISTS site_blocks (norm TEXT PRIMARY KEY NOT NULL, until INTEGER NOT NULL) WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS site_allowed (norm TEXT PRIMARY KEY NOT NULL, pub BLOB NOT NULL,"
    " since INTEGER NOT NULL) WITHOUT ROWID;";

// False = the database could not be read. A key it does not have gives "".
bool GetMeta(online::SqliteDb& db, const char* key, std::string* out, std::string* why) {
    online::SqliteStatement s;
    bool row = false;
    out->clear();
    if (!db.Prepare(s, "SELECT value FROM meta WHERE key = ?;", why) || !s.BindText(1, key) || !s.Step(&row, why))
        return false;
    if (row) *out = s.ColumnText(0);
    return true;
}

void RemoveSidecars(const std::filesystem::path& path) {
    std::error_code ec;
    for (const char* suffix : {"-journal", "-wal", "-shm"}) std::filesystem::remove(path.string() + suffix, ec);
}

template <typename R>
bool Same(const R& a, const R& b) {
    return a.display == b.display && std::memcmp(a.pub, b.pub, 32) == 0 && a.created == b.created &&
           a.last_seen == b.last_seen && a.recovery_hash == b.recovery_hash &&
           std::memcmp(a.pending_pub, b.pending_pub, 32) == 0 && a.pending_until == b.pending_until;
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
    opened_at_ = NowUnix();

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

    global_cap_logged_window_ = 0;
    if (OpenStore(error)) return true;
    store_.reset();
    nick_count_ = 0;
    return false;
}

Registry::Registry() = default;
Registry::~Registry() = default;

bool Registry::ReadLegacy(std::map<std::string, Record>* records, std::map<std::string, std::string>* meta,
                          std::string* error) const {
    const std::filesystem::path path = config_.dir + kLegacyFile;
    const std::filesystem::path backup = path.string() + ".bak";
    std::error_code ec;
    const bool primary_exists = std::filesystem::exists(path, ec);
    if (ec) {
        *error = "cannot inspect " + path.string();
        return false;
    }
    const bool backup_exists = std::filesystem::exists(backup, ec);
    if (ec) {
        *error = "cannot inspect " + backup.string();
        return false;
    }
    // A fresh installation has neither file; it starts with an empty registry.
    if (!primary_exists && !backup_exists) return true;

    std::string bytes, why = path.string() + " is missing";
    if (primary_exists) {
        std::string primary_why;
        const DbRead state = ReadDbFile(path, &bytes, records, &primary_why);
        if (state == DbRead::kReadError) {
            *error = "cannot read " + path.string() + " (" + primary_why + "); refusing to start";
            return false;
        }
        (*meta)["legacy_size"] = std::to_string(bytes.size());
        (*meta)["legacy_sha256"] = online::Sha256Hex(bytes.data(), bytes.size());
        if (state == DbRead::kOk) {
            online::WriteLogf("identity: importing %zu nick(s) from %s\n", records->size(), path.string().c_str());
            return true;
        }
        why = path.string() + " is damaged (" + primary_why + ")";
        if (!backup_exists) {
            *error = why + " and " + backup.string() + " does not exist; refusing to start";
            return false;
        }
    }
    // Damaged or missing with a backup beside it: the complete copy, rather than part of the
    // nicks or none.
    std::string backup_why;
    if (ReadDbFile(backup, &bytes, records, &backup_why) != DbRead::kOk) {
        *error = why + " and " + backup.string() + " cannot be used (" + backup_why + "); refusing to start";
        return false;
    }
    online::WriteLogf("identity: importing %zu nick(s) from %s (%s)\n", records->size(), backup.string().c_str(),
                      why.c_str());
    return true;
}

bool Registry::LegacyUnchanged(std::string* error) const {
    const std::filesystem::path path = config_.dir + kLegacyFile;
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) {
        *error = "cannot inspect " + path.string();
        return false;
    }
    if (!exists) return true;
    std::string size, hash, detail;
    if (!GetMeta(store_->db, "legacy_size", &size, &detail) || !GetMeta(store_->db, "legacy_sha256", &hash, &detail)) {
        *error = "cannot read " + config_.dir + kDbFile + ": " + detail;
        return false;
    }
    const uint64_t actual = std::filesystem::file_size(path, ec);
    if (!ec && std::to_string(actual) == size) {
        std::ifstream in(path, std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(in), {}};
        if (in && online::Sha256Hex(bytes.data(), bytes.size()) == hash) return true;
    }
    *error = path.string() + " is not the file " + kDbFile + " was made from, so an older server may have registered "
             "nicks in it. Move " + kDbFile + " (with its -wal and -shm files) aside to import the text file again, "
             "or move " + kLegacyFile + " aside to keep the database; refusing to start";
    return false;
}

bool Registry::CreateStoreFile(const std::filesystem::path& path, const std::map<std::string, Record>& records,
                               const std::map<std::string, std::string>& meta, std::string* error) {
    // Built beside its place and moved there whole: a start cut short leaves no half import.
    const std::filesystem::path temp = path.string() + ".tmp";
    std::error_code ec;
    std::filesystem::remove(temp, ec);
    RemoveSidecars(temp);
    std::string detail;
    const bool ok = [&] {
        Store s;
        if (!s.db.Open(temp, false, &detail) || !s.db.Exec(kSchema, &detail) || !s.db.Exec(kSiteTables, &detail) ||
            !s.Prepare(&detail) || !s.db.Begin(&detail))
            return false;
        for (const auto& [key, value] : meta) {
            online::SqliteStatement put;
            if (!s.db.Prepare(put, "INSERT INTO meta(key, value) VALUES (?, ?);", &detail) || !put.BindText(1, key) ||
                !put.BindText(2, value) || !put.StepDone(&detail))
                return false;
        }
        for (const auto& [norm, r] : records)
            if (!s.Write(norm, r, &detail)) return false;
        if (!s.db.Commit(&detail)) return false;
        // Read back and compared before anything depends on it.
        online::SqliteStatement all;
        if (!s.db.Prepare(all, "SELECT norm, " NICK_COLUMNS " FROM nicks ORDER BY norm;", &detail)) return false;
        auto want = records.begin();
        for (bool row = false;; ++want) {
            if (!all.Step(&row, &detail)) return false;
            if (!row) break;
            Record got;
            if (want == records.end() || all.ColumnText(0) != want->first || !Store::Read(all, 1, &got) ||
                !Same(got, want->second)) {
                detail = "a nick did not read back as it was written";
                return false;
            }
        }
        if (want != records.end()) detail = "nicks are missing after the import";
        return want == records.end();
    }();
    if (ok) {
        RemoveSidecars(temp);
        RemoveSidecars(path);
        if (online::durable_detail::Replace(temp, path)) {
            if (online::durable_detail::SyncDirectory(path)) return true;
            std::filesystem::remove(path, ec);
        }
        detail = "cannot move it into place";
    }
    RemoveSidecars(temp);
    std::filesystem::remove(temp, ec);
    *error = "cannot create " + path.string() + ": " + detail;
    return false;
}

bool Registry::OpenStore(std::string* error) {
    std::string detail;
    if (!error) error = &detail;
    store_.reset();
    nick_count_ = 0;
    const std::filesystem::path path = config_.dir + kDbFile;
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) {
        *error = "cannot inspect " + path.string();
        return false;
    }
    if (!exists) {
        std::map<std::string, Record> records;
        std::map<std::string, std::string> meta;
        if (!ReadLegacy(&records, &meta, error) || !CreateStoreFile(path, records, meta, error)) return false;
    }
    store_ = std::make_unique<Store>();
    std::string why, version;
    // The quick check: a nick is its table row, and the indexes only serve the panel's counts.
    if (!store_->db.Open(path, true, &why, true) || !GetMeta(store_->db, "schema_version", &version, &why)) {
        *error = "cannot open " + path.string() + ": " + why + "; refusing to start";
        return false;
    }
    if (version != "1") {
        *error = path.string() + " has version \"" + version + "\", which this server does not know; refusing to start";
        return false;
    }
    int64_t count = 0;
    if (!store_->db.Exec(kSiteTables, &why) || !store_->Prepare(&why) ||
        !store_->Count("SELECT COUNT(*) FROM nicks;", nullptr, &count, &why)) {
        *error = "cannot read " + path.string() + ": " + why + "; refusing to start";
        return false;
    }
    if (!LegacyUnchanged(error)) return false;
    nick_count_ = static_cast<size_t>(count);
    return true;
}

Registry::Found Registry::Find(const std::string& norm, Record* out) const {
    if (!store_) return Found::kError;
    online::SqliteStatement& s = store_->find;
    std::string why;
    bool row = false;
    s.Reset();
    if (!s.BindText(1, norm) || !s.Step(&row, &why)) {
        s.Reset();
        online::WriteLogf("identity: cannot read %s: %s\n", kDbFile, why.c_str());
        return Found::kError;
    }
    const bool good = !row || Store::Read(s, 0, out);
    s.Reset();  // an open read would keep the write-ahead log from being folded in
    if (!good) {
        online::WriteLogf("identity: the row of a nick in %s is damaged\n", kDbFile);
        return Found::kError;
    }
    return row ? Found::kYes : Found::kNo;
}

bool Registry::SiteKey(uint8_t (&key)[32]) const {
    std::ifstream in(std::filesystem::path(config_.dir + kSiteKeyFile));
    std::string hex;
    return (in >> hex) && FromHex(hex, key, sizeof(key)) && !Zero(key);
}

Registry::Found Registry::SiteAllowed(const std::string& norm, const Record& r) const {
    if (!store_) return Found::kError;
    online::SqliteStatement& s = store_->allowed;
    std::string why;
    bool row = false;
    s.Reset();
    const bool ok = s.BindText(1, norm) && s.Step(&row, &why);
    const std::vector<uint8_t> pub = ok && row ? s.ColumnBlob(0) : std::vector<uint8_t>();
    s.Reset();
    if (!ok) {
        online::WriteLogf("identity: cannot read %s: %s\n", kDbFile, why.c_str());
        return Found::kError;
    }
    return pub.size() == 32 && std::memcmp(pub.data(), r.pub, 32) == 0 ? Found::kYes : Found::kNo;
}

std::string Registry::SiteLine(const std::string& norm, const Record& r) const {
    uint8_t site[32];
    if (!SiteKey(site)) return {};
    const Found allowed = SiteAllowed(norm, r);
    if (allowed == Found::kError) return {};
    return Reply({{"site", allowed == Found::kYes ? "allowed" : "open"}});
}

bool Registry::SiteBlockedUntil(const std::string& norm, int64_t now, int64_t* until) const {
    *until = 0;
    if (!store_) return false;
    online::SqliteStatement& s = store_->blocked;
    std::string why;
    bool row = false;
    s.Reset();
    const bool ok = s.BindText(1, norm) && s.Step(&row, &why);
    if (ok && row && s.ColumnInt(0) > now) *until = s.ColumnInt(0);
    s.Reset();
    if (!ok) online::WriteLogf("identity: cannot read %s: %s\n", kDbFile, why.c_str());
    return ok;
}

bool Registry::Put(const std::string& norm, const Record& r, bool is_new, int64_t site_blocked_until) {
    std::string why = "it is not open";
    if (store_ && store_->db.Begin(&why)) {
        if (!store_->Write(norm, r, &why) ||
            (site_blocked_until && !store_->Block(norm, site_blocked_until, &why))) {
            store_->db.Rollback();
        } else if (store_->db.Commit(&why)) {
            if (is_new) ++nick_count_;
            return true;
        }
    }
    online::WriteLogf("identity: cannot save to %s: %s\n", kDbFile, why.c_str());
    return false;
}

size_t Registry::size() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return nick_count_;
}

bool Registry::SaveNow() const {
    std::lock_guard<std::mutex> lk(mtx_);
    std::string why = "it is not open", warning;
    if (!store_ || !store_->db.Flush(&why, &warning)) {
        online::WriteLogf("identity: cannot save to %s: %s\n", kDbFile, why.c_str());
        return false;
    }
    if (!warning.empty()) online::WriteLogf("identity: %s: %s\n", kDbFile, warning.c_str());
    return true;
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
    if (!FreshSignature(sig, now)) return Reply({{"status", "replay"}});
    return {};
}

bool Registry::FreshSignature(const uint8_t (&sig)[64], int64_t now) {
    // A captured request can't be sent again (the clock window bounds how
    // long the guard has to remember it). Kept as bytes written back to hex, so the
    // same signature in capital letters is still the same.
    for (auto it = seen_sigs_.begin(); it != seen_sigs_.end();) {
        if (now - it->second > 2 * kClockSkewSec)
            it = seen_sigs_.erase(it);
        else
            ++it;
    }
    return seen_sigs_.emplace(ToHex(sig, sizeof(sig)), now).second;
}

std::string Registry::Handle(const std::string& body, const std::string& peer_ip) {
    std::string reply = HandleRequest(body, peer_ip);
    // Counted by the status line of the answer: the vocabulary is fixed in this file.
    std::string status = "other";
    if (reply.compare(0, 7, "status=") == 0) status = reply.substr(7, reply.find('\n') - 7);
    std::lock_guard<std::mutex> lk(mtx_);
    ++request_count_;
    ++reply_counts_[status.size() > 24 ? "other" : status];
    // The limits count themselves where they refuse: each has its own name.
    for (const char* reason : {"bad_clock", "bad_nick", "bad_signature", "bad_request", "replay", "storage_error"})
        if (status == reason) ++refused_[status];
    LogRefusals(NowUnix());
    return reply;
}

void Registry::LogRefusals(int64_t now) {
    if (refused_.empty() || (now >= refused_logged_at_ && now - refused_logged_at_ < 60)) return;
    std::string line;
    for (const auto& [reason, count] : refused_) line += " " + reason + "=" + std::to_string(count);
    online::WriteLogf("identity: refused:%s\n", line.c_str());
    refused_.clear();
    refused_logged_at_ = now;
}

std::string Registry::HandleRequest(const std::string& body, const std::string& peer_ip) {
    std::map<std::string, std::string> f;
    ParseFields(body, f);
    const int64_t now = NowUnix();
    std::lock_guard<std::mutex> lk(mtx_);
    if (RateLimited(ip_rate_, peer_ip, 60, config_.requests_per_ip_per_minute, now)) {
        ++refused_["rate_requests"];
        return Reply({{"status", "rate_limited"}});
    }
    const std::string op = Field(f, "op");
    if (op == "claim") return Claim(f, now, peer_ip);
    if (op == "recover") return Recover(f, now, peer_ip);
    if (op == "cancel") return Cancel(f, now);
    if (op == "site-allow" || op == "site-forbid") return AllowSite(f, op, now);
    if (op == "site-recover" || op == "site-cancel" || op == "site-status") return FromSite(f, op, now);
    return Reply({{"status", "bad_request"}});
}

std::string Registry::Claim(const std::map<std::string, std::string>& f, int64_t now,
                            const std::string& peer_ip) {
    std::string nick;
    uint8_t pub[32];
    if (std::string err = Authenticate(f, "claim", "", now, nick, pub); !err.empty()) return err;
    const std::string norm = NormalizeNick(nick);
    Record r;
    const Found found = Find(norm, &r);
    if (found == Found::kError) return Reply({{"status", "storage_error"}});

    if (found == Found::kNo || (Expired(r, now) && std::memcmp(r.pub, pub, 32) != 0)) {
        // Squatting guard: few new nicks per caller IP per day.
        if (RateLimitReached(register_ip_rate_, peer_ip, 86400, config_.registrations_per_ip_per_day, now)) {
            ++refused_["rate_new_names"];
            return Reply({{"status", "rate_limited"}});
        }
        if (config_.registrations_per_day > 0 &&
            RateLimitReached(register_day_rate_, "all", 86400, config_.registrations_per_day, now)) {
            const auto day = register_day_rate_.find("all");
            const int64_t window = day == register_day_rate_.end() ? now : day->second.first;
            if (global_cap_logged_window_ != window) {
                global_cap_logged_window_ = window;
                online::WriteLogf("identity: global new-nick cap (%d per day) reached; refusing new nicks until the window resets\n",
                                  config_.registrations_per_day);
            }
            ++refused_["rate_new_names_all"];
            return Reply({{"status", "rate_limited"}});
        }
        if (found == Found::kYes)
            online::WriteLogf("identity: \"%s\" expired (unused %lld days), now \"%s\"\n",
                              r.display.c_str(),
                              static_cast<long long>((now - r.last_seen) / 86400), nick.c_str());
        r = Record{};
        r.display = nick;
        std::memcpy(r.pub, pub, 32);
        r.created = now;
        r.last_seen = now;
        const std::string code = NewRecoveryCode();
        r.recovery_hash = RecoveryHash(norm, code);
        if (!Put(norm, r, found == Found::kNo)) return Reply({{"status", "storage_error"}});
        CountRate(register_ip_rate_, peer_ip, 86400, now);
        CountRate(register_day_rate_, "all", 86400, now);
        online::WriteLogf("identity: registered \"%s\" key %s\n", nick.c_str(), Fingerprint(pub).c_str());
        return Reply({{"status", "ok"}, {"ticket", IssueTicket(r, now)}, {"recovery", code}}) + SiteLine(norm, r);
    }

    if (std::memcmp(r.pub, pub, 32) == 0) {
        // Nothing but last_seen would change, and the stored one is recent: the
        // claim is answered without writing to the database.
        if (r.display == nick && now - r.last_seen < config_.last_seen_save_gap_sec) {
            std::string reply = Reply({{"status", "ok"}, {"ticket", IssueTicket(r, now)}}) + SiteLine(norm, r);
            if (r.pending_until) reply += Reply({{"transfer_pending_until", std::to_string(r.pending_until)}});
            return reply;
        }
        r.last_seen = now;
        r.display = nick;  // the owner may change case or spacing
        if (!Put(norm, r, false)) return Reply({{"status", "storage_error"}});
        std::string reply = Reply({{"status", "ok"}, {"ticket", IssueTicket(r, now)}}) + SiteLine(norm, r);
        if (r.pending_until) reply += Reply({{"transfer_pending_until", std::to_string(r.pending_until)}});
        return reply;
    }

    if (r.pending_until && std::memcmp(r.pending_pub, pub, 32) == 0) {
        if (now < r.pending_until)
            return Reply({{"status", "pending"}, {"until", std::to_string(r.pending_until)}});
        // The hold ran out and the owner never cancelled: the nick moves.
        online::WriteLogf("identity: \"%s\" moved to key %s (hold over)\n", nick.c_str(),
                          Fingerprint(pub).c_str());
        std::memcpy(r.pub, pub, 32);
        std::memset(r.pending_pub, 0, 32);
        r.pending_until = 0;
        r.display = nick;
        r.last_seen = now;
        const std::string code = NewRecoveryCode();
        r.recovery_hash = RecoveryHash(norm, code);
        if (!Put(norm, r, false)) return Reply({{"status", "storage_error"}});
        return Reply({{"status", "ok"}, {"ticket", IssueTicket(r, now)}, {"recovery", code},
                      {"transferred", "1"}}) +
               SiteLine(norm, r);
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
        RateLimited(recover_nick_rate_, norm, 3600, config_.recover_per_nick_per_hour, now)) {
        ++refused_["rate_recover"];
        return Reply({{"status", "rate_limited"}});
    }
    Record r;
    const Found found = Find(norm, &r);
    if (found == Found::kError) return Reply({{"status", "storage_error"}});
    if (found == Found::kNo) return Reply({{"status", "unknown_nick"}});
    if (std::memcmp(r.pub, pub, 32) == 0) return Reply({{"status", "already_yours"}});
    if (r.recovery_hash != RecoveryHash(norm, code)) {
        online::WriteLogf("identity: wrong recovery code for \"%s\" from %s\n", r.display.c_str(),
                          larecomp::online::LogAddress(peer_ip, config_.log_full_addresses).c_str());
        return Reply({{"status", "bad_code"}});
    }
    // The code of a player already waiting for this nick does not move the date back.
    const int64_t until = now + config_.transfer_hold_sec;
    if (!r.pending_until || std::memcmp(r.pending_pub, pub, 32) != 0 || r.pending_until > until)
        r.pending_until = until;
    std::memcpy(r.pending_pub, pub, 32);
    if (!Put(norm, r, false)) return Reply({{"status", "storage_error"}});
    online::WriteLogf("identity: transfer of \"%s\" to key %s pending until %lld\n", r.display.c_str(),
                      Fingerprint(pub).c_str(), static_cast<long long>(r.pending_until));
    return Reply({{"status", "pending"}, {"until", std::to_string(r.pending_until)}});
}

std::string Registry::Cancel(const std::map<std::string, std::string>& f, int64_t now) {
    std::string nick;
    uint8_t pub[32];
    if (std::string err = Authenticate(f, "cancel", "", now, nick, pub); !err.empty()) return err;
    const std::string norm = NormalizeNick(nick);
    Record r;
    const Found found = Find(norm, &r);
    if (found == Found::kError) return Reply({{"status", "storage_error"}});
    if (found == Found::kNo || std::memcmp(r.pub, pub, 32) != 0) return Reply({{"status", "not_owner"}});
    if (!r.pending_until) return Reply({{"status", "nothing_pending"}});
    // Whoever asked had the code, so it is no secret any more: a new one.
    std::memset(r.pending_pub, 0, 32);
    r.pending_until = 0;
    r.last_seen = now;
    const std::string code = NewRecoveryCode();
    r.recovery_hash = RecoveryHash(norm, code);
    if (!Put(norm, r, false, now + config_.site_block_sec)) return Reply({{"status", "storage_error"}});
    online::WriteLogf("identity: owner of \"%s\" cancelled a transfer\n", r.display.c_str());
    return Reply({{"status", "ok"}, {"recovery", code}});
}

std::string Registry::AllowSite(const std::map<std::string, std::string>& f, const std::string& op, int64_t now) {
    std::string nick;
    uint8_t pub[32], site[32];
    if (std::string err = Authenticate(f, op, "", now, nick, pub); !err.empty()) return err;
    const bool allow = op == "site-allow";
    if (allow && !SiteKey(site)) return Reply({{"status", "not_available"}});
    const std::string norm = NormalizeNick(nick);
    Record r;
    const Found found = Find(norm, &r);
    if (found == Found::kError) return Reply({{"status", "storage_error"}});
    if (found == Found::kNo || std::memcmp(r.pub, pub, 32) != 0) return Reply({{"status", "not_owner"}});
    const Found before = SiteAllowed(norm, r);
    if (before == Found::kError) return Reply({{"status", "storage_error"}});
    if ((before == Found::kYes) != allow) {
        online::SqliteStatement& s = allow ? store_->allow : store_->forbid;
        std::string why;
        s.Reset();
        const bool ok = s.BindText(1, norm) && (!allow || (s.BindBlob(2, r.pub, 32) && s.BindInt(3, now))) &&
                        s.StepDone(&why);
        s.Reset();
        if (!ok) {
            online::WriteLogf("identity: cannot save to %s: %s\n", kDbFile, why.c_str());
            return Reply({{"status", "storage_error"}});
        }
        online::WriteLogf("identity: owner of \"%s\" %s the website to move it\n", r.display.c_str(),
                          allow ? "allowed" : "no longer allows");
    }
    return Reply({{"status", "ok"}, {"site", allow ? "allowed" : "open"}});
}

std::string Registry::FromSite(const std::map<std::string, std::string>& f, const std::string& op, int64_t now) {
    uint8_t site[32];
    if (!SiteKey(site)) return Reply({{"status", "not_available"}});
    const std::string nick = Field(f, "nick");
    const std::string linked_hex = Field(f, "linked");
    const std::string new_hex = Field(f, "pubkey");
    const std::string salt = Field(f, "salt");
    const int64_t time = std::atoll(Field(f, "time").c_str());
    uint8_t linked[32], pub[32], sig[64];
    if (!ValidNick(nick)) return Reply({{"status", "bad_nick"}});
    if (!FromHex(linked_hex, linked, 32) || !FromHex(new_hex, pub, 32) || !FromHex(Field(f, "sig"), sig, 64) ||
        salt.size() != 16 || Zero(pub))
        return Reply({{"status", "bad_request"}});
    // Signed before this start: the replay guard would not know it.
    if (time < now - kSiteClockSkewSec || time > now + kSiteClockSkewSec || time < opened_at_)
        return Reply({{"status", "bad_clock"}, {"server_time", std::to_string(now)}});
    if (!CheckSignature(sig, site, SiteRequestMessage(ToHex(keys_.pub, 32), op, nick, linked_hex, new_hex, time, salt)))
        return Reply({{"status", "bad_signature"}});
    if (!FreshSignature(sig, now)) return Reply({{"status", "replay"}});

    const std::string norm = NormalizeNick(nick);
    Record r;
    const Found found = Find(norm, &r);
    if (found == Found::kError) return Reply({{"status", "storage_error"}});
    if (found == Found::kNo) return Reply({{"status", "unknown_nick"}});
    if (std::memcmp(r.pub, pub, 32) == 0) return Reply({{"status", "moved"}});
    // The nick changed hands after it was linked: the account has no say in it any more.
    if (std::memcmp(r.pub, linked, 32) != 0) {
        if (op == "site-recover")
            online::WriteLogf("identity: the website asked for \"%s\" with a key that is not its owner's\n",
                              r.display.c_str());
        return Reply({{"status", "not_linked_key"}});
    }
    const bool waiting = r.pending_until && std::memcmp(r.pending_pub, pub, 32) == 0;
    if (op == "site-status") {
        // Another key waits instead (its player had the recovery code), or the owner cancelled.
        if (!waiting) return Reply({{"status", r.pending_until ? "replaced" : "nothing_pending"}});
        return Reply({{"status", "pending"}, {"until", std::to_string(r.pending_until)}});
    }
    if (op == "site-cancel") {
        if (!waiting) return Reply({{"status", "nothing_pending"}});
        std::memset(r.pending_pub, 0, 32);
        r.pending_until = 0;
        if (!Put(norm, r, false)) return Reply({{"status", "storage_error"}});
        online::WriteLogf("identity: the website cancelled the transfer of \"%s\"\n", r.display.c_str());
        return Reply({{"status", "ok"}});
    }
    // Only the nick's own key can say that the website may move it: the website's word for the link is not enough.
    const Found allowed = SiteAllowed(norm, r);
    if (allowed == Found::kError) return Reply({{"status", "storage_error"}});
    if (allowed == Found::kNo) {
        online::WriteLogf("identity: the website asked for \"%s\", whose owner never allowed it\n", r.display.c_str());
        return Reply({{"status", "not_allowed"}});
    }
    const int64_t until = now + config_.site_hold_sec;
    // Asked again: the wait goes on, it does not start over.
    if (waiting && r.pending_until <= until)
        return Reply({{"status", "pending"}, {"until", std::to_string(r.pending_until)}});
    // The owner said no not long ago.
    int64_t blocked = 0;
    if (!SiteBlockedUntil(norm, now, &blocked)) return Reply({{"status", "storage_error"}});
    if (blocked) return Reply({{"status", "blocked"}, {"until", std::to_string(blocked)}});
    if (RateLimitReached(site_nick_rate_, norm, 86400, config_.site_recover_per_nick_per_day, now) ||
        RateLimitReached(site_day_rate_, "all", 86400, config_.site_recover_per_day, now)) {
        online::WriteLogf("identity: the website started too many transfers; \"%s\" refused\n", r.display.c_str());
        ++refused_["rate_site"];
        return Reply({{"status", "rate_limited"}});
    }
    std::memcpy(r.pending_pub, pub, 32);
    r.pending_until = until;
    if (!Put(norm, r, false)) return Reply({{"status", "storage_error"}});
    CountRate(site_nick_rate_, norm, 86400, now);
    CountRate(site_day_rate_, "all", 86400, now);
    online::WriteLogf("identity: transfer of \"%s\" to key %s asked by the website, pending until %lld\n",
                      r.display.c_str(), Fingerprint(pub).c_str(), static_cast<long long>(until));
    return Reply({{"status", "pending"}, {"until", std::to_string(until)}});
}

Registry::Stats Registry::GetStats() const {
    std::lock_guard<std::mutex> lk(mtx_);
    const int64_t now = NowUnix();
    Stats s;
    s.nicks = nick_count_;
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
        pending_cache_ = 0;
        if (store_) {
            online::SqliteStatement days;
            bool row = false;
            if (store_->db.Prepare(days, "SELECT (created - ?1) / 86400, COUNT(*) FROM nicks"
                                         " WHERE created >= ?1 AND created < ?1 + 14 * 86400 GROUP BY 1;") &&
                days.BindInt(1, per_day_[0].first))
                while (days.Step(&row) && row) per_day_[size_t(days.ColumnInt(0))].second = int(days.ColumnInt(1));
            int64_t pending = 0;
            if (store_->Count("SELECT COUNT(*) FROM nicks WHERE pending_until > 0 AND pending_until > ?;", &now,
                              &pending, nullptr))
                pending_cache_ = size_t(pending);
        }
    }
    s.created_per_day = per_day_;
    s.pending_transfers = pending_cache_;
    return s;
}

Registry::NickInfo Registry::Lookup(const std::string& nick) const {
    NickInfo out;
    if (!ValidNick(nick)) return out;
    std::lock_guard<std::mutex> lk(mtx_);
    Record r;
    if (Find(NormalizeNick(nick), &r) != Found::kYes) return out;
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
