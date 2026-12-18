// Standalone, from this folder: clang++ -std=c++20 server_store_durability_test.cpp
// rate_my_ride/rmr_store.cpp rate_my_ride/rmr_protocol.cpp leaderboards/lb_store.cpp
// leaderboards/lb_protocol.cpp tournament_schedule.cpp tournament_awards.cpp -o server_store_durability_test
#include "rate_my_ride/rmr_store.h"
#include "leaderboards/lb_store.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>

namespace fs = std::filesystem;

int main() {
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
  };
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_storage_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "rides");
  fs::create_directories(root / "boards");
  std::string error;
  {
    rmr::Store store(root / "rides");
    check(store.Open(&error), "open ride store");
    rmr::Request upload;
    upload.op = rmr::Op::kUpload; upload.gamertag = "Driver";
    upload.files = {{1, 2, 3}}; upload.userdata = {1};
    const auto tmp = root / "rides" / "rmr.db.tmp";
    fs::create_directory(tmp);
    check(store.Handle(upload).err != rmr::kOk && store.record_count() == 0 &&
              fs::is_empty(root / "rides" / "files"), "failed upload rolls back and removes new files");
    fs::remove(tmp);
    const auto first = store.Handle(upload);
    check(first.err == rmr::kOk && first.records.size() == 1, "upload succeeds when storage works");
    if (first.records.empty()) return 1;
    const auto old = first.records[0];
    fs::create_directory(tmp);
    upload.files = {{9, 8, 7}}; upload.userdata = {2};
    check(store.Handle(upload).err != rmr::kOk, "failed overwrite reports failure");
    rmr::Request download;
    download.op = rmr::Op::kDownload; download.file_id = old.file_ids[0];
    check(store.Handle(download).data == std::vector<uint8_t>({1, 2, 3}),
          "failed overwrite keeps old files");
    rmr::Request rate;
    rate.op = rmr::Op::kRate; rate.token[0] = 1; rate.record_id = old.id; rate.rating = 8;
    check(store.Handle(rate).err != rmr::kOk, "failed rating reports failure");
    rmr::Request update;
    update.op = rmr::Op::kUserData; update.record_id = old.id; update.userdata = {5};
    check(store.Handle(update).err != rmr::kOk, "failed user-data update reports failure");
    rmr::Request read;
    read.op = rmr::Op::kByOwner; read.owner = old.owner; read.count = 1;
    auto state = store.Handle(read);
    check(state.records.size() == 1 && state.records[0].num_ratings == 0 &&
              state.records[0].userdata == std::vector<uint8_t>({1}),
          "failed rating and user-data update leave memory unchanged");
    fs::remove(tmp);
    check(store.Handle(rate).err == rmr::kOk, "successful rating creates a backup");
    check(store.Handle(upload).err == rmr::kOk, "overwrite succeeds when storage works");
    check(store.Handle(download).err == rmr::kFileNotFound,
          "overwritten ride files are not available to new downloads");
  }
  {
    std::ofstream(root / "rides" / "rmr.db", std::ios::trunc) << "damaged";
    rmr::Store recovered(root / "rides");
    check(recovered.Open(&error) && recovered.record_count() == 1, "ride store restores its backup");
    rmr::Request read;
    read.op = rmr::Op::kByOwner; read.count = 1;
    read.owner = rmr::OwnerKeyFromToken(rmr::Token{});
    const auto old = recovered.Handle(read);
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = old.records.empty() ? 0 : old.records[0].file_ids[0];
    check(!old.records.empty() && recovered.Handle(download).data == std::vector<uint8_t>({1, 2, 3}),
          "recovered ride can download the previous file");
    std::ofstream(root / "rides" / "rmr.db", std::ios::trunc) << "damaged";
    std::ofstream(root / "rides" / "rmr.db.bak", std::ios::trunc) << "damaged";
    rmr::Store damaged(root / "rides");
    check(!damaged.Open(&error) && error.find("rmr.db.bak") != std::string::npos,
          "ride store refuses two damaged copies and names the backup");
  }
  {
    lb::Store store(root / "boards");
    check(store.Open(&error), "open leaderboard store");
    lb::Request write;
    write.op = lb::Op::kWrite; write.view = 1;
    write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 5}};
    check(store.Handle(write).err == lb::kOk, "write first leaderboard value");
    write.columns[0].bits = 6;
    check(store.Handle(write).err == lb::kOk, "write second leaderboard value");
    const auto tmp = root / "boards" / "leaderboards.db.tmp";
    fs::create_directory(tmp);
    write.columns[0].bits = 7;
    check(store.Handle(write).err != lb::kOk, "failed leaderboard write reports failure");
    lb::Request read;
    read.op = lb::Op::kByRank; read.view = 1; read.count = 1;
    auto state = store.Handle(read);
    check(state.rows.size() == 1 && state.rows[0].rating == 6, "failed leaderboard write rolls back");
    check(store.DropWrittenBefore(1, std::numeric_limits<int64_t>::max()) == 0 &&
              store.Handle(read).rows.size() == 1, "failed leaderboard cleanup rolls back");
    fs::remove(tmp);
  }
  {
    std::ofstream(root / "boards" / "leaderboards.db", std::ios::trunc) << "damaged";
    lb::Store recovered(root / "boards");
    lb::Request read;
    read.op = lb::Op::kByRank; read.view = 1; read.count = 1;
    const bool opened = recovered.Open(&error);
    const auto state = recovered.Handle(read);
    check(opened && state.rows.size() == 1 && state.rows[0].rating == 5,
          "leaderboard restores its previous good backup");
    std::ofstream(root / "boards" / "leaderboards.db", std::ios::trunc) << "damaged";
    std::ofstream(root / "boards" / "leaderboards.db.bak", std::ios::trunc) << "damaged";
    lb::Store damaged(root / "boards");
    check(!damaged.Open(&error) && error.find("leaderboards.db.bak") != std::string::npos,
          "leaderboard refuses two damaged copies and names the backup");
  }
  fs::remove_all(root);
  std::printf("server store durability: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
