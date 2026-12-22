// Standalone, from this folder: clang++ -std=c++20 lb_store_limits_test.cpp
// lb_store.cpp lb_protocol.cpp ../rate_my_ride/rmr_protocol.cpp -o lb_store_limits_test
#include "lb_store.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

int main() {
  const fs::path dir = fs::temp_directory_path() /
      ("larecomp_lb_limits_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
  };
  {
    lb::Store store(dir);
    std::string error;
    check(store.Open(&error), "open empty database");
    lb::Request write;
    write.op = lb::Op::kWrite;
    write.view = 1;
    write.gamertag = "original";
    write.columns.push_back({lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 7});
    for (uint16_t i = 1; i <= 63; ++i)
      write.columns.push_back({i, lb::kTypeInt64, lb::kAggLast, i});
    check(store.Handle(write).err == lb::kOk, "write 64 columns");
    write.gamertag = "changed";
    write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 99},
                     {64, lb::kTypeInt64, lb::kAggLast, 64}};
    lb::Response refused;
    check(lb::DecodeResponse(store.HandleWire(lb::EncodeRequest(write)), refused) &&
              refused.err == lb::kInvalidArgs, "reject entire overflow write with protocol error");
    lb::Request read;
    read.op = lb::Op::kByRank;
    read.view = 1;
    read.count = 1;
    auto response = store.Handle(read);
    check(response.rows.size() == 1 && response.rows[0].rating == 7 &&
              response.rows[0].gamertag == "original" && response.rows[0].columns.size() == 64,
          "overflow leaves row unchanged");
  }
  {
    // An old database can contain 65 distinct cells, with rating last.
    rmr::Writer w;
    w.U32(0x4244424C); w.U32(1); w.U32(1);
    w.U32(1); w.U32(1); w.U64(123); w.Str("old"); w.I64(1); w.I64(1); w.U32(65);
    for (uint32_t i = 1; i <= 64; ++i) { w.U32(i); w.U8(lb::kTypeInt64); w.I64(i); }
    w.U32(lb::kAttrRating); w.U8(lb::kTypeInt64); w.I64(42);
    std::ofstream file(dir / "leaderboards.db", std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(w.buffer().data()), w.buffer().size());
    file.close();
    lb::Store store(dir);
    std::string error;
    check(store.Open(&error), "open oversized old row");
    lb::Request read;
    read.op = lb::Op::kByRank; read.view = 1; read.count = 1;
    const auto response = store.Handle(read);
    check(response.rows.size() == 1 && response.rows[0].rating == 42 &&
              response.rows[0].columns.size() == 64 && response.rows[0].columns[62].attr == 63,
          "keep rating and first 63 cells");
    std::ifstream backup(dir / "leaderboards.db.oversized.bak", std::ios::binary);
    const std::vector<uint8_t> saved{std::istreambuf_iterator<char>(backup), {}};
    check(saved == w.buffer(), "backup contains original bytes");
  }
  {
    // Wire validation: a rating must be a finite number of a known numeric type.
    auto bits_of = [](double d) { int64_t b; std::memcpy(&b, &d, sizeof(b)); return b; };
    const fs::path wdir = dir / "wire";
    lb::Store store(wdir);
    std::string error;
    check(store.Open(&error), "open wire database");
    auto send = [&](lb::Value v, uint8_t token_byte) {
      lb::Request w;
      w.op = lb::Op::kWrite;
      w.view = 3;
      w.token.fill(token_byte);
      w.gamertag = "wire";
      w.columns = {v};
      lb::Response r;
      if (!lb::DecodeResponse(store.HandleWire(lb::EncodeRequest(w)), r)) return uint32_t{0xFFFFFFFF};
      return r.err;
    };
    check(send({lb::kAttrRating, lb::kTypeDouble, lb::kAggLast, bits_of(1.5)}, 1) == lb::kOk,
          "finite double rating accepted");
    check(send({lb::kAttrRating, lb::kTypeDouble, lb::kAggLast, bits_of(std::nan(""))}, 2) == lb::kInvalidArgs,
          "NaN double rating refused");
    check(send({lb::kAttrRating, lb::kTypeDouble, lb::kAggLast,
                bits_of(std::numeric_limits<double>::infinity())}, 3) == lb::kInvalidArgs,
          "infinite double rating refused");
    check(send({lb::kAttrRating, 9, lb::kAggLast, 5}, 4) == lb::kInvalidArgs,
          "unknown data type refused");
    check(send({lb::kAttrRating, lb::kTypeContext, lb::kAggLast, 5}, 5) == lb::kInvalidArgs,
          "context type refused as a rating");
    check(send({7, lb::kTypeDouble, lb::kAggLast, bits_of(std::nan(""))}, 6) == lb::kInvalidArgs,
          "NaN in another column refused");
    // A float sum that overflows would store an infinity: refused, row unchanged.
    const double big = std::numeric_limits<double>::max();
    check(send({lb::kAttrRating, lb::kTypeDouble, lb::kAggSum, bits_of(big)}, 7) == lb::kOk,
          "large double sum accepted");
    check(send({lb::kAttrRating, lb::kTypeDouble, lb::kAggSum, bits_of(big)}, 7) == lb::kInvalidArgs,
          "overflowing double sum refused");
    lb::Request read;
    read.op = lb::Op::kByRank; read.view = 3; read.count = 100;
    const auto rows = store.Handle(read);
    check(rows.total == 2, "only the two valid writes are ranked");

    // A reader keeps the page when one value of it is not valid.
    lb::Response page, seen;
    page.rows.resize(1);
    page.rows[0].columns = {{lb::kAttrRating, lb::kTypeInt32, lb::kAggLast, 5},
                            {3, lb::kTypeDouble, lb::kAggLast, bits_of(std::nan(""))}};
    check(lb::DecodeResponse(lb::EncodeResponse(page), seen) && seen.rows.size() == 1 &&
              seen.rows[0].columns.size() == 2, "a page with a NaN is still read");
    lb::DropInvalidColumns(seen);
    check(seen.rows[0].columns.size() == 1 && seen.rows[0].columns[0].attr == lb::kAttrRating,
          "the game leaves the NaN out");
  }
  {
    // A database that already holds unrankable rows (written before the wire checks) loads, ranks
    // the rest in a strict order, and is not rewritten.
    const fs::path ldir = dir / "legacy_bad";
    fs::create_directories(ldir);
    auto bits_of = [](double d) { int64_t b; std::memcpy(&b, &d, sizeof(b)); return b; };
    rmr::Writer w;
    w.U32(0x4244424C); w.U32(1); w.U32(1);
    constexpr uint32_t kRows = 300;
    w.U32(1); w.U32(kRows);
    uint32_t rankable = 0;
    for (uint32_t i = 0; i < kRows; ++i) {
      uint8_t type = 0;
      int64_t bits = 0;
      switch (i % 7) {
        case 0: type = lb::kTypeInt32; bits = static_cast<int64_t>(static_cast<int32_t>(i * 7919u % 1000u)); ++rankable; break;
        case 1: type = lb::kTypeInt64; bits = static_cast<int64_t>(i * 104729u % 100000u); ++rankable; break;
        case 2: type = lb::kTypeDouble; bits = bits_of(static_cast<double>(i * 31u % 777u) / 3.0); ++rankable; break;
        case 3: type = lb::kTypeDouble; bits = bits_of(std::nan("")); break;
        case 5: type = lb::kTypeDouble; bits = bits_of(INFINITY); break;
        case 4: type = 200; bits = static_cast<int64_t>(i); break;
        default: type = lb::kTypeFloat; bits = 0x7FC00000; break;  // float NaN
      }
      w.U64(1000 + i); w.Str("p"); w.I64(5); w.I64(5 + i % 11); w.U32(2);
      w.U32(1); w.U8(lb::kTypeDouble); w.I64(bits_of(std::nan("")));
      w.U32(lb::kAttrRating); w.U8(type); w.I64(bits);
    }
    {
      std::ofstream file(ldir / "leaderboards.db", std::ios::binary | std::ios::trunc);
      file.write(reinterpret_cast<const char*>(w.buffer().data()), w.buffer().size());
    }
    lb::Store store(ldir);
    std::string error;
    check(store.Open(&error), "open database with unrankable rows");
    lb::Request read;
    read.op = lb::Op::kByRank; read.view = 1; read.start = 1; read.count = 100;
    bool threw = false;
    lb::Response first;
    try { first = store.Handle(read); } catch (...) { threw = true; }
    check(!threw, "ranking mixed rows does not throw");
    check(first.total == rankable, "only rankable rows are ranked");
    check(first.rows.size() == 100, "a full page of ranked rows");
    lb::Response decoded;
    check(lb::DecodeResponse(lb::EncodeResponse(first), decoded) && decoded.rows.size() == 100,
          "the client reads a full page from the old database");
    for (const auto& row : decoded.rows)
      check(row.columns.size() == 1 && row.columns.front().attr == lb::kAttrRating,
            "only the valid column is sent");
    // Same-type rows keep descending order.
    bool ordered = true;
    for (size_t i = 1; i < first.rows.size(); ++i) {
      if (first.rows[i - 1].rank + 1 != first.rows[i].rank) ordered = false;
    }
    check(ordered, "ranks are consecutive");
    {
      std::ifstream after(ldir / "leaderboards.db", std::ios::binary);
      const std::vector<uint8_t> kept{std::istreambuf_iterator<char>(after), {}};
      check(kept == w.buffer(), "rows with a bad rating stay in the file");
    }
    // A row holding a NaN rating takes a fresh value on its next write.
    lb::Request fix;
    fix.op = lb::Op::kWrite; fix.view = 1; fix.gamertag = "fix";
    fix.columns = {{lb::kAttrRating, lb::kTypeDouble, lb::kAggSum, bits_of(5.0)}};
    check(store.Handle(fix).err == lb::kOk, "write by a new owner");
    check(store.Handle(read).total == rankable + 1, "new owner ranked");
  }
  {
    // The summary line and a view's ranking are kept between reads and rebuilt after any change.
    lb::Store store(dir / "cache");
    std::string error;
    check(store.Open(&error), "open database for the cache check");
    auto write = [&](uint8_t who, int64_t rating) {
      lb::Request w;
      w.op = lb::Op::kWrite;
      w.view = 1;
      w.token.fill(who);
      w.gamertag = "p";
      w.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, rating}};
      return store.Handle(w).err == lb::kOk;
    };
    check(write(1, 5) && write(2, 9) && write(3, 7), "three rows");
    const std::string first = store.Summary();
    const uint64_t builds = store.summary_builds();
    check(store.Summary() == first && store.summary_builds() == builds,
          "the summary is served from the cache until something changes");
    lb::Request read;
    read.op = lb::Op::kByRank; read.view = 1; read.start = 1; read.count = 10;
    const auto top = store.Handle(read);
    const uint64_t ranks = store.rank_builds();
    for (int i = 0; i < 5; ++i) store.Handle(read);
    check(store.rank_builds() == ranks, "reads share one ranking");
    check(top.rows.size() == 3 && top.rows[0].rating == 9, "ranking is highest first");
    check(write(4, 20), "a fourth row");
    check(store.Summary().find("4 row(s)") != std::string::npos && store.summary_builds() == builds + 1,
          "a write refreshes the summary");
    const auto after = store.Handle(read);
    check(after.rows.size() == 4 && after.rows[0].rating == 20 && store.rank_builds() == ranks + 1,
          "a write refreshes the ranking");
    check(write(4, 1), "the new leader loses its rating");
    const auto lowered = store.Handle(read);
    check(lowered.rows.size() == 4 && lowered.rows[0].rating == 9 && lowered.rows[3].rating == 1,
          "an update to an existing row refreshes the ranking");
    check(store.DropWrittenBefore(1, (std::numeric_limits<int64_t>::max)()) == 4 &&
              store.Handle(read).total == 0 && store.Summary().find("0 row(s)") != std::string::npos,
          "dropping rows refreshes the summary and the ranking");
  }
  fs::remove_all(dir);
  std::printf("leaderboard limits: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
