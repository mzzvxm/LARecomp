#pragma once
// The server's side of decals: pictures by hash and which car wears them, in SQLite.
// A picture is a fixed number of BC3 blocks, so there is nothing in it to parse; the
// server unpacks it, counts it and hashes it. Used from any thread.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../online/sqlite_store.h"
#include "decal_protocol.h"

namespace larecomp::decals::net {

class Store {
 public:
    struct Limits {
        uint64_t max_bytes = 1ull << 30;       // of packed pictures; the ones unused for longest go
        uint64_t max_sheets = 100000;
        uint32_t pictures_per_owner_day = 60;
        uint32_t pictures_per_address_day = 600;  // carrier NAT: many players
    };
    struct Usage {
        uint64_t pictures = 0, bytes = 0, sheets = 0, blocked = 0, reported = 0;
    };

    explicit Store(std::filesystem::path file) : file_(std::move(file)) {}
    void SetLimits(const Limits& limits) { limits_ = limits; }
    void SetClock(std::function<int64_t()> clock) { clock_ = std::move(clock); }  // unix seconds

    bool Open(std::string* error);
    bool SaveNow();

    // `owner` is made from the request's token, `address` from the connection.
    Reply Handle(const Request& q, uint64_t owner, const std::string& address, std::string* line);

    bool AdminBlock(const Hash& hash, std::string* detail);
    bool AdminUnblock(const Hash& hash, std::string* detail);
    static constexpr int64_t kForever = -1;
    // No uploads from this player until then (unix seconds); 0 lets them upload again.
    bool AdminUploads(uint64_t owner, int64_t until, std::string* detail);
    std::string AdminReports(size_t limit);  // JSON, the last reported first
    bool AdminPicture(const Hash& hash, std::vector<uint8_t>& picture);  // kPictureBytes of BC3

    Usage usage();
    std::string Summary();

 private:
    Reply Publish(const Request& q, uint64_t owner, std::string* line);
    Reply Put(const Request& q, uint64_t owner, const std::string& address, std::string* line);
    Reply ReadSheet(const Request& q, std::string* line);
    Reply Get(const Request& q, std::string* line);
    Reply Blocked(const Request& q, std::string* line);
    Reply Report(const Request& q, uint64_t owner, std::string* line);

    bool IsBlocked(const Hash& hash);
    int64_t NoUploadsUntil(uint64_t owner);  // 0: may upload
    void Remember(uint64_t owner, const std::string& name);
    bool Any(const char* sql, const void* blob, size_t size);
    int64_t Number(const char* sql);
    void Used(const char* sql, const void* blob, size_t size, int64_t used);
    bool MakeRoom(uint64_t bytes);
    int64_t Now() const;

    const std::filesystem::path file_;
    Limits limits_;
    std::function<int64_t()> clock_;
    std::mutex mutex_;
    online::SqliteDb db_;
    uint64_t bytes_ = 0;
    int64_t day_ = 0;
    std::map<std::string, uint32_t> by_address_;  // pictures of the day
};

}  // namespace larecomp::decals::net
