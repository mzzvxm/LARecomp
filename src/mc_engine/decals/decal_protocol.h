#pragma once
// What the game and the server say to each other about decals: POST kHttpPath with one
// request, one reply. Little-endian. No SDK, no sockets, no files.
//
//   publish  "the car with this fingerprint wears these pictures"; the reply names the
//            ones the server does not have, and the sheet is only kept once it has all
//   put      one picture, packed (decal_format.h); the server unpacks and hashes it
//   sheet    fingerprint -> what the car wears
//   get      hash -> packed picture
//   report   a player says a picture should not be there
//   blocked  of these pictures, the ones that were blocked: they go from the cars at once

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "decal_format.h"

namespace larecomp::decals::net {

inline constexpr const char* kHttpPath = "/decals/v1";

enum class Op : uint8_t { kPublish = 1, kPut = 2, kSheet = 3, kGet = 4, kReport = 5, kBlocked = 6 };
enum class Status : uint8_t {
    kOk = 0,
    kMissing = 1,   // publish: send the pictures named, then publish again
    kNotFound = 2,
    kRefused = 3,   // blocked picture, player who may not upload: asking again changes nothing
    kBusy = 4,      // too many requests, or the day's share is used: later
    kBad = 5,
};
inline constexpr uint8_t kSheetNoSaving = 1;  // the author asks not to have it copied
inline constexpr size_t kMaxName = 15;
inline constexpr size_t kMaxAsked = kOnlineCount;

using Token = std::array<uint8_t, 16>;

struct Request {
    Op op = Op::kSheet;
    Token token{};
    Fingerprint car{};
    uint8_t flags = 0;
    Sheet sheet;
    Hash hash{};
    std::vector<uint8_t> packed;
    std::string name;          // publish, put: the player's, for whoever looks at a report
    std::vector<Hash> hashes;  // blocked
};

struct Reply {
    Status status = Status::kBad;
    uint8_t flags = 0;
    Sheet sheet;                 // sheet
    std::vector<Hash> missing;   // publish
    std::vector<uint8_t> packed; // get
    std::vector<Hash> blocked;   // blocked
};

inline constexpr size_t kMaxBodyBytes = 128 + MaxPackedBytes(kPictureBytes);

namespace detail {
inline constexpr uint8_t kMagic[4] = {'L', 'D', 'C', '1'};

struct Reader {
    const std::vector<uint8_t>& in;
    size_t at = 0;
    bool ok = true;
    void Raw(void* to, size_t n) {
        if (!ok || in.size() - at < n) {
            ok = false;
            return;
        }
        std::memcpy(to, in.data() + at, n);
        at += n;
    }
    uint8_t U8() {
        uint8_t v = 0;
        Raw(&v, 1);
        return v;
    }
    bool Magic() {
        uint8_t m[4] = {};
        Raw(m, 4);
        return ok && std::memcmp(m, kMagic, 4) == 0;
    }
    std::vector<uint8_t> Rest() {
        std::vector<uint8_t> out(in.begin() + at, in.end());
        at = in.size();
        return out;
    }
    bool Done() const { return ok && at == in.size(); }
};

template <class T>
void Put(std::vector<uint8_t>& out, const T& bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}
inline void PutName(std::vector<uint8_t>& out, const std::string& name) {
    const size_t n = name.size() < kMaxName ? name.size() : kMaxName;
    out.push_back(uint8_t(n));
    out.insert(out.end(), name.begin(), name.begin() + n);
}
inline bool GetName(Reader& r, std::string& name) {
    const uint8_t n = r.U8();
    if (!r.ok || n > kMaxName) return false;
    name.resize(n);
    r.Raw(name.data(), n);
    return r.ok;
}
inline void PutHashes(std::vector<uint8_t>& out, const std::vector<Hash>& hashes) {
    out.push_back(uint8_t(hashes.size()));
    out.push_back(uint8_t(hashes.size() >> 8));
    for (const Hash& h : hashes) Put(out, h);
}
inline bool GetHashes(Reader& r, std::vector<Hash>& hashes) {
    const uint8_t lo = r.U8(), hi = r.U8();
    const size_t n = size_t(lo | (hi << 8));
    if (!r.ok || n > kMaxAsked) return false;
    hashes.resize(n);
    for (Hash& h : hashes) r.Raw(h.data(), h.size());
    return r.ok;
}
inline void PutSheet(std::vector<uint8_t>& out, uint8_t flags, const Sheet& sheet) {
    out.push_back(flags);
    out.push_back(uint8_t(sheet.size()));
    for (const SheetEntry& e : sheet) {
        out.push_back(uint8_t(e.wire));
        out.push_back(uint8_t(e.wire >> 8));
        Put(out, e.hash);
    }
}
inline bool GetSheet(Reader& r, uint8_t& flags, Sheet& sheet) {
    flags = r.U8();
    const uint8_t n = r.U8();
    if (!r.ok || n > kMaxPerCar) return false;
    sheet.resize(n);
    for (SheetEntry& e : sheet) {
        const uint8_t lo = r.U8(), hi = r.U8();
        e.wire = uint16_t(lo | (hi << 8));
        r.Raw(e.hash.data(), e.hash.size());
    }
    return r.ok && SheetValid(sheet);
}
}  // namespace detail

inline std::vector<uint8_t> Encode(const Request& q) {
    std::vector<uint8_t> out(detail::kMagic, detail::kMagic + 4);
    out.push_back(uint8_t(q.op));
    detail::Put(out, q.token);
    switch (q.op) {
        case Op::kPublish:
            detail::PutName(out, q.name);
            detail::Put(out, q.car);
            detail::PutSheet(out, q.flags, q.sheet);
            break;
        case Op::kSheet: detail::Put(out, q.car); break;
        case Op::kPut:
            detail::PutName(out, q.name);
            detail::Put(out, q.hash);
            detail::Put(out, q.packed);
            break;
        case Op::kGet:
        case Op::kReport: detail::Put(out, q.hash); break;
        case Op::kBlocked: detail::PutHashes(out, q.hashes); break;
    }
    return out;
}

inline bool Decode(const std::vector<uint8_t>& in, Request& q) {
    detail::Reader r{in};
    if (!r.Magic()) return false;
    q.op = Op(r.U8());
    r.Raw(q.token.data(), q.token.size());
    switch (q.op) {
        case Op::kPublish:
            if (!detail::GetName(r, q.name)) return false;
            r.Raw(q.car.data(), q.car.size());
            if (!detail::GetSheet(r, q.flags, q.sheet)) return false;
            break;
        case Op::kSheet: r.Raw(q.car.data(), q.car.size()); break;
        case Op::kPut:
            if (!detail::GetName(r, q.name)) return false;
            r.Raw(q.hash.data(), q.hash.size());
            if (r.ok) q.packed = r.Rest();
            break;
        case Op::kGet:
        case Op::kReport: r.Raw(q.hash.data(), q.hash.size()); break;
        case Op::kBlocked:
            if (!detail::GetHashes(r, q.hashes)) return false;
            break;
        default: return false;
    }
    return r.Done();
}

inline std::vector<uint8_t> Encode(Op op, const Reply& a) {
    std::vector<uint8_t> out(detail::kMagic, detail::kMagic + 4);
    out.push_back(uint8_t(a.status));
    if (op == Op::kPublish && a.status == Status::kMissing) {
        out.push_back(uint8_t(a.missing.size()));
        for (const Hash& h : a.missing) detail::Put(out, h);
    }
    if (op == Op::kSheet && a.status == Status::kOk) detail::PutSheet(out, a.flags, a.sheet);
    if (op == Op::kGet && a.status == Status::kOk) detail::Put(out, a.packed);
    if (op == Op::kBlocked && a.status == Status::kOk) detail::PutHashes(out, a.blocked);
    return out;
}

inline bool Decode(Op op, const std::vector<uint8_t>& in, Reply& a) {
    detail::Reader r{in};
    if (!r.Magic()) return false;
    const uint8_t status = r.U8();
    if (!r.ok || status > uint8_t(Status::kBad)) return false;
    a.status = Status(status);
    if (op == Op::kPublish && a.status == Status::kMissing) {
        const uint8_t n = r.U8();
        if (!r.ok || n > kMaxPerCar) return false;
        a.missing.resize(n);
        for (Hash& h : a.missing) r.Raw(h.data(), h.size());
    }
    if (op == Op::kSheet && a.status == Status::kOk && !detail::GetSheet(r, a.flags, a.sheet)) return false;
    if (op == Op::kGet && a.status == Status::kOk) a.packed = r.Rest();
    if (op == Op::kBlocked && a.status == Status::kOk && !detail::GetHashes(r, a.blocked)) return false;
    return r.Done();
}

}  // namespace larecomp::decals::net
