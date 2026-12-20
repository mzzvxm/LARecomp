// Standalone, from this folder: clang++ -std=c++20 server_store_durability_test.cpp
// rate_my_ride/rmr_store.cpp rate_my_ride/rmr_protocol.cpp leaderboards/lb_store.cpp
// leaderboards/lb_protocol.cpp tournament_schedule.cpp tournament_awards.cpp -o server_store_durability_test
#include "rate_my_ride/rmr_store.h"
#include "leaderboards/lb_store.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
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
  fs::path old_file;
  const auto orphan_file = root / "rides" / "files" / "52ABCDEF.car";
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
    char name[32];
    std::snprintf(name, sizeof(name), "%08X.car", old.file_ids[0]);
    old_file = root / "rides" / "files" / name;
    // Simulate a process ending after the new file was written but before
    // its record was saved.
    std::ofstream(orphan_file, std::ios::binary) << "orphan";
    rmr::Request orphan_download;
    orphan_download.op = rmr::Op::kDownload; orphan_download.file_id = 0x52ABCDEF;
    check(store.Handle(orphan_download).err == rmr::kFileNotFound,
          "a file without a record cannot be downloaded");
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
    // Put the previous file back where it would be if the process ended
    // after saving the replacement record but before archiving the old file.
    fs::path old_backup = old_file; old_backup += ".bak";
    fs::rename(old_backup, old_file);
    check(store.Handle(download).err == rmr::kFileNotFound,
          "overwritten ride files are not available to new downloads");
  }
  {
    rmr::Store reopened(root / "rides");
    check(reopened.Open(&error), "reopen ride store after interrupted uploads");
    fs::path old_backup = old_file; old_backup += ".bak";
    check(!fs::exists(orphan_file) && !fs::exists(old_file) && fs::exists(old_backup),
          "startup moves orphaned active files aside and preserves the previous backup's file");
    const fs::path orphaned = root / "rides" / "files.orphan" / "52ABCDEF.car";
    std::ifstream orphan_input(orphaned, std::ios::binary);
    const std::string orphan_bytes{std::istreambuf_iterator<char>(orphan_input), {}};
    check(fs::exists(orphaned) && orphan_bytes == "orphan",
          "an orphaned ride file is preserved in files.orphan");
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
  {
    // Version 1 database bytes from the existing format, independent of the
    // current store writer. The single record refers to a three-byte car.
    static constexpr uint8_t original[] = {
      0x52,0x4d,0x52,0x44,0x01,0,0,0,0x02,0,0,0,0x02,0,0,0,0x01,0,0,0,
      0x01,0,0,0x52,0x7b,0,0,0,0,0,0,0,0x03,0,0,0,0x6f,0x6c,0x64,
      0x01,0,0,0,0x01,0,0,0x52,0,0,0,0,0,0,0,0,0x03,0,0,0,
      0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x01,0,0,0,
      0x58,0x01,0x64,0,0,0,0,0,0,0,0xc8,0,0,0,0,0,0,0,0,0,0,0
    };
    const fs::path legacy = root / "legacy";
    fs::create_directories(legacy / "files");
    {
      std::ofstream db(legacy / "rmr.db", std::ios::binary);
      db.write(reinterpret_cast<const char*>(original), sizeof(original));
      std::ofstream(legacy / "files" / "52000001.car", std::ios::binary) << "car";
    }
    rmr::Store store(legacy);
    rmr::Request read;
    read.op = rmr::Op::kByOwner; read.owner = 123; read.count = 1;
    const bool opened = store.Open(&error);
    const auto state = store.Handle(read);
    check(opened && state.records.size() == 1 && state.records[0].gamertag == "old" &&
              state.records[0].userdata == std::vector<uint8_t>({'X'}),
          "load a version 1 ride database written in the existing format");
  }
  {
    const fs::path dir = root / "tournament_startup";
    fs::create_directories(dir);
    std::ofstream(dir / "tournament_weeks.txt") << "damaged\n";
    std::ofstream(dir / "tournament_weeks.txt.bak") << "7 20 1 2 0 0 0 2\n";
    rmr::Store store(dir);
    check(store.Open(&error), "ride startup restores damaged tournament data");
    std::ifstream restored(dir / "tournament_weeks.txt");
    std::string line;
    std::getline(restored, line);
    restored.close();
    check(line == "7 20 1 2 0 0 0 2", "ride startup restored the tournament backup");
    std::ofstream(dir / "tournament_weeks.txt") << "damaged\n";
    std::ofstream(dir / "tournament_weeks.txt.bak") << "damaged too\n";
    rmr::Store damaged(dir);
    check(damaged.Open(&error), "ride startup keeps an unreadable tournament file unchanged");
    std::ifstream unreadable(dir / "tournament_weeks.txt");
    std::getline(unreadable, line);
    check(line == "damaged", "ride startup does not overwrite two damaged tournament copies");
  }
  {
    const fs::path dir = root / "missing_db";
    fs::create_directories(dir / "files");
    std::ofstream(dir / "files" / "52000001.car", std::ios::binary) << "car bytes";
    rmr::Store store(dir);
    check(store.Open(&error) && store.record_count() == 0,
          "ride store starts without a missing database");
    std::ifstream in(dir / "files" / "52000001.car", std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in), {}};
    check(bytes == "car bytes" && !fs::exists(dir / "files.orphan"),
          "startup with a missing database keeps every ride file untouched");
  }
  {
    const fs::path dir = root / "empty_db";
    fs::create_directories(dir / "files");
    static constexpr uint8_t empty_db[] = {
      0x52,0x4D,0x52,0x44, 0x01,0,0,0, 0x01,0,0,0, 0x01,0,0,0,
      0,0,0,0, 0,0,0,0
    };
    {
      std::ofstream db(dir / "rmr.db", std::ios::binary);
      db.write(reinterpret_cast<const char*>(empty_db), sizeof(empty_db));
    }
    std::ofstream(dir / "files" / "52000002.car", std::ios::binary) << "car two";
    rmr::Store store(dir);
    check(store.Open(&error) && store.record_count() == 0,
          "ride store opens an empty database");
    std::ifstream in(dir / "files" / "52000002.car", std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in), {}};
    check(bytes == "car two" && !fs::exists(dir / "files.orphan"),
          "startup with an empty database keeps every ride file untouched");
  }
  {
    const fs::path dir = root / "orphan_archive";
    fs::create_directories(dir / "files");
    {
      rmr::Store store(dir);
      check(store.Open(&error), "open store for orphan archive check");
      rmr::Request upload;
      upload.op = rmr::Op::kUpload; upload.gamertag = "Driver";
      upload.files = {{4, 5, 6}}; upload.userdata = {1};
      check(store.Handle(upload).err == rmr::kOk, "upload a ride before orphan archive check");
    }
    std::ofstream(dir / "files" / "520000FF.car", std::ios::binary) << "orphan";
    rmr::Store reopened(dir);
    check(reopened.Open(&error) && reopened.record_count() == 1,
          "reopen a store with an unreferenced active file");
    const fs::path orphaned = dir / "files.orphan" / "520000FF.car";
    std::ifstream in(orphaned, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in), {}};
    check(fs::exists(orphaned) && bytes == "orphan" && !fs::exists(dir / "files" / "520000FF.car"),
          "an unreferenced file with a live database is moved to files.orphan");
  }
  fs::remove_all(root);
  std::printf("server store durability: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
