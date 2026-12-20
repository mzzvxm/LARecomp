// Server storage check: SQLite rows, failed-write rollback, legacy import
// fixtures (primary and .bak-only), failed imports, restart and file lifecycle.
// The local game client path is covered by larecomp_rmr_store_local_test.
#include "rate_my_ride/rmr_store.h"
#include "sqlite_store.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using larecomp::online::SqliteDb;
using larecomp::online::SqliteStatement;

namespace {

int g_failures = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  }
}

fs::path FixtureDir() {
  return fs::path(__FILE__).parent_path() / "rate_my_ride" / "fixtures" / "rmr_legacy";
}

std::map<std::string, std::string> SnapshotFiles(const fs::path& dir) {
  std::map<std::string, std::string> out;
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return out;
  for (const auto& entry : fs::recursive_directory_iterator(dir, ec)) {
    if (ec) break;
    if (!entry.is_regular_file()) continue;
    std::ifstream in(entry.path(), std::ios::binary);
    std::string bytes{std::istreambuf_iterator<char>(in), {}};
    out[fs::relative(entry.path(), dir, ec).generic_string()] = bytes;
  }
  return out;
}

std::string FileBytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string{std::istreambuf_iterator<char>(in), {}};
}

int64_t Scalar(const fs::path& dir, const char* sql) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return -1;
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql, &error) || !s.Step(&ok, &error) || !ok) return -1;
  return s.ColumnInt(0);
}

int64_t ScalarBind(const fs::path& dir, const char* sql, int64_t a) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return -1;
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql, &error) || !s.BindInt(1, a) || !s.Step(&ok, &error) || !ok) return -1;
  return s.ColumnInt(0);
}

std::string TextInt(const fs::path& dir, const char* sql, int64_t a) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return {};
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql, &error) || !s.BindInt(1, a) || !s.Step(&ok, &error) || !ok) return {};
  return s.ColumnText(0);
}

std::vector<uint8_t> BlobInt(const fs::path& dir, const char* sql, int64_t a) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return {};
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql, &error) || !s.BindInt(1, a) || !s.Step(&ok, &error) || !ok) return {};
  return s.ColumnBlob(0);
}

rmr::Request UploadRequest(uint8_t token, const char* tag, std::vector<uint8_t> car,
                           std::vector<uint8_t> userdata = {}) {
  rmr::Request req;
  req.op = rmr::Op::kUpload;
  req.token[0] = token;
  req.gamertag = tag;
  req.files = {std::move(car)};
  req.userdata = std::move(userdata);
  return req;
}

uint64_t Owner(uint8_t token) {
  rmr::Token t{};
  t[0] = token;
  return rmr::OwnerKeyFromToken(t);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_storage_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;

  // -- fresh SQLite server store: every write path leaves the right rows ----
  const fs::path fresh = root / "fresh";
  uint32_t ride_id = 0;
  uint32_t first_file = 0;
  {
    rmr::Store store(fresh);
    Check(store.Open(&error), "open fresh server store");
    Check(fs::exists(fresh / "rmr.sqlite3") && !fs::exists(fresh / "rmr.db"),
          "fresh server store creates rmr.sqlite3, not rmr.db");
    Check(Scalar(fresh, "SELECT COUNT(*) FROM records;") == 0 &&
              Scalar(fresh, "SELECT COUNT(*) FROM ratings;") == 0 &&
              Scalar(fresh, "SELECT value FROM meta WHERE key = 'next_record';") == 1 &&
              Scalar(fresh, "SELECT value FROM meta WHERE key = 'next_file';") == 1,
          "fresh schema has empty tables and counters at 1");

    rmr::Request add_photo = UploadRequest(1, "Driver", {1, 2, 3}, {1, 2});
    add_photo.files.push_back({0xFF, 0xD8, 4, 5});
    const auto first = store.Handle(add_photo);
    Check(first.err == rmr::kOk && first.records.size() == 1, "upload succeeds");
    if (first.records.empty()) return 1;
    ride_id = first.records[0].id;
    first_file = first.records[0].file_ids[0];
    Check(Scalar(fresh, "SELECT COUNT(*) FROM records;") == 1 &&
              Scalar(fresh, "SELECT COUNT(*) FROM ride_files;") == 2 &&
              Scalar(fresh, "SELECT value FROM meta WHERE key = 'next_record';") == 2 &&
              Scalar(fresh, "SELECT value FROM meta WHERE key = 'next_file';") == 3,
          "upload writes one record, two file rows and both counters");
    Check(TextInt(fresh, "SELECT gamertag FROM records WHERE id = ?;", ride_id) == "Driver" &&
              BlobInt(fresh, "SELECT userdata FROM records WHERE id = ?;", ride_id) ==
                  std::vector<uint8_t>({1, 2}),
          "upload row holds the tag and userdata");
    Check(ScalarBind(fresh, "SELECT COUNT(*) FROM ride_files WHERE record_id = ?;", ride_id) == 2,
          "upload file rows belong to the record");

    rmr::Request rate;
    rate.op = rmr::Op::kRate;
    rate.token[0] = 2;
    rate.record_id = ride_id;
    rate.rating = 8;
    Check(store.Handle(rate).err == rmr::kOk, "rating succeeds");
    Check(ScalarBind(fresh, "SELECT value FROM ratings WHERE record_id = ?;", ride_id) == 8 &&
              ScalarBind(fresh, "SELECT num_ratings FROM records WHERE id = ?;", ride_id) == 1 &&
              ScalarBind(fresh, "SELECT CAST(average AS INTEGER) FROM records WHERE id = ?;", ride_id) == 8,
          "rating row and record summary are written");

    std::vector<uint8_t> sale(rmr::kUdUsedBytes, 0);
    sale[rmr::kUdForSale] = 1;
    rmr::Request set_sale;
    set_sale.op = rmr::Op::kUserData;
    set_sale.token[0] = 1;
    set_sale.record_id = ride_id;
    set_sale.userdata = sale;
    Check(store.Handle(set_sale).err == rmr::kOk, "owner userdata update succeeds");
    rmr::Request buy;
    buy.op = rmr::Op::kUserData;
    buy.token[0] = 3;
    buy.record_id = ride_id;
    Check(store.Handle(buy).err == rmr::kOk, "purchase succeeds");
    const auto bought = BlobInt(fresh, "SELECT userdata FROM records WHERE id = ?;", ride_id);
    Check(bought.size() >= rmr::kUdUsedBytes && bought[rmr::kUdPurchases + 3] == 1 &&
              bought[rmr::kUdPendingReward + 3] == 1,
          "purchase updates the stored userdata counters");
    const int64_t old_updated = ScalarBind(fresh, "SELECT updated FROM records WHERE id = ?;", ride_id);
    Check(old_updated > 0, "purchase updates the record timestamp");

    rmr::Request overwrite;
    overwrite.op = rmr::Op::kOverwrite;
    overwrite.token[0] = 1;
    overwrite.record_id = ride_id;
    overwrite.gamertag = "Driver2";
    overwrite.files = {{9, 8, 7}};
    overwrite.userdata = {5};
    const auto replaced = store.Handle(overwrite);
    Check(replaced.err == rmr::kOk && replaced.records.size() == 1 &&
              replaced.records[0].gamertag == "Driver2",
          "overwrite succeeds");
    Check(Scalar(fresh, "SELECT COUNT(*) FROM records;") == 1 &&
              Scalar(fresh, "SELECT COUNT(*) FROM ride_files;") == 1 &&
              Scalar(fresh, "SELECT COUNT(*) FROM ratings;") == 0 &&
              Scalar(fresh, "SELECT value FROM meta WHERE key = 'next_file';") == 4,
          "overwrite replaces file rows, clears ratings and advances next_file");
    Check(TextInt(fresh, "SELECT gamertag FROM records WHERE id = ?;", ride_id) == "Driver2" &&
              ScalarBind(fresh, "SELECT num_ratings FROM records WHERE id = ?;", ride_id) == 0 &&
              BlobInt(fresh, "SELECT userdata FROM records WHERE id = ?;", ride_id) ==
                  std::vector<uint8_t>({5}),
          "overwrite updates the record row");
    const fs::path old_car = fresh / "files" / "52000001.car";
    const fs::path old_car_bak = fresh / "files" / "52000001.car.bak";
    Check(!fs::exists(old_car) && !fs::exists(old_car_bak),
          "fresh server overwrite archives then prunes old files not in the legacy snapshot");

    // Failed writes roll back memory and SQLite; a later write succeeds.
    rmr::Request bad_upload = UploadRequest(4, "Rollback", {4, 4, 4});
    larecomp::online::SqliteTestFailNextWrite();
    Check(store.Handle(bad_upload).err == rmr::kUnknown && store.record_count() == 1 &&
              Scalar(fresh, "SELECT COUNT(*) FROM records;") == 1 &&
              Scalar(fresh, "SELECT COUNT(*) FROM ride_files;") == 1,
          "failed upload transaction rolls back memory, rows and files");
    Check(store.Handle(bad_upload).err == rmr::kOk && store.record_count() == 2 &&
              Scalar(fresh, "SELECT COUNT(*) FROM records;") == 2,
          "later upload succeeds after a failed transaction");

    rmr::Request bad_overwrite = overwrite;
    bad_overwrite.files = {{6, 6, 6}};
    larecomp::online::SqliteTestFailNextWrite();
    Check(store.Handle(bad_overwrite).err == rmr::kUnknown &&
              ScalarBind(fresh, "SELECT num_ratings FROM records WHERE id = ?;", ride_id) == 0 &&
              TextInt(fresh, "SELECT gamertag FROM records WHERE id = ?;", ride_id) == "Driver2",
          "failed overwrite rolls back the row");
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = replaced.records[0].file_ids[0];
    Check(store.Handle(download).data == std::vector<uint8_t>({9, 8, 7}),
          "failed overwrite keeps the active files");

    rmr::Request bad_rate = rate;
    bad_rate.token[0] = 5;
    larecomp::online::SqliteTestFailNextWrite();
    Check(store.Handle(bad_rate).err == rmr::kUnknown &&
              Scalar(fresh, "SELECT COUNT(*) FROM ratings;") == 0,
          "failed rating rolls back its row");
    rmr::Request bad_update = set_sale;
    larecomp::online::SqliteTestFailNextWrite();
    Check(store.Handle(bad_update).err == rmr::kUnknown &&
              BlobInt(fresh, "SELECT userdata FROM records WHERE id = ?;", ride_id) ==
                  std::vector<uint8_t>({5}),
          "failed userdata update rolls back its row");
    Check(store.Handle(bad_rate).err == rmr::kOk &&
              Scalar(fresh, "SELECT COUNT(*) FROM ratings;") == 1,
          "later rating succeeds after failed writes");
    Check(store.SaveNow(), "shutdown SaveNow succeeds");
  }
  {
    rmr::Store reopened(fresh);
    Check(reopened.Open(&error) && reopened.record_count() == 2, "restart reads the same SQLite state");
    rmr::Request read;
    read.op = rmr::Op::kByOwner;
    read.owner = Owner(1);
    read.count = 1;
    const auto got = reopened.Handle(read);
    Check(got.records.size() == 1 && got.records[0].gamertag == "Driver2" &&
              got.records[0].num_ratings == 1 &&
              got.records[0].userdata == std::vector<uint8_t>({5}),
          "restart returns the record, its rating summary and userdata");
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = got.records.empty() ? 0 : got.records[0].file_ids[0];
    Check(got.records.size() == 1 && got.records[0].file_ids[0] != first_file &&
              reopened.Handle(download).data == std::vector<uint8_t>({9, 8, 7}),
          "restart downloads the current car file");
  }

  // -- legacy import: primary fixture, files untouched ----------------------
  const fs::path imported = root / "imported";
  fs::copy(FixtureDir() / "primary", imported, fs::copy_options::recursive, ec);
  const auto before_files = SnapshotFiles(imported / "files");
  const auto before_db = SnapshotFiles(imported);
  {
    rmr::Store store(imported);
    Check(store.Open(&error), "import primary legacy fixture");
    Check(store.record_count() == 2, "primary import brings both rides");
    Check(fs::exists(imported / "rmr.sqlite3") && !fs::exists(imported / "files.orphan"),
          "primary import creates rmr.sqlite3 and leaves files untouched");
    Check(SnapshotFiles(imported / "files") == before_files &&
              FileBytes(imported / "rmr.db") == before_db.at("rmr.db"),
          "primary import leaves the old database and files byte-identical");
    Check(Scalar(imported, "SELECT COUNT(*) FROM records;") == 2 &&
              Scalar(imported, "SELECT COUNT(*) FROM ratings;") == 2 &&
              Scalar(imported, "SELECT COUNT(*) FROM ride_files;") == 3 &&
              Scalar(imported, "SELECT value FROM meta WHERE key = 'next_record';") == 3 &&
              Scalar(imported, "SELECT value FROM meta WHERE key = 'next_file';") == 4,
          "primary import verifies and writes all counts, files and counters");
    rmr::Request read;
    read.op = rmr::Op::kByOwner;
    read.owner = Owner(1);
    read.count = 1;
    const auto ride = store.Handle(read);
    Check(ride.records.size() == 1 && ride.records[0].gamertag == "OldTimer" &&
              ride.records[0].num_ratings == 1 && ride.records[0].average == 7.0f,
          "primary import preserves rides and ratings");
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = ride.records.empty() ? 0 : ride.records[0].file_ids[0];
    Check(!ride.records.empty() && store.Handle(download).data == std::vector<uint8_t>({1, 2, 3}),
          "primary import downloads the old car file");

    // Overwrite an imported ride: the old server's rmr.db still references
    // those file ids, so the archived copy must not be pruned.
    rmr::Request overwrite;
    overwrite.op = rmr::Op::kOverwrite;
    overwrite.token[0] = 1;
    overwrite.record_id = ride.records[0].id;
    overwrite.gamertag = "OldTimer2";
    overwrite.files = {{7, 7, 7}};
    overwrite.userdata = {9};
    const uint32_t legacy_car = ride.records[0].file_ids[0];
    Check(store.Handle(overwrite).err == rmr::kOk, "overwrite imported ride succeeds");
    char legacy_name[32];
    std::snprintf(legacy_name, sizeof(legacy_name), "%08X.car", legacy_car);
    const fs::path archived = imported / "files" / (std::string(legacy_name) + ".bak");
    Check(fs::exists(archived), "legacy-referenced old file is archived for rollback, not pruned");
    Check(FileBytes(imported / "rmr.db") == before_db.at("rmr.db"),
          "legacy rmr.db stays untouched after server writes");
  }
  {
    std::ofstream(imported / "files" / "5200FFFF.car", std::ios::binary) << "orphan";
    rmr::Store reopened(imported);
    Check(reopened.Open(&error), "reopen imported server store");
    Check(fs::exists(imported / "files.orphan" / "5200FFFF.car") &&
              !fs::exists(imported / "files" / "5200FFFF.car"),
          "server startup moves an unreferenced active file to files.orphan");
  }

  // -- .bak-only fixture, and damaged primary falling back to the backup ----
  const fs::path backup_only = root / "backup_only";
  fs::copy(FixtureDir() / "backup_only", backup_only, fs::copy_options::recursive, ec);
  const std::string backup_bytes = FileBytes(backup_only / "rmr.db.bak");
  const auto backup_files = SnapshotFiles(backup_only / "files");
  {
    rmr::Store store(backup_only);
    Check(store.Open(&error) && store.record_count() == 2,
          ".bak-only fixture imports when rmr.db is absent");
    Check(fs::exists(backup_only / "rmr.sqlite3") && !fs::exists(backup_only / "rmr.db"),
          ".bak-only import leaves no rmr.db behind");
    Check(FileBytes(backup_only / "rmr.db.bak") == backup_bytes &&
              SnapshotFiles(backup_only / "files") == backup_files,
          ".bak-only import leaves the old backup and files untouched");
    Check(Scalar(backup_only, "SELECT COUNT(*) FROM records;") == 2 &&
              Scalar(backup_only, "SELECT COUNT(*) FROM ratings;") == 2 &&
              Scalar(backup_only, "SELECT COUNT(*) FROM ride_files;") == 3,
          ".bak-only import writes the same rows as the primary fixture");
  }
  const fs::path damaged_primary = root / "damaged_primary";
  fs::copy(FixtureDir() / "backup_only", damaged_primary, fs::copy_options::recursive, ec);
  {
    std::ofstream(damaged_primary / "rmr.db", std::ios::binary) << "damaged";
    rmr::Store store(damaged_primary);
    Check(store.Open(&error) && store.record_count() == 2,
          "damaged rmr.db falls back to rmr.db.bak for import");
    std::ifstream in(damaged_primary / "rmr.db", std::ios::binary);
    const std::string left{std::istreambuf_iterator<char>(in), {}};
    Check(left == "damaged", "fallback import leaves the damaged primary file untouched");
  }

  // -- failed import leaves no SQLite file and refuses to open --------------
  const fs::path failed = root / "failed_import";
  fs::create_directories(failed / "files", ec);
  {
    std::ofstream(failed / "rmr.db", std::ios::binary) << "damaged";
    std::ofstream(failed / "rmr.db.bak", std::ios::binary) << "damaged too";
    rmr::Store store(failed);
    Check(!store.Open(&error) && error.find("cannot import") != std::string::npos &&
              error.find("rmr.db.bak") != std::string::npos,
          "failed import refuses to open and names both old files");
    Check(!fs::exists(failed / "rmr.sqlite3") &&
              !fs::exists(failed / "rmr.sqlite3.tmp") &&
              !fs::exists(failed / "rmr.sqlite3.tmp-wal") &&
              !fs::exists(failed / "rmr.sqlite3.tmp-journal"),
          "failed import leaves no SQLite file or temporary file");
  }
  const fs::path failed_verify = root / "failed_import_verify";
  fs::create_directories(failed_verify / "files", ec);
  {
    std::ofstream(failed_verify / "rmr.db", std::ios::binary) << "damaged";
    rmr::Store store(failed_verify);
    Check(!store.Open(&error), "unreadable sole primary refuses to open");
    Check(!fs::exists(failed_verify / "rmr.sqlite3"),
          "unreadable sole primary leaves no SQLite file");
  }

  fs::remove_all(root, ec);
  std::printf("server store durability: %d failure(s)\n", g_failures);
  return g_failures ? 1 : 0;
}
