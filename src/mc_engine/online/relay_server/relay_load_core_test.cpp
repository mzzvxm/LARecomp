// Unit checks for the relay load tool's own logic, without a relay or sockets.

#include "relay_load_core.h"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

namespace {

using namespace relay_load;

int g_failures = 0;

void Check(bool ok, const char* name) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", name);
    ++g_failures;
  }
}

bool Near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }

void TestRoomAssignment() {
  const RoomLayout layout(8, 24);
  Check(layout.room_count() == 3, "8-player rooms: 24 peers make 3 rooms");
  Check(layout.is_host(0) && layout.is_host(8) && layout.is_host(16), "room hosts are the first peer in each room");
  Check(!layout.is_host(1) && !layout.is_host(7) && !layout.is_host(23), "joiners are not hosts");
  Check(layout.room_of(0) == 0 && layout.room_of(7) == 0 && layout.room_of(8) == 1 &&
            layout.room_of(23) == 2,
        "peer to room assignment covers room boundaries");
  Check(layout.slot_of(8) == 0 && layout.slot_of(9) == 1 && layout.slot_of(15) == 7,
        "slots reset at each room boundary");
  Check(layout.same_room(1, 7) && !layout.same_room(7, 8) && !layout.same_room(8, 16),
        "same_room separates rooms");
  Check(layout.room_peers(0) == 8 && layout.room_peers(2) == 8 && layout.room_peers(3) == 0,
        "room_peers counts the host and handles the end");
  Check(layout.host_of(1) == 8 && layout.member_of(1, 7) == 15, "host and member lookup");

  const RoomLayout sixteen(16, 32);
  Check(sixteen.room_count() == 2 && sixteen.is_host(16) && !sixteen.is_host(31),
        "16-player rooms: host plus 15 joiners");
  int hosts = 0;
  for (int p = 0; p < 32; ++p) hosts += sixteen.is_host(p) ? 1 : 0;
  Check(hosts == 2, "one host per room");
  Check(StepIsValid(16, 16, 2, 2, 0), "step validity accepts matching peers and rooms");
  Check(!StepIsValid(17, 16, 2, 2, 0), "step validity rejects extra relay peers");
  Check(!StepIsValid(16, 16, 3, 2, 0), "step validity rejects wrong active room count");
  Check(!StepIsValid(16, 16, 2, 2, 1), "step validity rejects leaked packets");
}

void TestRatePacing() {
  Pacer pacer(0, 10'000'000);  // 100 Hz
  int sent = 0;
  for (int64_t t = 0; t < 1'000'000'000; t += 1'000'000) {
    if (pacer.Due(t)) {
      ++sent;
      pacer.Advance(t, 100'000'000);
    }
  }
  Check(sent == 100, "100 Hz pacer sends 100 packets in one second");
  Check(pacer.skipped() == 0, "on-time pacer skips nothing");
  Check(!pacer.Due(999'000'000), "pacer is not due before its next slot");

  // At 30 pps per destination, 15 destinations is 450 pps aggregate.
  Pacer aggregate(1'000'000'000, 1'000'000'000 / (30 * 15));
  int aggregate_sent = 0;
  for (int64_t t = 1'000'000'000; t < 2'000'000'000; t += 1'000'000) {
    if (aggregate.Due(t)) {
      ++aggregate_sent;
      aggregate.Advance(t, 100'000'000);
    }
  }
  Check(aggregate_sent == 450, "450 pps aggregate rounds to 450 sends in a second");

  Pacer late(0, 10'000'000);
  Check(late.Due(0), "late pacer starts due");
  Check(late.Advance(55'000'000, 20'000'000) == 5, "far-behind pacer skips five missed periods");
  Check(late.skipped() == 5, "skipped periods are reported");
  Check(!late.Due(55'000'000) && late.Due(60'000'000), "pacer resynchronizes to the next future slot");

  Pacer disabled(0, 0);
  Check(!disabled.Valid() && !disabled.Due(1'000), "zero period pacer is disabled");
}

void TestSequenceWrap() {
  SequenceDeduper dedup(0xFFFFFFFEu);
  int64_t ext = -99;
  Check(dedup.Accept(0xFFFFFFFEu, &ext) == SeqStatus::kNew && ext == 0, "wrap: start sequence maps to ext 0");
  Check(dedup.Accept(0xFFFFFFFFu, &ext) == SeqStatus::kNew && ext == 1, "wrap: last sequence maps to ext 1");
  Check(dedup.Accept(0u, &ext) == SeqStatus::kNew && ext == 2, "wrap: zero maps to ext 2");
  Check(dedup.Accept(1u, &ext) == SeqStatus::kNew && ext == 3, "wrap: sequence after wrap maps to ext 3");
  Check(dedup.highest_ext() == 3, "wrap: highest extended sequence is 3");
  Check(dedup.Accept(0u) == SeqStatus::kDuplicate, "wrap: duplicate after wrap is rejected");
  Check(dedup.Accept(0xFFFFFFFEu) == SeqStatus::kDuplicate, "wrap: duplicate before wrap is rejected");
  Check(dedup.Accept(0xFFFFFFFDu) == SeqStatus::kStale, "wrap: sequence before the start is stale");

  SequenceDeduper reorder(10);
  Check(reorder.Accept(10) == SeqStatus::kNew && reorder.Accept(13) == SeqStatus::kNew,
        "reorder: gap ahead is accepted");
  Check(reorder.Accept(11) == SeqStatus::kNew && reorder.Accept(12) == SeqStatus::kNew,
        "reorder: late packets inside the window are new");
  Check(reorder.Accept(11) == SeqStatus::kDuplicate, "reorder: late duplicate is rejected");
  Check(reorder.Accept(9) == SeqStatus::kStale, "reorder: before start is stale");
}

void TestLatencyAndLoss() {
  LatencyHistogram hist;
  for (int ms = 1; ms <= 100; ++ms) hist.RecordNs(static_cast<uint64_t>(ms) * 1'000'000);
  Check(hist.count() == 100, "histogram counts samples");
  Check(std::fabs(hist.QuantileMs(0.50) - 50.0005) < 0.01, "histogram p50 is 50 ms");
  Check(std::fabs(hist.QuantileMs(0.99) - 99.0005) < 0.01, "histogram p99 is 99 ms");
  Check(std::fabs(hist.QuantileMs(1.0) - 100.0005) < 0.01, "histogram max quantile is the last sample");
  Check(std::fabs(static_cast<double>(hist.max_ns()) / 1e6 - 100.0) < 1e-9,
        "histogram keeps the exact maximum");

  // Expected copies: five unicasts and one broadcast to four peers = 8. Four
  // unicast copies and three of the four broadcast copies arrive: one lost.
  TrafficAccount account(0);
  account.AddExpected(8);
  const uint64_t unicast = 1;
  const uint64_t broadcast = 2;
  for (uint32_t seq = 0; seq < 4; ++seq) {
    Check(account.OnReceive((1ull << 32) | unicast, seq, 1000, 1000 + (50 + seq) * 1000) ==
              SeqStatus::kNew,
          "account accepts expected unicast");
  }
  for (uint32_t seq = 0; seq < 3; ++seq) {
    Check(account.OnReceive((1ull << 32) | broadcast, seq, 2000, 2000 + (200 + seq) * 1000) ==
              SeqStatus::kNew,
          "account accepts expected broadcast copies");
  }
  Check(account.OnReceive((1ull << 32) | unicast, 0, 1000, 9000) == SeqStatus::kDuplicate,
        "account counts a duplicate as duplicate");
  Check(account.OnReceive((1ull << 32) | unicast, 99, 1000, 9000) == SeqStatus::kNew,
        "account accepts a later sequence in the stream");
  account.AddExpected(1);  // the copy received as seq 99 above
  Check(account.OnReceive((1ull << 32) | broadcast, 0, 2000, 9000) == SeqStatus::kDuplicate,
        "account counts a broadcast duplicate");
  TrafficSummary sum = account.Summary();
  Check(sum.expected == 9 && sum.received_unique == 8, "account tracks expected and unique deliveries");
  Check(sum.loss == 1 && std::fabs(sum.loss_pct - (100.0 / 9.0)) < 1e-9,
        "account loss and loss percentage");
  Check(sum.duplicates == 2 && sum.stale == 0, "account counts duplicates separately from loss");
  Check(sum.latency_samples == 8, "account records latency for unique arrivals only");
  Check(sum.p50_ms > 0.0 && sum.p99_ms >= sum.p50_ms && sum.max_ms >= sum.p99_ms,
        "account latency percentiles are ordered");

  // Sequence wrap in the account: the whole stream lives around UINT32_MAX.
  TrafficAccount wrapped(0xFFFFFFFEu);
  wrapped.AddExpected(4);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t seq = static_cast<uint32_t>(0xFFFFFFFEu + i);
    Check(wrapped.OnReceive(7, seq, 1000, 2000) == SeqStatus::kNew, "wrapped stream accepts each sequence");
  }
  Check(wrapped.OnReceive(7, 0xFFFFFFFFu, 1000, 2000) == SeqStatus::kDuplicate,
        "wrapped stream rejects duplicate across the wrap");
  TrafficSummary wrapped_sum = wrapped.Summary();
  Check(wrapped_sum.loss == 0 && wrapped_sum.received_unique == 4, "wrapped stream has no false loss");

  // Summary merge keeps counts and histogram.
  TrafficAccount a(0);
  TrafficAccount b(0);
  a.AddExpected(2);
  a.OnReceive(1, 0, 0, 1'000'000);
  a.OnReceive(1, 1, 0, 3'000'000);
  b.AddExpected(2);
  b.OnReceive(2, 0, 0, 5'000'000);
  b.OnReceive(2, 1, 0, 7'000'000);
  a.AddSummaryOf(b);
  TrafficSummary merged = a.Summary();
  Check(merged.expected == 4 && merged.received_unique == 4 && merged.latency_samples == 4,
        "account summary merge combines counts");
  Check(merged.p50_ms > 0 && merged.p99_ms > merged.p50_ms, "account summary merge combines latency");
}

void TestEmptyAndOverflow() {
  LatencyHistogram empty;
  Check(empty.count() == 0 && empty.QuantileMs(0.5) == 0.0 && empty.max_ns() == 0,
        "empty histogram answers zero");
  LatencyHistogram long_tail;
  long_tail.RecordNs(250'000'000);
  Check(std::fabs(long_tail.QuantileMs(0.99) - 200.0) < 1e-9,
        "latency over 200 ms lands in the overflow bucket");
  Check(std::fabs(static_cast<double>(long_tail.max_ns()) / 1e6 - 250.0) < 1e-9,
        "overflow sample keeps exact max");

  TrafficAccount account(0);
  TrafficSummary sum = account.Summary();
  Check(sum.expected == 0 && sum.loss == 0 && sum.loss_pct == 0.0, "empty account has zero loss");
  account.AddExpected(1);
  account.OnReceive(1, 0, 10, 5);
  sum = account.Summary();
  Check(sum.latency_samples == 1 && sum.max_ms == 0.0, "receive before send cannot underflow latency");
}

}  // namespace

int main() {
  TestRoomAssignment();
  TestRatePacing();
  TestSequenceWrap();
  TestLatencyAndLoss();
  TestEmptyAndOverflow();
  if (g_failures) {
    std::fprintf(stderr, "relay_load_core_test: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("relay_load_core_test: PASS\n");
  return 0;
}
