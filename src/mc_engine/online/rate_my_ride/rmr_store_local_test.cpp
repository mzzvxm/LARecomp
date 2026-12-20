// Local-mode store check: the game client keeps the DurableWrite rmr.db format
// and never creates SQLite files. No SDK, no server.
#include "rmr_store.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// Regenerates the committed legacy-format fixtures with the current local
// writer (same bytes the f024a6b00 server writer produced).
int WriteFixtures(const fs::path& out) {
  std::error_code ec;
  fs::remove_all(out, ec);
  const fs::path primary = out / "primary";
  fs::create_directories(primary, ec);
  std::string error;
  {
    rmr::Store store(primary);
    if (!store.Open(&error)) return 3;
    rmr::Request first;
    first.op = rmr::Op::kUpload;
    first.token[0] = 1;
    first.gamertag = "OldTimer";
    first.files = {{1, 2, 3}, {0xFF, 0xD8, 4, 5}};
    first.userdata = {1, 2};
    const auto first_reply = store.Handle(first);
    if (first_reply.err != rmr::kOk || first_reply.records.empty()) return 4;
    rmr::Request rate;
    rate.op = rmr::Op::kRate;
    rate.token[0] = 2;
    rate.record_id = first_reply.records[0].id;
    rate.rating = 7;
    if (store.Handle(rate).err != rmr::kOk) return 5;
    rmr::Request second;
    second.op = rmr::Op::kUpload;
    second.token[0] = 3;
    second.gamertag = "Second";
    second.files = {{6, 7, 8}};
    second.userdata = {3};
    const auto second_reply = store.Handle(second);
    if (second_reply.err != rmr::kOk || second_reply.records.empty()) return 6;
    rmr::Request rate2;
    rate2.op = rmr::Op::kRate;
    rate2.token[0] = 1;
    rate2.record_id = second_reply.records[0].id;
    rate2.rating = 9;
    if (store.Handle(rate2).err != rmr::kOk) return 7;
  }
  fs::remove(primary / "rmr.db.bak", ec);
  const fs::path backup = out / "backup_only";
  fs::create_directories(backup / "files", ec);
  if (!fs::copy_file(primary / "rmr.db", backup / "rmr.db.bak",
                     fs::copy_options::overwrite_existing, ec)) return 8;
  for (const auto& entry : fs::directory_iterator(primary / "files", ec)) {
    if (entry.is_regular_file() &&
        !fs::copy_file(entry.path(), backup / "files" / entry.path().filename(),
                       fs::copy_options::overwrite_existing, ec)) return 9;
  }
  return ec ? 10 : 0;
}

int main(int argc, char** argv) {
  if (argc == 3 && std::string(argv[1]) == "--write-fixtures") return WriteFixtures(argv[2]);
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) {
      std::printf("FAIL: %s\n", name);
      ++failures;
    }
  };
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_rmr_local_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root / "rides" / "files", ec);
  const fs::path dir = root / "rides";
  std::string error;
  fs::path old_file;
  uint32_t old_id = 0;
  uint64_t old_owner = 0;
  {
    rmr::Store store(dir);
    check(store.Open(&error), "open local ride store");
    check(!fs::exists(dir / "rmr.sqlite3"), "local mode does not create rmr.sqlite3");
    rmr::Request upload;
    upload.op = rmr::Op::kUpload;
    upload.gamertag = "Driver";
    upload.files = {{1, 2, 3}};
    upload.userdata = {1};
    fs::create_directory(dir / "rmr.db.tmp", ec);
    check(store.Handle(upload).err != rmr::kOk && store.record_count() == 0 &&
              fs::is_empty(dir / "files"),
          "failed local upload rolls back and removes new files");
    fs::remove(dir / "rmr.db.tmp", ec);
    const auto first = store.Handle(upload);
    check(first.err == rmr::kOk && first.records.size() == 1, "local upload succeeds");
    if (first.records.empty()) return 1;
    old_id = first.records[0].id;
    old_owner = first.records[0].owner;
    char name[32];
    std::snprintf(name, sizeof(name), "%08X.car", first.records[0].file_ids[0]);
    old_file = dir / "files" / name;
    check(fs::exists(dir / "rmr.db") && !fs::exists(dir / "rmr.sqlite3"),
          "local upload writes rmr.db as before");

    fs::create_directory(dir / "rmr.db.tmp", ec);
    upload.files = {{9, 8, 7}};
    upload.userdata = {2};
    check(store.Handle(upload).err != rmr::kOk, "failed local overwrite reports failure");
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = first.records[0].file_ids[0];
    check(store.Handle(download).data == std::vector<uint8_t>({1, 2, 3}),
          "failed local overwrite keeps old files");
    rmr::Request rate;
    rate.op = rmr::Op::kRate;
    rate.token[0] = 1;
    rate.record_id = old_id;
    rate.rating = 8;
    check(store.Handle(rate).err != rmr::kOk, "failed local rating reports failure");
    rmr::Request read;
    read.op = rmr::Op::kByOwner;
    read.owner = old_owner;
    read.count = 1;
    auto state = store.Handle(read);
    check(state.records.size() == 1 && state.records[0].num_ratings == 0 &&
              state.records[0].userdata == std::vector<uint8_t>({1}),
          "failed local rating leaves memory unchanged");
    fs::remove(dir / "rmr.db.tmp", ec);
    check(store.Handle(rate).err == rmr::kOk, "local rating succeeds after storage works");
    check(fs::exists(dir / "rmr.db.bak"), "local write keeps the previous rmr.db.bak");
    check(store.Handle(upload).err == rmr::kOk, "local overwrite succeeds when storage works");
    fs::path old_backup = old_file;
    old_backup += ".bak";
    fs::rename(old_backup, old_file, ec);
    check(store.Handle(download).err == rmr::kFileNotFound,
          "local overwritten files are not downloadable");
  }
  {
    rmr::Store reopened(dir);
    check(reopened.Open(&error), "reopen local store");
    check(!fs::exists(dir / "rmr.sqlite3"), "reopen local store stays on rmr.db");
    fs::path old_backup = old_file;
    old_backup += ".bak";
    check(!fs::exists(old_file) && fs::exists(old_backup),
          "local reopen archives the file the backup still names");
  }
  {
    std::ofstream(dir / "rmr.db", std::ios::trunc) << "damaged";
    rmr::Store recovered(dir);
    check(recovered.Open(&error) && recovered.record_count() == 1,
          "local store restores its backup");
    rmr::Request read;
    read.op = rmr::Op::kByOwner;
    read.count = 1;
    read.owner = rmr::OwnerKeyFromToken(rmr::Token{});
    const auto old = recovered.Handle(read);
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = old.records.empty() ? 0 : old.records[0].file_ids[0];
    check(!old.records.empty() && recovered.Handle(download).data == std::vector<uint8_t>({1, 2, 3}),
          "local restored ride downloads the previous file");
    std::ofstream(dir / "rmr.db", std::ios::trunc) << "damaged";
    std::ofstream(dir / "rmr.db.bak", std::ios::trunc) << "damaged";
    rmr::Store damaged(dir);
    check(!damaged.Open(&error) && error.find("rmr.db.bak") != std::string::npos,
          "local store refuses two damaged copies and names the backup");
  }
  fs::remove_all(root, ec);
  std::printf("local ride store: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
