#include "decal_server.h"

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace larecomp::decals::net {

using online::SqliteStatement;

namespace {
constexpr int64_t kDay = 24 * 3600;
// "Used" is for choosing what goes: an hour is close enough, and saves the writes.
constexpr int64_t kUsedStep = 3600;

std::string Short(const Hash& hash) { return ToHex(hash).substr(0, 12); }
std::string Short(const Fingerprint& car) { return ToHex(car).substr(0, 12); }

std::vector<uint8_t> PackSheet(const Sheet& sheet) {
    std::vector<uint8_t> out;
    detail::PutSheet(out, 0, sheet);
    return out;
}
// For a line of JSON and of the log.
std::string PlainName(const std::string& name) {
    std::string out;
    for (const char c : name)
        if (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') out.push_back(c);
    return out;
}
}  // namespace

int64_t Store::Now() const { return clock_ ? clock_() : int64_t(std::time(nullptr)); }

bool Store::Open(std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    if (!db_.Open(file_, true, error, true)) return false;
    if (!db_.Exec("CREATE TABLE IF NOT EXISTS pictures(hash BLOB PRIMARY KEY, packed BLOB NOT NULL,"
                  " size INTEGER NOT NULL, owner INTEGER NOT NULL, created INTEGER NOT NULL,"
                  " used INTEGER NOT NULL);"
                  "CREATE INDEX IF NOT EXISTS pictures_used ON pictures(used);"
                  "CREATE INDEX IF NOT EXISTS pictures_owner ON pictures(owner, created);"
                  "CREATE TABLE IF NOT EXISTS sheets(car BLOB PRIMARY KEY, owner INTEGER NOT NULL,"
                  " flags INTEGER NOT NULL, entries BLOB NOT NULL, used INTEGER NOT NULL);"
                  "CREATE INDEX IF NOT EXISTS sheets_used ON sheets(used);"
                  "CREATE TABLE IF NOT EXISTS blocked(hash BLOB PRIMARY KEY, created INTEGER NOT NULL);"
                  "CREATE TABLE IF NOT EXISTS reports(hash BLOB NOT NULL, owner INTEGER NOT NULL,"
                  " created INTEGER NOT NULL, PRIMARY KEY(hash, owner));"
                  "CREATE TABLE IF NOT EXISTS players(owner BLOB PRIMARY KEY, name TEXT NOT NULL);"
                  "CREATE TABLE IF NOT EXISTS no_uploads(owner BLOB PRIMARY KEY, until INTEGER NOT NULL);",
                  error))
        return false;
    bytes_ = uint64_t(Number("SELECT COALESCE(SUM(size), 0) FROM pictures;"));
    return true;
}

bool Store::SaveNow() {
    std::lock_guard<std::mutex> lock(mutex_);
    return db_.Flush();
}

int64_t Store::Number(const char* sql) {
    SqliteStatement s;
    bool ok = true;
    return s.Prepare(db_, sql) && s.Step(&ok) && ok ? s.ColumnInt(0) : 0;
}

bool Store::Any(const char* sql, const void* blob, size_t size) {
    SqliteStatement s;
    bool ok = true;
    return s.Prepare(db_, sql) && s.BindBlob(1, blob, size) && s.Step(&ok) && ok;
}

void Store::Used(const char* sql, const void* blob, size_t size, int64_t used) {
    const int64_t now = Now();
    if (used + kUsedStep > now) return;
    SqliteStatement s;
    if (s.Prepare(db_, sql) && s.BindBlob(1, blob, size) && s.BindInt(2, now)) s.StepDone();
}

bool Store::MakeRoom(uint64_t bytes) {
    while (bytes_ + bytes > limits_.max_bytes) {
        std::vector<uint8_t> hash;
        int64_t size = 0;
        {
            SqliteStatement s;
            bool ok = true;
            if (!s.Prepare(db_, "SELECT hash, size FROM pictures ORDER BY used LIMIT 1;") ||
                !s.Step(&ok) || !ok)
                return false;
            hash = s.ColumnBlob(0);
            size = s.ColumnInt(1);
        }
        SqliteStatement s;
        if (!s.Prepare(db_, "DELETE FROM pictures WHERE hash = ?;") ||
            !s.BindBlob(1, hash.data(), hash.size()) || !s.StepDone())
            return false;
        bytes_ -= std::min<uint64_t>(bytes_, uint64_t(size));
    }
    return true;
}

Reply Store::Handle(const Request& q, uint64_t owner, const std::string& address, std::string* line) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string unused;
    if (!line) line = &unused;
    switch (q.op) {
        case Op::kPublish: return Publish(q, owner, line);
        case Op::kPut: return Put(q, owner, address, line);
        case Op::kSheet: return ReadSheet(q, line);
        case Op::kGet: return Get(q, line);
        case Op::kReport: return Report(q, owner, line);
        case Op::kBlocked: return Blocked(q, line);
    }
    return {};
}

bool Store::IsBlocked(const Hash& hash) {
    return Any("SELECT 1 FROM blocked WHERE hash = ?;", hash.data(), hash.size());
}

int64_t Store::NoUploadsUntil(uint64_t owner) {
    SqliteStatement s;
    bool ok = true;
    if (!s.Prepare(db_, "SELECT until FROM no_uploads WHERE owner = ?;") || !s.BindU64(1, owner) ||
        !s.Step(&ok) || !ok)
        return 0;
    const int64_t until = s.ColumnInt(0);
    return until == kForever || until > Now() ? until : 0;
}

void Store::Remember(uint64_t owner, const std::string& name) {
    const std::string plain = PlainName(name);
    if (plain.empty()) return;
    SqliteStatement s;
    if (s.Prepare(db_, "INSERT INTO players(owner, name) VALUES(?1, ?2)"
                       " ON CONFLICT(owner) DO UPDATE SET name = ?2 WHERE name <> ?2;") &&
        s.BindU64(1, owner) && s.BindText(2, plain))
        s.StepDone();
}

Reply Store::Publish(const Request& q, uint64_t owner, std::string* line) {
    Reply a;
    *line = "publish " + Short(q.car) + ", " + std::to_string(q.sheet.size()) + " pictures: ";
    if (!SheetValid(q.sheet)) {
        *line += "bad sheet";
        return a;
    }
    if (NoUploadsUntil(owner)) {
        *line += "player may not upload";
        a.status = Status::kRefused;
        return a;
    }
    for (const SheetEntry& e : q.sheet)
        if (IsBlocked(e.hash)) {
            *line += "blocked picture " + Short(e.hash);
            a.status = Status::kRefused;
            return a;
        }
    for (const SheetEntry& e : q.sheet) {
        SqliteStatement s;
        bool ok = true;
        if (s.Prepare(db_, "SELECT used FROM pictures WHERE hash = ?;") &&
            s.BindBlob(1, e.hash.data(), e.hash.size()) && s.Step(&ok) && ok) {
            const int64_t used = s.ColumnInt(0);
            s.Finalize();
            Used("UPDATE pictures SET used = ?2 WHERE hash = ?1;", e.hash.data(), e.hash.size(), used);
        } else {
            a.missing.push_back(e.hash);
        }
    }
    if (!a.missing.empty()) {
        a.status = Status::kMissing;
        *line += std::to_string(a.missing.size()) + " missing";
        return a;
    }
    const std::vector<uint8_t> entries = PackSheet(q.sheet);
    // Whoever said it first keeps it: another player cannot put other pictures on that car.
    SqliteStatement s;
    if (!s.Prepare(db_, "INSERT INTO sheets(car, owner, flags, entries, used) VALUES(?1, ?2, ?3, ?4, ?5)"
                        " ON CONFLICT(car) DO UPDATE SET flags = ?3, entries = ?4, used = ?5"
                        " WHERE owner = ?2;") ||
        !s.BindBlob(1, q.car.data(), q.car.size()) || !s.BindU64(2, owner) ||
        !s.BindInt(3, q.flags & kSheetNoSaving) || !s.BindBlob(4, entries.data(), entries.size()) ||
        !s.BindInt(5, Now()) || !s.StepDone()) {
        *line += "cannot be stored";
        a.status = Status::kBusy;
        return a;
    }
    if (const int64_t n = Number("SELECT COUNT(*) FROM sheets;"); uint64_t(n) > limits_.max_sheets)
        db_.Exec("DELETE FROM sheets WHERE car IN (SELECT car FROM sheets ORDER BY used LIMIT 100);");
    Remember(owner, q.name);
    a.status = Status::kOk;
    *line += "ok";
    return a;
}

Reply Store::Put(const Request& q, uint64_t owner, const std::string& address, std::string* line) {
    Reply a;
    *line = "put " + Short(q.hash) + ", " + std::to_string(q.packed.size()) + " bytes: ";
    std::vector<uint8_t> picture;
    if (!UnpackBlocks(q.packed.data(), q.packed.size(), kPictureBytes, picture) ||
        HashBytes(picture.data(), picture.size()) != q.hash) {
        *line += "not a picture";
        return a;
    }
    if (NoUploadsUntil(owner)) {
        *line += "player may not upload";
        a.status = Status::kRefused;
        return a;
    }
    if (IsBlocked(q.hash)) {
        *line += "blocked";
        a.status = Status::kRefused;
        return a;
    }
    if (Any("SELECT 1 FROM pictures WHERE hash = ?;", q.hash.data(), q.hash.size())) {
        *line += "known";
        a.status = Status::kOk;
        return a;
    }
    const int64_t now = Now();
    if (now / kDay != day_) {
        day_ = now / kDay;
        by_address_.clear();
    }
    uint32_t today = 0;
    {
        SqliteStatement s;
        bool ok = true;
        if (s.Prepare(db_, "SELECT COUNT(*) FROM pictures WHERE owner = ?1 AND created > ?2;") &&
            s.BindU64(1, owner) && s.BindInt(2, now - kDay) && s.Step(&ok) && ok)
            today = uint32_t(s.ColumnInt(0));
    }
    uint32_t& from = by_address_[address];
    a.status = Status::kBusy;
    if (today >= limits_.pictures_per_owner_day || from >= limits_.pictures_per_address_day) {
        *line += "day's share used";
        return a;
    }
    // Packed again: what is kept is ours, not whatever longer spelling came in.
    const std::vector<uint8_t> packed = PackBlocks(picture.data(), picture.size());
    SqliteStatement s;
    if (!MakeRoom(packed.size()) ||
        !s.Prepare(db_, "INSERT INTO pictures(hash, packed, size, owner, created, used)"
                        " VALUES(?1, ?2, ?3, ?4, ?5, ?5);") ||
        !s.BindBlob(1, q.hash.data(), q.hash.size()) || !s.BindBlob(2, packed.data(), packed.size()) ||
        !s.BindInt(3, int64_t(packed.size())) || !s.BindU64(4, owner) || !s.BindInt(5, now) ||
        !s.StepDone()) {
        *line += "cannot be stored";
        return a;
    }
    bytes_ += packed.size();
    ++from;
    Remember(owner, q.name);
    a.status = Status::kOk;
    *line += "ok";
    return a;
}

Reply Store::ReadSheet(const Request& q, std::string* line) {
    Reply a;
    a.status = Status::kNotFound;
    *line = "sheet " + Short(q.car) + ": ";
    SqliteStatement s;
    bool ok = true;
    if (!s.Prepare(db_, "SELECT flags, entries, used FROM sheets WHERE car = ?;") ||
        !s.BindBlob(1, q.car.data(), q.car.size()) || !s.Step(&ok) || !ok) {
        *line += "none";
        return a;
    }
    const std::vector<uint8_t> entries = s.ColumnBlob(1);
    detail::Reader r{entries};
    if (!detail::GetSheet(r, a.flags, a.sheet) || !r.Done()) {
        *line += "damaged";
        return a;
    }
    a.flags = uint8_t(s.ColumnInt(0));
    const int64_t used = s.ColumnInt(2);
    s.Finalize();
    Used("UPDATE sheets SET used = ?2 WHERE car = ?1;", q.car.data(), q.car.size(), used);
    std::erase_if(a.sheet, [&](const SheetEntry& e) { return IsBlocked(e.hash); });
    if (a.sheet.empty()) {  // it had nothing else
        *line += "blocked";
        a.status = Status::kRefused;
        return a;
    }
    a.status = Status::kOk;
    *line += "ok";
    return a;
}

Reply Store::Get(const Request& q, std::string* line) {
    Reply a;
    a.status = Status::kNotFound;
    *line = "get " + Short(q.hash) + ": ";
    if (IsBlocked(q.hash)) {
        *line += "blocked";
        a.status = Status::kRefused;
        return a;
    }
    SqliteStatement s;
    bool ok = true;
    if (!s.Prepare(db_, "SELECT packed, used FROM pictures WHERE hash = ?;") ||
        !s.BindBlob(1, q.hash.data(), q.hash.size()) || !s.Step(&ok) || !ok) {
        *line += "none";
        return a;
    }
    a.packed = s.ColumnBlob(0);
    const int64_t used = s.ColumnInt(1);
    s.Finalize();
    Used("UPDATE pictures SET used = ?2 WHERE hash = ?1;", q.hash.data(), q.hash.size(), used);
    a.status = Status::kOk;
    *line += "ok";
    return a;
}

Reply Store::Blocked(const Request& q, std::string* line) {
    Reply a;
    a.status = Status::kOk;
    for (const Hash& hash : q.hashes)
        if (IsBlocked(hash)) a.blocked.push_back(hash);
    *line = "blocked: " + std::to_string(a.blocked.size()) + " of " + std::to_string(q.hashes.size());
    return a;
}

Reply Store::Report(const Request& q, uint64_t owner, std::string* line) {
    Reply a;
    a.status = Status::kNotFound;
    *line = "report " + Short(q.hash) + ": ";
    if (!Any("SELECT 1 FROM pictures WHERE hash = ?;", q.hash.data(), q.hash.size())) {
        *line += "none";
        return a;
    }
    SqliteStatement s;
    if (s.Prepare(db_, "INSERT OR IGNORE INTO reports(hash, owner, created) VALUES(?1, ?2, ?3);") &&
        s.BindBlob(1, q.hash.data(), q.hash.size()) && s.BindU64(2, owner) && s.BindInt(3, Now()) &&
        s.StepDone()) {
        a.status = Status::kOk;
        *line += "ok";
    }
    return a;
}

bool Store::AdminBlock(const Hash& hash, std::string* detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    SqliteStatement s, d, r;
    if (!s.Prepare(db_, "INSERT OR IGNORE INTO blocked(hash, created) VALUES(?1, ?2);") ||
        !s.BindBlob(1, hash.data(), hash.size()) || !s.BindInt(2, Now()) || !s.StepDone() ||
        !d.Prepare(db_, "DELETE FROM pictures WHERE hash = ?;") ||
        !d.BindBlob(1, hash.data(), hash.size()) || !d.StepDone() ||
        !r.Prepare(db_, "DELETE FROM reports WHERE hash = ?;") ||
        !r.BindBlob(1, hash.data(), hash.size()) || !r.StepDone()) {
        *detail = "the decal cannot be blocked: " + db_.LastError();
        return false;
    }
    bytes_ = uint64_t(Number("SELECT COALESCE(SUM(size), 0) FROM pictures;"));
    *detail = "decal " + ToHex(hash) + " blocked";
    return true;
}

bool Store::AdminUnblock(const Hash& hash, std::string* detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!Any("SELECT 1 FROM blocked WHERE hash = ?;", hash.data(), hash.size())) {
        *detail = "blocked decal not found";
        return false;
    }
    SqliteStatement s;
    if (!s.Prepare(db_, "DELETE FROM blocked WHERE hash = ?;") ||
        !s.BindBlob(1, hash.data(), hash.size()) || !s.StepDone()) {
        *detail = "the decal cannot be unblocked: " + db_.LastError();
        return false;
    }
    *detail = "decal " + ToHex(hash) + " unblocked";
    return true;
}

bool Store::AdminUploads(uint64_t owner, int64_t until, std::string* detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    char who[24];
    std::snprintf(who, sizeof(who), "%016llx", (unsigned long long)(owner));
    SqliteStatement s;
    const bool ok = until ? s.Prepare(db_, "INSERT INTO no_uploads(owner, until) VALUES(?1, ?2)"
                                           " ON CONFLICT(owner) DO UPDATE SET until = ?2;") &&
                                s.BindU64(1, owner) && s.BindInt(2, until) && s.StepDone()
                          : s.Prepare(db_, "DELETE FROM no_uploads WHERE owner = ?;") &&
                                s.BindU64(1, owner) && s.StepDone();
    if (!ok) {
        *detail = "the player's uploads cannot be changed: " + db_.LastError();
        return false;
    }
    *detail = std::string("player ") + who +
              (!until             ? " may upload decals"
               : until == kForever ? " may never upload decals"
                                   : " may not upload decals until " + std::to_string(until));
    return true;
}

std::string Store::AdminReports(size_t limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string json = "[";
    SqliteStatement s;
    bool ok = true;
    if (s.Prepare(db_, "SELECT r.hash, COUNT(*), p.owner, MAX(r.created), COALESCE(n.name, '')"
                       " FROM reports r JOIN pictures p ON p.hash = r.hash"
                       " LEFT JOIN players n ON n.owner = p.owner"
                       " GROUP BY r.hash ORDER BY MAX(r.created) DESC, r.hash LIMIT ?;") &&
        s.BindInt(1, int64_t(limit))) {
        while (s.Step(&ok) && ok) {
            const std::vector<uint8_t> blob = s.ColumnBlob(0);
            Hash hash{};
            if (blob.size() != hash.size()) continue;
            std::copy(blob.begin(), blob.end(), hash.begin());
            char owner[24];
            std::snprintf(owner, sizeof(owner), "%016llx", (unsigned long long)(s.ColumnU64(2)));
            if (json.size() > 1) json += ",";
            json += "{\"decal\":\"" + ToHex(hash) + "\",\"reports\":" + std::to_string(s.ColumnInt(1)) +
                    ",\"owner\":\"" + owner + "\",\"last\":" + std::to_string(s.ColumnInt(3)) + ",\"name\":\"" +
                    PlainName(s.ColumnText(4)) + "\",\"no_uploads\":" +
                    std::to_string(NoUploadsUntil(s.ColumnU64(2))) + "}";
        }
    }
    return json + "]";
}

bool Store::AdminPicture(const Hash& hash, std::vector<uint8_t>& picture) {
    std::lock_guard<std::mutex> lock(mutex_);
    SqliteStatement s;
    bool ok = true;
    if (!s.Prepare(db_, "SELECT packed FROM pictures WHERE hash = ?;") ||
        !s.BindBlob(1, hash.data(), hash.size()) || !s.Step(&ok) || !ok)
        return false;
    const std::vector<uint8_t> packed = s.ColumnBlob(0);
    return UnpackBlocks(packed.data(), packed.size(), kPictureBytes, picture);
}

Store::Usage Store::usage() {
    std::lock_guard<std::mutex> lock(mutex_);
    Usage u;
    u.bytes = bytes_;
    u.pictures = uint64_t(Number("SELECT COUNT(*) FROM pictures;"));
    u.sheets = uint64_t(Number("SELECT COUNT(*) FROM sheets;"));
    u.blocked = uint64_t(Number("SELECT COUNT(*) FROM blocked;"));
    u.reported = uint64_t(Number("SELECT COUNT(DISTINCT hash) FROM reports;"));
    return u;
}

std::string Store::Summary() {
    const Usage u = usage();
    return std::to_string(u.pictures) + " decals (" + std::to_string(u.bytes >> 20) + " MB), " +
           std::to_string(u.sheets) + " cars, " + std::to_string(u.reported) + " reported, " +
           std::to_string(u.blocked) + " blocked";
}

}  // namespace larecomp::decals::net
