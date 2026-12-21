#pragma once

// Pure logic for the relay load tool: room layout, rate pacing, sequence
// wrap, loss and latency accounting. It has no sockets and no relay code, so
// the host checks can exercise it without a relay.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace relay_load {

constexpr uint32_t kLoadMagic = 0x44414F4Cu;  // "LOAD" little-endian
constexpr uint8_t kLoadVersion = 1;

enum PacketKind : uint8_t {
  kSearch = 1,
  kSearchReply = 2,
  kBrowserSearch = 3,
  kBrowserReply = 4,
  kForm = 5,
  kUnicast = 6,
  kBroadcast = 7,
};

#pragma pack(push, 1)
struct PacketHeader {
  uint32_t magic;
  uint8_t version;
  uint8_t kind;
  uint16_t room_id;
  uint32_t sender_id;
  uint32_t dest_id;
  uint32_t epoch;
  uint32_t seq;
  uint64_t send_ns;
};
#pragma pack(pop)
static_assert(sizeof(PacketHeader) == 32, "load packet header layout");

// Room size counts the host: slot 0 is the host, slots 1..room_size-1 joiners.
// Peers are assigned to full consecutive rooms in registration order.
class RoomLayout {
 public:
  RoomLayout(int room_size = 0, int peers = 0) : room_size_(room_size), peers_(peers) {}

  int room_size() const { return room_size_; }
  int peers() const { return peers_; }
  int room_count() const { return room_size_ > 0 ? (peers_ + room_size_ - 1) / room_size_ : 0; }
  int room_of(int peer) const { return room_size_ > 0 ? peer / room_size_ : 0; }
  int slot_of(int peer) const { return room_size_ > 0 ? peer % room_size_ : 0; }
  bool is_host(int peer) const { return room_size_ > 0 && peer >= 0 && peer < peers_ && peer % room_size_ == 0; }
  int host_of(int room) const { return room * room_size_; }
  int member_of(int room, int slot) const { return room * room_size_ + slot; }
  int room_peers(int room) const {
    const int start = room * room_size_;
    if (start >= peers_) return 0;
    const int left = peers_ - start;
    return left < room_size_ ? left : room_size_;
  }
  bool same_room(int a, int b) const { return room_of(a) == room_of(b); }

 private:
  int room_size_ = 0;
  int peers_ = 0;
};

// Guard for a reported step: the relay must hold exactly the players this
// step set up, in exactly that many active rooms, and no packet may leak.
inline bool StepIsValid(int64_t relay_peers, int players, int64_t relay_active_rooms,
                        int rooms, uint64_t leak_packets) {
  return relay_peers == players && relay_active_rooms == rooms && leak_packets == 0;
}

// One period-based sender schedule. Advance(now) runs after a successful send;
// if the program fell far behind (for example because the host was busy), it
// skips whole periods and reports them instead of sending a burst.
class Pacer {
 public:
  Pacer() = default;
  Pacer(int64_t start_ns, int64_t period_ns) { Reset(start_ns, period_ns); }

  void Reset(int64_t start_ns, int64_t period_ns) {
    next_ns_ = start_ns;
    period_ns_ = period_ns > 0 ? period_ns : 0;
    skipped_ = 0;
  }
  bool Valid() const { return period_ns_ > 0; }
  bool Due(int64_t now_ns) const { return period_ns_ > 0 && now_ns >= next_ns_; }
  int64_t next_ns() const { return next_ns_; }
  int64_t period_ns() const { return period_ns_; }

  uint64_t Advance(int64_t now_ns, int64_t max_lag_ns) {
    if (period_ns_ <= 0) return 0;
    next_ns_ += period_ns_;
    if (now_ns - next_ns_ > max_lag_ns && max_lag_ns >= 0) {
      const int64_t missed = (now_ns - next_ns_) / period_ns_ + 1;
      next_ns_ += missed * period_ns_;
      skipped_ += static_cast<uint64_t>(missed);
      return static_cast<uint64_t>(missed);
    }
    return 0;
  }
  uint64_t skipped() const { return skipped_; }

 private:
  int64_t next_ns_ = 0;
  int64_t period_ns_ = 0;
  uint64_t skipped_ = 0;
};

enum class SeqStatus { kNew, kDuplicate, kStale };

// Tracks uint32 packet sequence numbers starting at start_seq and extending
// across the 32-bit wrap. It keeps a 1024-packet reorder window and maps every
// sequence number to a signed 64-bit offset from start_seq.
class SequenceDeduper {
 public:
  static constexpr uint32_t kWindow = 1024;
  static constexpr size_t kWords = (kWindow + 63) / 64;

  explicit SequenceDeduper(uint32_t start_seq = 0) { Reset(start_seq); }

  void Reset(uint32_t start_seq) {
    start_seq_ = start_seq;
    bits_.fill(0);
    have_ = false;
    high_ext_ = 0;
  }
  uint32_t start_seq() const { return start_seq_; }
  bool have() const { return have_; }
  int64_t highest_ext() const { return high_ext_; }
  static int64_t Extend(uint32_t start_seq, uint32_t seq) {
    return static_cast<int64_t>(static_cast<int32_t>(seq - start_seq));
  }

  SeqStatus Accept(uint32_t seq, int64_t* extended = nullptr) {
    const int64_t e = Extend(start_seq_, seq);
    if (extended) *extended = e;
    if (e < 0) return SeqStatus::kStale;
    if (!have_) {
      have_ = true;
      bits_.fill(0);
      high_ext_ = e;
      SetBit(e);
      return SeqStatus::kNew;
    }
    if (e > high_ext_) {
      const uint64_t advance = static_cast<uint64_t>(e - high_ext_);
      if (advance >= kWindow) {
        bits_.fill(0);
      } else {
        for (int64_t x = high_ext_ + 1; x <= e; ++x) ClearBit(x);
      }
      high_ext_ = e;
      SetBit(e);
      return SeqStatus::kNew;
    }
    if (static_cast<uint64_t>(high_ext_ - e) >= kWindow) return SeqStatus::kStale;
    if (TestBit(e)) return SeqStatus::kDuplicate;
    SetBit(e);
    return SeqStatus::kNew;
  }

 private:
  void SetBit(int64_t e) { bits_[static_cast<uint64_t>(e) % kWindow / 64] |= 1ull << (static_cast<uint64_t>(e) % 64); }
  void ClearBit(int64_t e) { bits_[static_cast<uint64_t>(e) % kWindow / 64] &= ~(1ull << (static_cast<uint64_t>(e) % 64)); }
  bool TestBit(int64_t e) const { return (bits_[static_cast<uint64_t>(e) % kWindow / 64] & (1ull << (static_cast<uint64_t>(e) % 64))) != 0; }

  uint32_t start_seq_ = 0;
  bool have_ = false;
  int64_t high_ext_ = 0;
  std::array<uint64_t, kWords> bits_{};
};

// 1 microsecond buckets up to 200 ms, plus one overflow bucket. The exact
// maximum is kept separately.
class LatencyHistogram {
 public:
  static constexpr uint64_t kBucketNs = 1000;       // 1 us
  static constexpr size_t kBuckets = 200000;        // 200 ms
  static constexpr size_t kOverflow = kBuckets;

  LatencyHistogram() : buckets_(kBuckets + 1, 0) {}

  void RecordNs(uint64_t latency_ns) {
    size_t idx = static_cast<size_t>(latency_ns / kBucketNs);
    if (idx > kBuckets) idx = kOverflow;
    ++buckets_[idx];
    ++count_;
    if (latency_ns > max_ns_) max_ns_ = latency_ns;
  }
  void Merge(const LatencyHistogram& other) {
    if (other.count_ == 0) return;
    for (size_t i = 0; i < buckets_.size(); ++i) buckets_[i] += other.buckets_[i];
    count_ += other.count_;
    if (other.max_ns_ > max_ns_) max_ns_ = other.max_ns_;
  }
  uint64_t count() const { return count_; }
  uint64_t max_ns() const { return max_ns_; }

  double QuantileMs(double q) const {
    if (count_ == 0) return 0.0;
    if (q < 0.0) q = 0.0;
    if (q > 1.0) q = 1.0;
    uint64_t target = static_cast<uint64_t>(std::ceil(q * static_cast<double>(count_)));
    if (target == 0) target = 1;
    uint64_t seen = 0;
    for (size_t i = 0; i < buckets_.size(); ++i) {
      seen += buckets_[i];
      if (seen >= target) {
        if (i == kOverflow) return static_cast<double>(kBuckets) * kBucketNs / 1e6;
        const double bucket_mid = (static_cast<double>(i) + 0.5) * kBucketNs / 1e6;
        return std::min(bucket_mid, static_cast<double>(max_ns_) / 1e6);
      }
    }
    return static_cast<double>(kBuckets) * kBucketNs / 1e6;
  }

 private:
  std::vector<uint64_t> buckets_;
  uint64_t count_ = 0;
  uint64_t max_ns_ = 0;
};

struct TrafficSummary {
  uint64_t expected = 0;
  uint64_t received_unique = 0;
  uint64_t duplicates = 0;
  uint64_t stale = 0;
  uint64_t loss = 0;
  double loss_pct = 0.0;
  uint64_t latency_samples = 0;
  double p50_ms = 0.0;
  double p99_ms = 0.0;
  double max_ms = 0.0;
};

// End-to-end accounting for delivered copies. AddExpected is the number of
// copies the sender should receive: one per unicast, room_size-1 per in-room
// broadcast. A stream key identifies (sender, unicast/broadcast) at one
// receiver; each stream's own sequence starts at start_seq.
class TrafficAccount {
 public:
  TrafficAccount() = default;
  explicit TrafficAccount(uint32_t start_seq) { Reset(start_seq); }

  void Reset(uint32_t start_seq) {
    start_seq_ = start_seq;
    streams_.clear();
    hist_ = LatencyHistogram();
    expected_ = 0;
    received_unique_ = 0;
    duplicates_ = 0;
    stale_ = 0;
  }
  void AddExpected(uint64_t copies) { expected_ += copies; }

  SeqStatus OnReceive(uint64_t stream_key, uint32_t seq, uint64_t send_ns, uint64_t recv_ns) {
    auto [it, inserted] = streams_.try_emplace(stream_key, start_seq_);
    (void)inserted;
    const SeqStatus status = it->second.Accept(seq);
    if (status == SeqStatus::kNew) {
      ++received_unique_;
      const uint64_t latency = recv_ns >= send_ns ? recv_ns - send_ns : 0;
      hist_.RecordNs(latency);
    } else if (status == SeqStatus::kDuplicate) {
      ++duplicates_;
    } else {
      ++stale_;
    }
    return status;
  }

  // Combines summaries from other receiver accounts. Does not merge stream
  // state, so call it only on an account used for reporting from then on.
  void AddSummaryOf(const TrafficAccount& other) {
    expected_ += other.expected_;
    received_unique_ += other.received_unique_;
    duplicates_ += other.duplicates_;
    stale_ += other.stale_;
    hist_.Merge(other.hist_);
  }

  uint64_t expected() const { return expected_; }
  uint64_t received_unique() const { return received_unique_; }
  TrafficSummary Summary() const {
    TrafficSummary out;
    out.expected = expected_;
    out.received_unique = received_unique_;
    out.duplicates = duplicates_;
    out.stale = stale_;
    out.loss = expected_ > received_unique_ ? expected_ - received_unique_ : 0;
    out.loss_pct = expected_ ? 100.0 * static_cast<double>(out.loss) / static_cast<double>(expected_) : 0.0;
    out.latency_samples = hist_.count();
    out.p50_ms = hist_.QuantileMs(0.50);
    out.p99_ms = hist_.QuantileMs(0.99);
    out.max_ms = static_cast<double>(hist_.max_ns()) / 1e6;
    return out;
  }

 private:
  uint32_t start_seq_ = 0;
  std::unordered_map<uint64_t, SequenceDeduper> streams_;
  LatencyHistogram hist_;
  uint64_t expected_ = 0;
  uint64_t received_unique_ = 0;
  uint64_t duplicates_ = 0;
  uint64_t stale_ = 0;
};

}  // namespace relay_load
