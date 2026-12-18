// Standalone, from this folder: clang++ -std=c++20 lb_store_limits_test.cpp
// lb_store.cpp lb_protocol.cpp ../rate_my_ride/rmr_protocol.cpp -o lb_store_limits_test
#include "lb_store.h"

#include <chrono>
#include <cstdio>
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
  fs::remove_all(dir);
  std::printf("leaderboard limits: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
