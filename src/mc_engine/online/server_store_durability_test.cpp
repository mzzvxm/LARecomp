// Server storage check: SQLite rows, failed-write rollback, legacy import
// fixtures (primary and .bak-only), failed imports, restart and file lifecycle.
// The local game client path is covered by larecomp_rmr_store_local_test.
#include "rate_my_ride/rmr_store.h"
#include "rate_my_ride/rmr_protocol.h"
#include "leaderboards/lb_store.h"
#include "sqlite_store.h"
#include "tournament_awards.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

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

fs::path LbFixtureDir() {
  return fs::path(__FILE__).parent_path() / "leaderboards" / "fixtures" / "lb_legacy";
}

fs::path TournamentFixtureDir() {
  return fs::path(__FILE__).parent_path() / "fixtures" / "tournament_legacy";
}

int64_t SqlPathScalar(const fs::path& db_path, const char* sql) {
  SqliteDb db;
  std::string error;
  if (!db.Open(db_path, true, &error)) return -1;
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql, &error) || !s.Step(&ok, &error) || !ok) return -1;
  return s.ColumnInt(0);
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

bool SpawnKillAfterMarker(const char* argv0, const std::vector<std::string>& args,
                          const fs::path& marker,
                          const fs::path* wal_path = nullptr,
                          const fs::path* base_marker = nullptr,
                          bool* wal_grew = nullptr) {
  const char* exe = argv0;
  auto wait_for_wal = [&]() {
    if (!wal_path || !base_marker) return true;
    std::ifstream in(*base_marker);
    uintmax_t baseline = 0;
    if (!(in >> baseline)) return false;
    std::error_code wal_ec;
    if (!fs::exists(*wal_path, wal_ec) || wal_ec) return false;
    const uintmax_t size = fs::file_size(*wal_path, wal_ec);
    if (wal_ec || size <= baseline + 4096) return false;
    if (wal_grew) *wal_grew = true;
    return true;
  };
#ifdef _WIN32
  char module[MAX_PATH];
  const DWORD got = GetModuleFileNameA(nullptr, module, MAX_PATH);
  if (got > 0 && got < MAX_PATH) exe = module;
  std::string command = "\"" + std::string(exe) + "\"";
  for (const auto& arg : args) command += " \"" + arg + "\"";
  std::vector<char> command_line(command.begin(), command.end());
  command_line.push_back('\0');
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  const bool started = CreateProcessA(nullptr, command_line.data(), nullptr, nullptr, FALSE,
                                      CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != 0;
  if (!started) return false;
  for (int i = 0; i < 200 && !fs::exists(marker); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  const bool marked = fs::exists(marker);
  if (marked)
    for (int i = 0; i < 300 && !wait_for_wal(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
  TerminateProcess(process.hProcess, 1);
  WaitForSingleObject(process.hProcess, 5000);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return marked;
#else
  const pid_t child = fork();
  if (child < 0) return false;
  if (child == 0) {
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(exe));
    for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    execv(exe, argv.data());
    _exit(127);
  }
  for (int i = 0; i < 200 && !fs::exists(marker); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  const bool marked = fs::exists(marker);
  if (marked)
    for (int i = 0; i < 300 && !wait_for_wal(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
  kill(child, SIGKILL);
  int status = 0;
  waitpid(child, &status, 0);
  return marked;
#endif
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc == 4 && std::string(argv[1]) == "--rmr-child") {
    rmr::Store store(argv[2]);
    std::string error;
    if (!store.Open(&error)) return 2;
    rmr::TestPauseAfterStoreFiles() = argv[3];
    rmr::Request upload;
    upload.op = rmr::Op::kUpload;
    upload.token[0] = 2;
    upload.gamertag = "Child";
    upload.files = {{9, 9, 9}};
    upload.userdata = {1};
    return store.Handle(upload).err == rmr::kOk ? 0 : 3;
  }
  if (argc == 4 && std::string(argv[1]) == "--lb-child") {
    lb::Store store(argv[2]);
    std::string error;
    if (!store.Open(&error)) return 2;
    const fs::path wal = fs::path(argv[2]) / "leaderboards.sqlite3-wal";
    std::error_code wal_ec;
    const uintmax_t baseline = fs::exists(wal, wal_ec) && !wal_ec
        ? fs::file_size(wal, wal_ec) : 0;
    std::ofstream(std::string(argv[3]) + ".base", std::ios::binary)
        << (wal_ec ? 0 : baseline);
    larecomp::online::SqliteTestSmallCache() = true;
    lb::TestPauseLbWrite() = argv[3];
    lb::Request req;
    req.op = lb::Op::kWrite;
    req.token[0] = 9;
    req.gamertag = "Child";
    req.view = 5;
    req.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 999}};
    return store.Handle(req).err == lb::kOk ? 0 : 3;
  }
  if (argc == 4 && std::string(argv[1]) == "--awards-child") {
    tournament::Awards awards(argv[2]);
    std::string error;
    if (!awards.Open(&error)) return 2;
    const fs::path wal = fs::path(argv[2]) / "tournament.sqlite3-wal";
    std::error_code wal_ec;
    const uintmax_t baseline = fs::exists(wal, wal_ec) && !wal_ec
        ? fs::file_size(wal, wal_ec) : 0;
    std::ofstream(std::string(argv[3]) + ".base", std::ios::binary)
        << (wal_ec ? 0 : baseline);
    larecomp::online::SqliteTestSmallCache() = true;
    tournament::TestPauseTournamentWrite() = argv[3];
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    tournament::Definition d;
    d.week = 701; d.table_id = 13; d.starts = now - 3600; d.ends = now + 3600;
    d.prize_first = tournament::kRewardAudiR8;
    d.prize_podium = tournament::kRewardTisRims;
    d.podium = 3;
    awards.NoteServed(d);
    return 0;
  }
  if (argc == 4 && std::string(argv[1]) == "--settlement-child") {
    const fs::path dir = argv[2];
    lb::Store boards(dir / "child_boards");
    std::string error;
    if (!boards.Open(&error)) return 2;
    lb::Request write;
    write.op = lb::Op::kWrite;
    write.view = tournament::StatsViewForSlot(13);
    write.token[0] = 1;
    write.gamertag = "Winner";
    write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 100}};
    if (boards.Handle(write).err != lb::kOk) return 3;
    tournament::Awards awards(dir);
    if (!awards.Open(&error)) return 4;
    awards.Attach(&boards);
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    tournament::Definition d;
    d.week = 701; d.table_id = 13; d.starts = now - 3600; d.ends = now + 3600;
    d.prize_first = tournament::kRewardAudiR8;
    d.prize_podium = tournament::kRewardTisRims;
    d.podium = 1;
    awards.NoteServed(d);
    larecomp::online::SqliteTestSmallCache() = true;
    tournament::TestPauseTournamentWrite() = argv[3];
    awards.RewardsFor(rmr::OwnerKeyFromToken(write.token), d.ends + 1, nullptr);
    return 0;
  }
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
    const auto files_before_bad_upload = SnapshotFiles(fresh / "files");
    std::string bad_log;
    larecomp::online::SqliteTestFailNextWrite();
    const auto bad_upload_reply = store.Handle(bad_upload, &bad_log);
    Check(bad_upload_reply.err == rmr::kUnknown && store.record_count() == 1 &&
              Scalar(fresh, "SELECT COUNT(*) FROM records;") == 1 &&
              Scalar(fresh, "SELECT COUNT(*) FROM ride_files;") == 1 &&
              SnapshotFiles(fresh / "files") == files_before_bad_upload,
          "failed upload transaction rolls back memory, rows and files");
    Check(bad_log.find("injected write failure") != std::string::npos,
          "failed upload logs the storage error text");
    Check(store.Handle(bad_upload).err == rmr::kOk && store.record_count() == 2 &&
              Scalar(fresh, "SELECT COUNT(*) FROM records;") == 2,
          "later upload succeeds after a failed transaction");

    rmr::Request bad_overwrite = overwrite;
    bad_overwrite.files = {{6, 6, 6}};
    const auto files_before_bad_overwrite = SnapshotFiles(fresh / "files");
    larecomp::online::SqliteTestFailNextWrite();
    Check(store.Handle(bad_overwrite).err == rmr::kUnknown &&
              ScalarBind(fresh, "SELECT num_ratings FROM records WHERE id = ?;", ride_id) == 0 &&
              TextInt(fresh, "SELECT gamertag FROM records WHERE id = ?;", ride_id) == "Driver2" &&
              SnapshotFiles(fresh / "files") == files_before_bad_overwrite,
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
    {
      SqliteDb reader;
      Check(reader.Open(fresh / "rmr.sqlite3", true, &error) && reader.Exec("BEGIN;", &error),
            "reader holds a snapshot before shutdown flush");
      SqliteStatement held;
      bool row = false;
      Check(reader.Prepare(held, "SELECT COUNT(*) FROM records;", &error) &&
                held.Step(&row, &error) && row,
            "reader snapshot query returns a row");
      Check(store.SaveNow(), "SaveNow succeeds while a reader blocks the checkpoint");
      held.Finalize();
      reader.Rollback();
    }
    {
      rmr::Request tour_req;
      tour_req.op = rmr::Op::kTournament;
      store.Handle(tour_req);
      const fs::path tour_wal = fresh / "tournament.sqlite3-wal";
      Check(fs::exists(tour_wal) && fs::file_size(tour_wal) > 0,
            "tournament write leaves WAL frames before Store::SaveNow");
    }
    Check(store.SaveNow(), "shutdown SaveNow succeeds");
    Check(!fs::exists(fresh / "tournament.sqlite3-wal") ||
              fs::file_size(fresh / "tournament.sqlite3-wal") == 0,
          "Store::SaveNow flushes the tournament SQLite WAL");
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
              !fs::exists(imported / "files" / "5200FFFF.car") &&
              FileBytes(imported / "files.orphan" / "5200FFFF.car") == "orphan",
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
  {
    const fs::path huge = root / "huge_rating_count";
    fs::create_directories(huge / "files", ec);
    rmr::Writer w;
    w.U32(0x44524D52); w.U32(1); w.U32(1); w.U32(1); w.U32(0);
    w.U32(1);
    w.U32(rmr::kIdTag | 1); w.U32(0xFFFFFFFFu);
    std::ofstream out(huge / "rmr.db", std::ios::binary);
    out.write(reinterpret_cast<const char*>(w.buffer().data()),
              static_cast<std::streamsize>(w.buffer().size()));
    out.close();
    rmr::Store store(huge);
    Check(!store.Open(&error) &&
              error.find("invalid legacy ride database") != std::string::npos &&
              !fs::exists(huge / "rmr.sqlite3"),
          "huge legacy rating count is refused cleanly without allocating it");
  }
  {
    const fs::path huge = root / "huge_rating_count_backup";
    fs::create_directories(huge / "files", ec);
    fs::copy_file(FixtureDir() / "primary" / "rmr.db", huge / "rmr.db.bak", ec);
    rmr::Writer w;
    w.U32(0x44524D52); w.U32(1); w.U32(1); w.U32(1); w.U32(0);
    w.U32(1);
    w.U32(rmr::kIdTag | 1); w.U32(0xFFFFFFFFu);
    std::ofstream out(huge / "rmr.db", std::ios::binary);
    out.write(reinterpret_cast<const char*>(w.buffer().data()),
              static_cast<std::streamsize>(w.buffer().size()));
    out.close();
    rmr::Store store(huge);
    Check(store.Open(&error) && store.record_count() == 2,
          "huge legacy rating count falls back to the valid backup instead of aborting");
  }
  {
    const fs::path dir = root / "primary_create_fail";
    fs::copy(FixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    {
      rmr::Writer bw;
      bw.U32(0x44524D52); bw.U32(1); bw.U32(2); bw.U32(2); bw.U32(1);
      rmr::Record old;
      old.id = rmr::kIdTag | 1; old.owner = 999; old.gamertag = "OldBackup";
      old.created = 1; old.updated = 2;
      rmr::WriteRecord(bw, old);
      bw.U32(0);
      std::ofstream backup_out(dir / "rmr.db.bak", std::ios::binary);
      backup_out.write(reinterpret_cast<const char*>(bw.buffer().data()),
                       static_cast<std::streamsize>(bw.buffer().size()));
    }
    const std::string primary_before = FileBytes(dir / "rmr.db");
    const std::string backup_before = FileBytes(dir / "rmr.db.bak");
    {
      const fs::path old_only = root / "rmr_old_bak_only";
      fs::create_directories(old_only / "files", ec);
      fs::copy_file(dir / "rmr.db.bak", old_only / "rmr.db.bak", ec);
      rmr::Store old_store(old_only);
      Check(old_store.Open(&error) && old_store.record_count() == 1 &&
                Scalar(old_only, "SELECT COUNT(*) FROM records;") == 1,
            "hand-built RMR older .bak imports on its own");
    }
    larecomp::online::SqliteTestFailNextWrite();
    rmr::Store store(dir);
    Check(!store.Open(&error) && error.find("injected write failure") != std::string::npos,
          "failed RMR primary import refuses start instead of falling back to .bak");
    Check(!fs::exists(dir / "rmr.sqlite3") &&
              !fs::exists(dir / "rmr.sqlite3.tmp") &&
              FileBytes(dir / "rmr.db") == primary_before &&
              FileBytes(dir / "rmr.db.bak") == backup_before,
          "failed RMR import creation leaves no SQLite file and primary intact");
    larecomp::online::SqliteTestClearWriteFailure();
    rmr::Store retry(dir);
    Check(retry.Open(&error) && retry.record_count() == 2 &&
              Scalar(dir, "SELECT COUNT(*) FROM records;") == 2,
          "RMR imports the newer primary, not the smaller older .bak");
  }
  {
    const fs::path dir = root / "primary_read_error";
    fs::copy(FixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    fs::copy_file(dir / "rmr.db", dir / "rmr.db.bak", ec);
    rmr::TestUnreadableLegacyFile() = (dir / "rmr.db").string();
    rmr::Store store(dir);
    const bool refused = !store.Open(&error);
    rmr::TestUnreadableLegacyFile().clear();
    Check(refused && error.find("cannot read") != std::string::npos &&
              !fs::exists(dir / "rmr.sqlite3"),
          "read error on a present rmr.db refuses start instead of using .bak");
  }
  {
    const fs::path only_backup = root / "failed_backup_only";
    fs::create_directories(only_backup / "files", ec);
    std::ofstream(only_backup / "rmr.db.bak", std::ios::binary) << "damaged";
    rmr::Store store(only_backup);
    Check(!store.Open(&error) && error.find("rmr.db.bak") != std::string::npos &&
              error.find("rmr.db (") == std::string::npos && error.find(") or ") == std::string::npos,
          "failed .bak-only import names only the existing backed-up file");
  }
  {
    const fs::path orphan_download = root / "orphan_download";
    fs::create_directories(orphan_download / "files", ec);
    std::ofstream(orphan_download / "files" / "52ABCDEF.car", std::ios::binary) << "orphan";
    rmr::Store store(orphan_download);
    Check(store.Open(&error), "open store for orphan file download check");
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = 0x52ABCDEF;
    Check(store.Handle(download).err == rmr::kFileNotFound,
          "a file without a record cannot be downloaded");
  }

  // -- stale rmr.sqlite3 beside changed legacy data refuses to start --------
  const fs::path changed_legacy = root / "changed_legacy";
  fs::copy(FixtureDir() / "primary", changed_legacy, fs::copy_options::recursive, ec);
  {
    rmr::Store first(changed_legacy);
    Check(first.Open(&error), "open unchanged legacy import before the stale check");
  }
  {
    rmr::Store reopened(changed_legacy);
    Check(reopened.Open(&error) && reopened.record_count() == 2,
          "unchanged rmr.db beside rmr.sqlite3 opens");
  }
  {
    std::ofstream(changed_legacy / "rmr.db", std::ios::app) << "changed";
    rmr::Store stale(changed_legacy);
    Check(!stale.Open(&error) && error.find("rmr.sqlite3") != std::string::npos &&
              error.find("rmr.db") != std::string::npos &&
              error.find("move rmr.sqlite3 aside") != std::string::npos &&
              error.find("move rmr.db aside") != std::string::npos &&
              error.find("import again") != std::string::npos &&
              error.find("keep the SQLite data") != std::string::npos,
          "changed rmr.db beside a stale rmr.sqlite3 refuses with both files and both ways out");
  }
  {
    const fs::path same_size = root / "same_size_change";
    fs::copy(FixtureDir() / "primary", same_size, fs::copy_options::recursive, ec);
    {
      rmr::Store first(same_size);
      Check(first.Open(&error), "open primary fixture before same-size change");
    }
    const auto bytes = FileBytes(same_size / "rmr.db");
    std::string changed = bytes;
    changed[bytes.size() / 2] = static_cast<char>(changed[bytes.size() / 2] ^ 0x01);
    std::ofstream(same_size / "rmr.db", std::ios::binary | std::ios::trunc) << changed;
    rmr::Store stale(same_size);
    Check(!stale.Open(&error) && error.find("move rmr.sqlite3 aside") != std::string::npos &&
              error.find("move rmr.db aside") != std::string::npos,
          "same-size content change in rmr.db refuses the stale SQLite database");
  }
  {
    const fs::path backup_changed = root / "backup_changed";
    fs::copy(FixtureDir() / "primary", backup_changed, fs::copy_options::recursive, ec);
    fs::copy_file(backup_changed / "rmr.db", backup_changed / "rmr.db.bak", ec);
    {
      rmr::Store first(backup_changed);
      Check(first.Open(&error), "open fixture with rmr.db and rmr.db.bak before backup change");
    }
    std::ofstream(backup_changed / "rmr.db.bak", std::ios::app) << "changed";
    rmr::Store stale(backup_changed);
    Check(!stale.Open(&error) && error.find("legacy rmr.db.bak") != std::string::npos &&
              error.find("move rmr.db.bak aside") != std::string::npos &&
              error.find("move rmr.db aside") == std::string::npos,
          "changed rmr.db.bak with unchanged rmr.db refuses and names the backup in its exit");
  }
  {
    const fs::path swept = root / "old_server_sweep";
    fs::copy(FixtureDir() / "primary", swept, fs::copy_options::recursive, ec);
    uint32_t new_file = 0;
    {
      rmr::Store store(swept);
      Check(store.Open(&error), "open imported store before old-server sweep");
      const auto reply = store.Handle(UploadRequest(77, "NewRider", {7, 7, 7}));
      Check(reply.err == rmr::kOk && reply.records.size() == 1 &&
                reply.records[0].file_count == 1,
            "upload a new SQLite ride before the old-server sweep");
      if (!reply.records.empty()) new_file = reply.records[0].file_ids[0];
    }
    char name[32];
    std::snprintf(name, sizeof(name), "%08X.car", new_file);
    fs::create_directories(swept / "files.orphan", ec);
    fs::rename(swept / "files" / name, swept / "files.orphan" / name, ec);
    Check(ec == std::error_code{} && fs::exists(swept / "files.orphan" / name) &&
              !fs::exists(swept / "files" / name),
          "simulate the old server startup sweep into files.orphan");
    rmr::Store reopened(swept);
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = new_file;
    Check(reopened.Open(&error) && reopened.record_count() == 3,
          "SQLite open after old-server sweep passes the legacy guard");
    Check(fs::exists(swept / "files" / name) && !fs::exists(swept / "files.orphan" / name),
          "SQLite open restores a swept record file from files.orphan");
    Check(reopened.Handle(download).data == std::vector<uint8_t>({7, 7, 7}),
          "restored file after old-server sweep downloads again");
  }
  {
    const fs::path clash = root / "old_server_sweep_clash";
    fs::copy(FixtureDir() / "primary", clash, fs::copy_options::recursive, ec);
    uint32_t new_file = 0;
    {
      rmr::Store store(clash);
      Check(store.Open(&error), "open imported store before clashing old-server sweep");
      const auto reply = store.Handle(UploadRequest(78, "ClashRider", {7, 7, 7}));
      Check(reply.err == rmr::kOk && reply.records.size() == 1 &&
                reply.records[0].file_count == 1,
            "upload a new SQLite ride before clashing old-server sweep");
      if (!reply.records.empty()) new_file = reply.records[0].file_ids[0];
    }
    char name[32];
    std::snprintf(name, sizeof(name), "%08X.car", new_file);
    fs::create_directories(clash / "files.orphan", ec);
    const fs::path stale = clash / "files.orphan" / name;
    std::ofstream(stale, std::ios::binary) << "stale";
    fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(2), ec);
    const std::string numbered = std::string(name) + ".1";
    fs::rename(clash / "files" / name, clash / "files.orphan" / numbered, ec);
    Check(ec == std::error_code{} && fs::exists(clash / "files.orphan" / numbered),
          "simulate a clashing orphan name after the old server sweep");
    rmr::Store reopened(clash);
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = new_file;
    Check(reopened.Open(&error) &&
              reopened.Handle(download).data == std::vector<uint8_t>({7, 7, 7}),
          "orphan restore picks the newest numbered candidate after a name clash");
    Check(fs::exists(clash / "files" / name) && FileBytes(stale) == "stale",
          "orphan restore keeps the older stale namesake in files.orphan");
  }
  {
    const fs::path unknown_rating = root / "unknown_rating";
    fs::create_directories(unknown_rating / "files", ec);
    {
      rmr::Writer w;
      w.U32(0x44524D52); w.U32(1); w.U32(2); w.U32(2); w.U32(1);
      rmr::Record r;
      r.id = rmr::kIdTag | 1; r.owner = 123; r.gamertag = "Valid";
      r.num_ratings = 1; r.average = 8.0f; r.created = 1; r.updated = 2;
      rmr::WriteRecord(w, r);
      w.U32(2);
      const uint32_t missing_id = rmr::kIdTag | 999;
      w.U32(missing_id); w.U32(1); w.U64(55); w.U8(9);
      w.U32(r.id); w.U32(1); w.U64(66); w.U8(8);
      std::ofstream file(unknown_rating / "rmr.db", std::ios::binary);
      file.write(reinterpret_cast<const char*>(w.buffer().data()),
                 static_cast<std::streamsize>(w.buffer().size()));
    }
    rmr::Store store(unknown_rating);
    Check(store.Open(&error) && store.record_count() == 1 &&
              Scalar(unknown_rating, "SELECT COUNT(*) FROM ratings;") == 1,
          "legacy rating for an unknown record id is skipped at import");
    Check(ScalarBind(unknown_rating,
                     "SELECT value FROM ratings WHERE record_id = ?;",
                     rmr::kIdTag | 1) == 8,
          "valid rating survives with the unknown-record rating skipped");
  }
  const fs::path backup_then_primary = root / "backup_then_primary";
  fs::copy(FixtureDir() / "backup_only", backup_then_primary, fs::copy_options::recursive, ec);
  {
    rmr::Store first(backup_then_primary);
    Check(first.Open(&error) && first.record_count() == 2, "import .bak-only before new primary appears");
  }
  {
    std::ofstream(backup_then_primary / "rmr.db", std::ios::binary) << "new primary";
    rmr::Store stale(backup_then_primary);
    Check(!stale.Open(&error) && error.find("rmr.sqlite3") != std::string::npos &&
              error.find("rmr.db") != std::string::npos,
          "new rmr.db appearing after a .bak-only import refuses the stale database");
  }

  // -- creation failure, stale sidecars and a corrupted existing database ---
  {
    const fs::path create_fail = root / "create_fail";
    fs::create_directories(create_fail, ec);
    larecomp::online::SqliteTestFailNextWrite();
    rmr::Store store(create_fail);
    Check(!store.Open(&error) && error.find("injected write failure") != std::string::npos,
          "fresh SQLite creation failure returns the write error");
    bool residue = false;
    for (const auto& entry : fs::directory_iterator(create_fail, ec))
      if (entry.path().filename().string().rfind("rmr.sqlite3", 0) == 0) residue = true;
    Check(!residue, "failed CreateSqliteFile leaves no rmr.sqlite3* file");
  }
  {
    const fs::path sidecars = root / "stale_sidecars";
    fs::copy(FixtureDir() / "primary", sidecars, fs::copy_options::recursive, ec);
    fs::create_directory(sidecars / "rmr.sqlite3-wal", ec);
    fs::create_directory(sidecars / "rmr.sqlite3-shm", ec);
    rmr::Store store(sidecars);
    Check(store.Open(&error) && store.record_count() == 2,
          "import removes stale rmr.sqlite3-wal/-shm before the rename");
    Check(!fs::is_directory(sidecars / "rmr.sqlite3-wal") &&
              !fs::is_directory(sidecars / "rmr.sqlite3-shm"),
          "stale sidecar directories are gone after the import rename");
  }
  {
    const fs::path corrupt = root / "corrupt_sqlite";
    fs::create_directories(corrupt / "files", ec);
    std::ofstream(corrupt / "rmr.sqlite3", std::ios::binary) << "not a database";
    rmr::Store store(corrupt);
    Check(!store.Open(&error) && error.find("integrity check") != std::string::npos,
          "corrupt existing rmr.sqlite3 refuses to start at the integrity check");
  }
  {
    const fs::path verify_fail = root / "import_verify_fail";
    fs::copy(FixtureDir() / "primary", verify_fail, fs::copy_options::recursive, ec);
    rmr::TestCorruptImportVerify() = true;
    rmr::Store store(verify_fail);
    Check(!store.Open(&error) && error.find("import verification") != std::string::npos,
          "field-by-field import verification rejects a changed record");
    rmr::TestCorruptImportVerify() = false;
    Check(!fs::exists(verify_fail / "rmr.sqlite3") &&
              !fs::exists(verify_fail / "rmr.sqlite3.tmp") &&
              !fs::exists(verify_fail / "rmr.sqlite3.tmp-wal"),
          "failed field verification leaves no SQLite file");
    rmr::Store retry(verify_fail);
    Check(retry.Open(&error) && retry.record_count() == 2,
          "a later import succeeds after field verification failed");
  }

  // -- a child dies after writing ride files and before the SQLite commit ---
  {
    const fs::path child_dir = root / "rmr_child";
    fs::create_directories(child_dir, ec);
    {
      rmr::Store seed(child_dir);
      Check(seed.Open(&error), "open store for the RMR child check");
      const auto baseline = seed.Handle(UploadRequest(1, "Seed", {1, 2, 3}));
      Check(baseline.err == rmr::kOk && baseline.records.size() == 1,
            "seed a baseline ride before the RMR child");
    }
    const fs::path marker = root / "rmr_child.marker";
    const char* exe = argv[0];
#ifdef _WIN32
    char module[MAX_PATH];
    const DWORD got = GetModuleFileNameA(nullptr, module, MAX_PATH);
    if (got > 0 && got < MAX_PATH) exe = module;
    std::string command = "\"" + std::string(exe) + "\" --rmr-child \"" +
                          child_dir.string() + "\" \"" + marker.string() + "\"";
    std::vector<char> command_line(command.begin(), command.end());
    command_line.push_back('\0');
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const bool started = CreateProcessA(nullptr, command_line.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != 0;
    if (started) {
      for (int i = 0; i < 200 && !fs::exists(marker); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      TerminateProcess(process.hProcess, 1);
      WaitForSingleObject(process.hProcess, 5000);
      CloseHandle(process.hThread);
      CloseHandle(process.hProcess);
    }
#else
    const pid_t child = fork();
    const bool started = child >= 0;
    if (child == 0) {
      execl(exe, exe, "--rmr-child", child_dir.c_str(), marker.c_str(), static_cast<char*>(nullptr));
      _exit(127);
    }
    if (started) {
      for (int i = 0; i < 200 && !fs::exists(marker); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      kill(child, SIGKILL);
      int status = 0;
      waitpid(child, &status, 0);
    }
#endif
    Check(started && fs::exists(marker) && fs::exists(child_dir / "files" / "52000002.car"),
          "RMR child wrote the ride file and stopped before the commit");
    {
      rmr::Store reopened(child_dir);
      Check(reopened.Open(&error) && reopened.record_count() == 1,
            "reopen after the RMR child keeps only the committed baseline ride");
      Check(fs::exists(child_dir / "files.orphan" / "52000002.car") &&
                !fs::exists(child_dir / "files" / "52000002.car") &&
                FileBytes(child_dir / "files.orphan" / "52000002.car") ==
                    std::string("\t\t\t"),
            "the RMR child ride file is kept as an orphan with its bytes");
      const auto later = reopened.Handle(UploadRequest(3, "Later", {4, 5, 6}));
      Check(later.err == rmr::kOk && reopened.record_count() == 2,
            "a later upload works after the killed RMR child");
    }
  }

  // -- missing/empty legacy files keep every ride file; v1 bytes; tournament --
  {
    const fs::path dir = root / "missing_db";
    fs::create_directories(dir / "files", ec);
    std::ofstream(dir / "files" / "52000001.car", std::ios::binary) << "car bytes";
    rmr::Store store(dir);
    Check(store.Open(&error) && store.record_count() == 0,
          "server starts without a missing legacy database");
    Check(FileBytes(dir / "files" / "52000001.car") == "car bytes" &&
              !fs::exists(dir / "files.orphan"),
          "startup with a missing legacy database keeps every ride file untouched");
  }
  {
    const fs::path dir = root / "empty_db";
    fs::create_directories(dir / "files", ec);
    static constexpr uint8_t empty_db[] = {
        0x52, 0x4D, 0x52, 0x44, 0x01, 0, 0, 0, 0x01, 0, 0, 0, 0x01, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0};
    {
      std::ofstream db(dir / "rmr.db", std::ios::binary);
      db.write(reinterpret_cast<const char*>(empty_db), sizeof(empty_db));
    }
    std::ofstream(dir / "files" / "52000002.car", std::ios::binary) << "car two";
    rmr::Store store(dir);
    Check(store.Open(&error) && store.record_count() == 0 &&
              FileBytes(dir / "files" / "52000002.car") == "car two" &&
              !fs::exists(dir / "files.orphan"),
          "startup with an empty legacy database keeps every ride file untouched");
  }
  {
    static constexpr uint8_t original[] = {
      0x52,0x4d,0x52,0x44,0x01,0,0,0,0x02,0,0,0,0x02,0,0,0,0x01,0,0,0,
      0x01,0,0,0x52,0x7b,0,0,0,0,0,0,0,0x03,0,0,0,0x6f,0x6c,0x64,
      0x01,0,0,0,0x01,0,0,0x52,0,0,0,0,0,0,0,0,0x03,0,0,0,
      0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x01,0,0,0,
      0x58,0x01,0x64,0,0,0,0,0,0,0,0xc8,0,0,0,0,0,0,0,0,0,0,0
    };
    const fs::path legacy = root / "legacy_v1";
    fs::create_directories(legacy / "files", ec);
    {
      std::ofstream db(legacy / "rmr.db", std::ios::binary);
      db.write(reinterpret_cast<const char*>(original), sizeof(original));
      std::ofstream(legacy / "files" / "52000001.car", std::ios::binary) << "car";
    }
    rmr::Store store(legacy);
    rmr::Request read;
    read.op = rmr::Op::kByOwner;
    read.owner = 123;
    read.count = 1;
    const bool opened = store.Open(&error);
    const auto state = store.Handle(read);
    Check(opened && state.records.size() == 1 && state.records[0].gamertag == "old" &&
              state.records[0].userdata == std::vector<uint8_t>({'X'}) &&
              FileBytes(legacy / "files" / "52000001.car") == "car",
          "server imports a hand-written version 1 ride database");
  }
  {
    const fs::path zero = root / "zero_rater_entry";
    fs::create_directories(zero / "files", ec);
    {
      rmr::Writer w;
      w.U32(0x44524D52); w.U32(1); w.U32(3); w.U32(3); w.U32(2);
      rmr::Record r1;
      r1.id = rmr::kIdTag | 1; r1.owner = 1; r1.gamertag = "Zero"; r1.created = 1; r1.updated = 1;
      rmr::WriteRecord(w, r1);
      rmr::Record r2;
      r2.id = rmr::kIdTag | 2; r2.owner = 2; r2.gamertag = "One";
      r2.num_ratings = 1; r2.average = 8.0f; r2.created = 1; r2.updated = 1;
      rmr::WriteRecord(w, r2);
      w.U32(2);
      w.U32(r1.id); w.U32(0);
      w.U32(r2.id); w.U32(1); w.U64(99); w.U8(8);
      std::ofstream db(zero / "rmr.db", std::ios::binary);
      db.write(reinterpret_cast<const char*>(w.buffer().data()),
               static_cast<std::streamsize>(w.buffer().size()));
    }
    rmr::Store store(zero);
    Check(store.Open(&error) && store.record_count() == 2,
          "import accepts a zero-rater entry and reloads every rating");
  }
  // -- leaderboards on SQLite: writes, rollback, restart, import ------------
  {
    const fs::path boards_dir = root / "boards";
    lb::Store store(boards_dir);
    Check(store.Open(&error) && fs::exists(boards_dir / "leaderboards.sqlite3"),
          "open fresh leaderboard SQLite store");
    lb::Request write;
    write.op = lb::Op::kWrite;
    write.view = 1;
    write.token[0] = 1;
    write.gamertag = "Rider";
    write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 5}};
    Check(store.Handle(write).err == lb::kOk, "write first leaderboard value");
    write.columns[0].bits = 6;
    Check(store.Handle(write).err == lb::kOk, "write second leaderboard value");
    lb::Request read;
    read.op = lb::Op::kByRank;
    read.view = 1;
    read.count = 1;
    write.columns[0].bits = 7;
    larecomp::online::SqliteTestFailNextWrite();
    std::string lb_log;
    Check(store.Handle(write, &lb_log).err != lb::kOk &&
              lb_log.find("injected write failure") != std::string::npos,
          "failed leaderboard write reports failure and logs storage error");
    auto state = store.Handle(read);
    Check(state.rows.size() == 1 && state.rows[0].rating == 6, "failed leaderboard write rolls back");
    larecomp::online::SqliteTestFailNextWrite();
    Check(store.DropWrittenBefore(1, (std::numeric_limits<int64_t>::max)()) == 0 &&
              store.Handle(read).rows.size() == 1,
          "failed leaderboard cleanup rolls back");
    Check(store.SaveNow(), "leaderboard SaveNow succeeds");
    {
      lb::Store reopened(boards_dir);
      const auto row = reopened.Open(&error) ? reopened.Handle(read) : lb::Response{};
      Check(row.rows.size() == 1 && row.rows[0].rating == 6,
            "leaderboard restart reads the same SQLite row");
      Check(reopened.DropWrittenBefore(1, (std::numeric_limits<int64_t>::max)()) == 1 &&
                reopened.Handle(read).rows.empty(),
            "leaderboard DropWrittenBefore deletes persisted rows");
      Check(SqlPathScalar(boards_dir / "leaderboards.sqlite3",
                          "SELECT COUNT(*) FROM view_rows;") == 0 &&
                SqlPathScalar(boards_dir / "leaderboards.sqlite3",
                              "SELECT COUNT(*) FROM view_cells;") == 0,
            "leaderboard DropWrittenBefore removes rows and cells on disk");
      lb::Store after_drop(boards_dir);
      Check(after_drop.Open(&error) && after_drop.Handle(read).rows.empty(),
            "leaderboard dropped rows stay gone after another reopen");
    }
  }
  {
    const fs::path dir = root / "lb_cutoff";
    lb::Store store(dir);
    Check(store.Open(&error), "open leaderboard store for cutoff check");
    lb::Request write;
    write.op = lb::Op::kWrite;
    write.view = 7;
    write.token[0] = 1;
    write.gamertag = "Old";
    write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 5}};
    Check(store.Handle(write).err == lb::kOk, "write old leaderboard row");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    write.token[0] = 2;
    write.gamertag = "New";
    write.columns[0].bits = 8;
    Check(store.Handle(write).err == lb::kOk, "write new leaderboard row");
    const int64_t cutoff =
        SqlPathScalar(dir / "leaderboards.sqlite3",
                      "SELECT MAX(updated) FROM view_rows WHERE view_id = 7;");
    Check(cutoff > 0 && store.DropWrittenBefore(7, cutoff) == 1,
          "leaderboard DropWrittenBefore drops only the older row");
    lb::Request read;
    read.op = lb::Op::kByRank;
    read.view = 7;
    read.count = 10;
    const auto rows = store.Handle(read);
    Check(rows.rows.size() == 1 && rows.rows[0].owner == Owner(2) &&
              rows.rows[0].rating == 8,
          "leaderboard DropWrittenBefore keeps the newer row");
    Check(SqlPathScalar(dir / "leaderboards.sqlite3",
                        "SELECT COUNT(*) FROM view_rows WHERE view_id = 7;") == 1 &&
              SqlPathScalar(dir / "leaderboards.sqlite3",
                            "SELECT COUNT(*) FROM view_cells WHERE view_id = 7;") == 1,
          "leaderboard cutoff drop persists one row and one cell");
    lb::Store reopened(dir);
    const auto after = reopened.Open(&error)
        ? reopened.Handle(read)
        : lb::Response{};
    Check(after.rows.size() == 1 && after.rows[0].owner == Owner(2) &&
              after.rows[0].rating == 8,
          "leaderboard cutoff drop stays after reopen");
  }
  {
    const fs::path dir = root / "lb_multicell";
    lb::Store store(dir);
    Check(store.Open(&error), "open leaderboard store for multi-cell write");
    lb::Request write;
    write.op = lb::Op::kWrite;
    write.view = 5;
    write.token[0] = 3;
    write.gamertag = "Multi";
    write.columns = {
        {lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 77},
        {10, lb::kTypeInt64, lb::kAggMin, -123456789},
        {11, lb::kTypeInt32, lb::kAggLast, 4242},
    };
    Check(store.Handle(write).err == lb::kOk, "write multi-cell leaderboard row");
    Check(store.SaveNow(), "flush multi-cell leaderboard row");
    lb::Store reopened(dir);
    lb::Request read;
    read.op = lb::Op::kByRank;
    read.view = 5;
    read.count = 10;
    const auto response = reopened.Open(&error) ? reopened.Handle(read) : lb::Response{};
    auto find_col = [&](const lb::Row& row, uint16_t attr) -> const lb::Value* {
      for (const auto& value : row.columns)
        if (value.attr == attr) return &value;
      return nullptr;
    };
    const lb::Value* rating = response.rows.size() == 1
        ? find_col(response.rows[0], lb::kAttrRating) : nullptr;
    const lb::Value* time = response.rows.size() == 1
        ? find_col(response.rows[0], 10) : nullptr;
    const lb::Value* extra = response.rows.size() == 1
        ? find_col(response.rows[0], 11) : nullptr;
    Check(rating && rating->bits == 77 && time && time->type == lb::kTypeInt64 &&
              time->bits == -123456789 && extra && extra->type == lb::kTypeInt32 &&
              extra->bits == 4242,
          "multi-cell leaderboard row keeps all cell types and negative bits after reopen");
  }
  {
    const fs::path dir = root / "lb_import";
    fs::copy(LbFixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    const std::string db_before = FileBytes(dir / "leaderboards.db");
    lb::Request read5;
    read5.op = lb::Op::kByRank; read5.view = 5; read5.count = 10;
    lb::Request read12;
    read12.op = lb::Op::kByRank; read12.view = 12; read12.count = 10;
    {
      lb::Store store(dir);
      Check(store.Open(&error) && fs::exists(dir / "leaderboards.sqlite3"),
            "leaderboard fixture imports into leaderboards.sqlite3");
      Check(FileBytes(dir / "leaderboards.db") == db_before,
            "leaderboard import leaves leaderboards.db untouched");
      const auto rows5 = store.Handle(read5);
      const auto rows12 = store.Handle(read12);
      auto col = [](const lb::Row& row, uint16_t attr) -> const lb::Value* {
        for (const auto& value : row.columns)
          if (value.attr == attr) return &value;
        return nullptr;
      };
      const lb::Value* time5 = rows5.rows.empty() ? nullptr : col(rows5.rows[0], 10);
      const lb::Value* extra5 = rows5.rows.empty() ? nullptr : col(rows5.rows[0], 11);
      const lb::Value* time12 = rows12.rows.empty() ? nullptr : col(rows12.rows[0], 10);
      const lb::Value* extra12 = rows12.rows.empty() ? nullptr : col(rows12.rows[0], 11);
      Check(rows5.rows.size() == 4 && rows5.rows[0].rating == 400 &&
                rows5.rows[0].gamertag == "Rider4" && rows5.rows[3].rating == 100,
            "leaderboard import preserves every row and column");
      Check(rows5.rows.size() == 4 && rows5.rows[0].columns.size() == 3 && time5 &&
                time5->type == lb::kTypeInt64 && time5->bits == -1400 && extra5 &&
                extra5->type == lb::kTypeInt32 && extra5->bits == 504,
            "leaderboard fixture import preserves multi-cell rows and negative bits");
      Check(rows12.rows.size() == 1 && rows12.rows[0].rating == 15,
            "leaderboard import preserves aggregated columns");
      Check(rows12.rows.size() == 1 && rows12.rows[0].columns.size() == 3 && time12 &&
                time12->bits == -50 && extra12 && extra12->type == lb::kTypeInt32 &&
                extra12->bits == 77,
            "leaderboard fixture import preserves aggregated multi-cell row");
    }
    {
      lb::Store reopened(dir);
      const auto rows = reopened.Open(&error) ? reopened.Handle(read5) : lb::Response{};
      auto col = [](const lb::Row& row, uint16_t attr) -> const lb::Value* {
        for (const auto& value : row.columns)
          if (value.attr == attr) return &value;
        return nullptr;
      };
      const lb::Value* extra = rows.rows.empty() ? nullptr : col(rows.rows[0], 11);
      Check(rows.rows.size() == 4 && rows.rows[0].rating == 400 && extra &&
                extra->bits == 504 && rows.rows[0].columns.size() == 3,
            "leaderboard fixture restart reads all multi-cell rows");
    }
    std::ofstream(dir / "leaderboards.db", std::ios::app) << "changed";
    lb::Store stale(dir);
    Check(!stale.Open(&error) && error.find("leaderboards.sqlite3") != std::string::npos &&
              error.find("leaderboards.db") != std::string::npos &&
              error.find("move leaderboards.sqlite3 aside") != std::string::npos &&
              error.find("move leaderboards.db aside") != std::string::npos,
          "changed legacy leaderboard file refuses stale SQLite database");
  }
  {
    const fs::path dir = root / "lb_bak_only";
    {
      const fs::path verify_dir = root / "lb_verify_fail";
      fs::copy(LbFixtureDir() / "primary", verify_dir, fs::copy_options::recursive, ec);
      lb::TestCorruptLbImportVerify() = true;
      lb::Store store(verify_dir);
      Check(!store.Open(&error) &&
                error.find("leaderboard import verification field mismatch") != std::string::npos &&
                !fs::exists(verify_dir / "leaderboards.sqlite3") &&
                !fs::exists(verify_dir / "leaderboards.sqlite3.tmp"),
            "leaderboard import verification rejects a changed row field");
      lb::TestCorruptLbImportVerify() = false;
      lb::Store retry(verify_dir);
      Check(retry.Open(&error), "leaderboard later import succeeds after verification failed");
    }
    fs::copy(LbFixtureDir() / "backup_only", dir, fs::copy_options::recursive, ec);
    lb::Request read5;
    read5.op = lb::Op::kByRank; read5.view = 5; read5.count = 10;
    {
      lb::Store store(dir);
      const auto rows = store.Open(&error) ? store.Handle(read5) : lb::Response{};
      Check(rows.rows.size() == 4, "leaderboard .bak-only fixture imports");
    }
    std::ofstream(dir / "leaderboards.db", std::ios::binary) << "new primary";
    lb::Store stale(dir);
    Check(!stale.Open(&error) && error.find("move leaderboards.sqlite3 aside") != std::string::npos,
          "new leaderboards.db after .bak-only import refuses stale SQLite database");
  }
  {
    const fs::path dir = root / "lb_damaged_primary";
    fs::copy(LbFixtureDir() / "backup_only", dir, fs::copy_options::recursive, ec);
    std::ofstream(dir / "leaderboards.db", std::ios::binary) << "damaged";
    lb::Store store(dir);
    lb::Request read5;
    read5.op = lb::Op::kByRank; read5.view = 5; read5.count = 10;
    Check(store.Open(&error) && store.Handle(read5).rows.size() == 4,
          "damaged leaderboards.db falls back to leaderboards.db.bak");
    Check(FileBytes(dir / "leaderboards.db") == "damaged",
          "damaged primary leaderboard file stays untouched");
  }
  {
    const fs::path dir = root / "lb_primary_create_fail";
    fs::copy(LbFixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    {
      rmr::Writer bw;
      bw.U32(0x4244424C); bw.U32(1); bw.U32(1);
      bw.U32(5); bw.U32(1);
      bw.U64(1234); bw.Str("OldBackup"); bw.I64(1); bw.I64(1);
      bw.U32(1); bw.U32(lb::kAttrRating); bw.U8(lb::kTypeInt64); bw.I64(1);
      std::ofstream backup_out(dir / "leaderboards.db.bak", std::ios::binary);
      backup_out.write(reinterpret_cast<const char*>(bw.buffer().data()),
                       static_cast<std::streamsize>(bw.buffer().size()));
    }
    const std::string primary_before = FileBytes(dir / "leaderboards.db");
    const std::string backup_before = FileBytes(dir / "leaderboards.db.bak");
    {
      const fs::path old_only = root / "lb_old_bak_only";
      fs::create_directories(old_only, ec);
      fs::copy_file(dir / "leaderboards.db.bak", old_only / "leaderboards.db.bak", ec);
      lb::Store old_store(old_only);
      lb::Request old_read;
      old_read.op = lb::Op::kByRank; old_read.view = 5; old_read.count = 10;
      const auto old_rows = old_store.Open(&error) ? old_store.Handle(old_read)
                                                   : lb::Response{};
      Check(old_rows.rows.size() == 1 && old_rows.rows[0].rating == 1,
            "hand-built leaderboard older .bak imports on its own");
    }
    larecomp::online::SqliteTestFailNextWrite();
    lb::Store store(dir);
    Check(!store.Open(&error) && error.find("injected write failure") != std::string::npos,
          "failed leaderboard primary import refuses start instead of falling back to .bak");
    Check(!fs::exists(dir / "leaderboards.sqlite3") &&
              !fs::exists(dir / "leaderboards.sqlite3.tmp") &&
              FileBytes(dir / "leaderboards.db") == primary_before &&
              FileBytes(dir / "leaderboards.db.bak") == backup_before,
          "failed leaderboard import creation leaves no SQLite file and primary intact");
    larecomp::online::SqliteTestClearWriteFailure();
    lb::Store retry(dir);
    lb::Request read5;
    read5.op = lb::Op::kByRank; read5.view = 5; read5.count = 10;
    lb::Request read12;
    read12.op = lb::Op::kByRank; read12.view = 12; read12.count = 10;
    Check(retry.Open(&error) && retry.Handle(read5).rows.size() == 4 &&
              retry.Handle(read5).rows[0].rating == 400 &&
              retry.Handle(read12).rows.size() == 1 &&
              retry.Handle(read12).rows[0].rating == 15,
          "leaderboard imports the newer primary, not the smaller older .bak");
  }
  {
    const fs::path dir = root / "lb_primary_read_error";
    fs::copy(LbFixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    fs::copy_file(dir / "leaderboards.db", dir / "leaderboards.db.bak", ec);
    lb::TestUnreadableLegacyFile() = (dir / "leaderboards.db").string();
    lb::Store store(dir);
    const bool refused = !store.Open(&error);
    lb::TestUnreadableLegacyFile().clear();
    Check(refused && error.find("cannot read") != std::string::npos &&
              !fs::exists(dir / "leaderboards.sqlite3"),
          "read error on a present leaderboards.db refuses start instead of using .bak");
  }
  {
    const fs::path dir = root / "lb_empty_view";
    fs::create_directories(dir, ec);
    rmr::Writer w;
    w.U32(0x4244424C);  // LBDB
    w.U32(1);
    w.U32(2);           // two views
    w.U32(5); w.U32(0); // view 5 has no rows
    w.U32(12); w.U32(1);
    w.U64(1234); w.Str("EmptyView"); w.I64(1); w.I64(1);
    w.U32(1); w.U32(lb::kAttrRating); w.U8(lb::kTypeInt64); w.I64(15);
    std::ofstream out(dir / "leaderboards.db", std::ios::binary);
    out.write(reinterpret_cast<const char*>(w.buffer().data()),
              static_cast<std::streamsize>(w.buffer().size()));
    out.close();
    lb::Store store(dir);
    lb::Request read12;
    read12.op = lb::Op::kByRank; read12.view = 12; read12.count = 10;
    Check(store.Open(&error) && store.Handle(read12).rows.size() == 1 &&
              store.Handle(read12).rows[0].rating == 15,
          "legacy leaderboard view with zero rows imports without refusing start");
    Check(SqlPathScalar(dir / "leaderboards.sqlite3",
                        "SELECT COUNT(*) FROM view_rows;") == 1,
          "empty legacy view creates no SQLite row");
  }
  {
    const fs::path dir = root / "lb_oversized_timing";
    fs::create_directories(dir, ec);
    rmr::Writer w;
    w.U32(0x4244424C);
    w.U32(1);
    w.U32(1);
    w.U32(5); w.U32(1);
    w.U64(1234); w.Str("Oversized"); w.I64(1); w.I64(1);
    w.U32(66);
    for (uint32_t i = 0; i < 65; ++i) {
      w.U32(i); w.U8(lb::kTypeInt64); w.I64(static_cast<int64_t>(i));
    }
    w.U32(lb::kAttrRating); w.U8(lb::kTypeInt64); w.I64(100);
    const std::vector<uint8_t> original = w.buffer();
    std::ofstream out(dir / "leaderboards.db", std::ios::binary);
    out.write(reinterpret_cast<const char*>(original.data()),
              static_cast<std::streamsize>(original.size()));
    out.close();
    larecomp::online::SqliteTestFailNextWrite();
    lb::Store failed(dir);
    Check(!failed.Open(&error) && error.find("injected write failure") != std::string::npos,
          "failed oversized leaderboard import refuses start");
    Check(!fs::exists(dir / "leaderboards.sqlite3") &&
              !fs::exists(dir / "leaderboards.db.oversized.bak"),
          "failed oversized leaderboard import writes no oversized backup or SQLite file");
    larecomp::online::SqliteTestClearWriteFailure();
    lb::Store retry(dir);
    Check(retry.Open(&error) && fs::exists(dir / "leaderboards.sqlite3"),
          "oversized leaderboard fixture imports on retry");
    const std::string saved = FileBytes(dir / "leaderboards.db.oversized.bak");
    Check(saved == std::string(original.begin(), original.end()),
          "oversized leaderboard backup is written after the import succeeds");
  }
  {
    const fs::path dir = root / "lb_bak_changed";
    fs::copy(LbFixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    fs::copy_file(dir / "leaderboards.db", dir / "leaderboards.db.bak", ec);
    {
      lb::Store first(dir);
      Check(first.Open(&error), "open leaderboard fixture before backup change");
    }
    std::ofstream(dir / "leaderboards.db.bak", std::ios::app) << "changed";
    lb::Store stale(dir);
    Check(!stale.Open(&error) && error.find("legacy leaderboards.db.bak") != std::string::npos &&
              error.find("move leaderboards.db.bak aside") != std::string::npos &&
              error.find("move leaderboards.db aside") == std::string::npos,
          "changed leaderboards.db.bak names the backup in its exit");
  }
  {
    const fs::path dir = root / "lb_failed_import";
    fs::create_directories(dir, ec);
    std::ofstream(dir / "leaderboards.db.bak", std::ios::binary) << "damaged";
    lb::Store store(dir);
    Check(!store.Open(&error) && error.find("leaderboards.db.bak") != std::string::npos &&
              error.find("leaderboards.db (") == std::string::npos &&
              !fs::exists(dir / "leaderboards.sqlite3") &&
              !fs::exists(dir / "leaderboards.sqlite3.tmp"),
          "failed leaderboard backup-only import names only the existing file and leaves no SQLite file");
  }
  {
    const fs::path dir = root / "lb_create_fail";
    fs::create_directories(dir, ec);
    larecomp::online::SqliteTestFailNextWrite();
    lb::Store store(dir);
    Check(!store.Open(&error) && error.find("injected write failure") != std::string::npos,
          "failed leaderboard SQLite creation returns the write error");
    bool residue = false;
    for (const auto& entry : fs::directory_iterator(dir, ec))
      if (entry.path().filename().string().rfind("leaderboards.sqlite3", 0) == 0) residue = true;
    Check(!residue, "failed leaderboard creation leaves no leaderboards.sqlite3* file");
  }
  {
    const fs::path dir = root / "lb_corrupt";
    fs::create_directories(dir, ec);
    std::ofstream(dir / "leaderboards.sqlite3", std::ios::binary) << "not a database";
    lb::Store store(dir);
    Check(!store.Open(&error) && error.find("integrity check") != std::string::npos,
          "corrupt existing leaderboards.sqlite3 refuses start");
  }
  {
    const fs::path dir = root / "lb_child";
    fs::create_directories(dir, ec);
    {
      lb::Store store(dir);
      Check(store.Open(&error), "open leaderboard store before child");
      lb::Request write;
      write.op = lb::Op::kWrite; write.view = 5; write.token[0] = 1; write.gamertag = "Seed";
      write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 5}};
      Check(store.Handle(write).err == lb::kOk, "seed leaderboard row before child");
    }
    const fs::path marker = root / "lb_child.marker";
    const fs::path base_marker = marker.string() + ".base";
    const fs::path wal_path = dir / "leaderboards.sqlite3-wal";
    bool wal_grew = false;
    Check(SpawnKillAfterMarker(argv[0], {"--lb-child", dir.string(), marker.string()},
                               marker, &wal_path, &base_marker, &wal_grew),
          "leaderboard child wrote marker before commit and was killed");
    Check(wal_grew,
          "leaderboard child spilled uncommitted frames past the WAL baseline before the kill");
    lb::Store reopened(dir);
    lb::Request read;
    read.op = lb::Op::kByRank; read.view = 5; read.count = 10;
    Check(reopened.Open(&error),
          "leaderboard reopen passes the SQLite integrity check after the killed child");
    Check(reopened.Handle(read).rows.size() == 1 && reopened.Handle(read).rows[0].rating == 5,
          "leaderboard killed child transaction is absent after reopen");
    Check(SqlPathScalar(dir / "leaderboards.sqlite3",
                        "SELECT COUNT(*) FROM view_rows WHERE view_id = 5;") == 1 &&
              SqlPathScalar(dir / "leaderboards.sqlite3",
                            "SELECT COUNT(*) FROM view_cells WHERE view_id = 5;") == 1,
          "leaderboard killed child left no persisted row or cell");
    lb::Request later;
    later.op = lb::Op::kWrite; later.view = 5; later.token[0] = 9; later.gamertag = "Later";
    later.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 9}};
    Check(reopened.Handle(later).err == lb::kOk && reopened.Handle(read).rows.size() == 2,
          "leaderboard later write succeeds after killed child");
  }

  // -- tournament weeks and awards on SQLite ---------------------------------
  {
    const fs::path dir = root / "tour_fresh";
    fs::create_directories(dir / "boards", ec);
    lb::Store boards(dir / "boards");
    Check(boards.Open(&error), "open tournament boards");
    tournament::Awards awards(dir);
    Check(awards.Open(&error) && fs::exists(dir / "tournament.sqlite3"),
          "open fresh tournament SQLite store");
    awards.Attach(&boards);
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    auto token = [](uint8_t id) {
      rmr::Token t{};
      t[0] = id; t[15] = 0x5A;
      return t;
    };
    auto write_time = [&](uint8_t player, int64_t time_ms) {
      lb::Request req;
      req.op = lb::Op::kWrite; req.view = 13; req.token = token(player);
      req.gamertag = "Racer" + std::to_string(player);
      req.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggMax, -time_ms},
                     {2, lb::kTypeInt64, lb::kAggMin, time_ms}};
      Check(boards.Handle(req).err == lb::kOk, "write tournament time");
    };
    tournament::Definition d;
    d.week = 701; d.table_id = 13; d.starts = now - 3600; d.ends = now + 3600;
    d.prize_first = tournament::kRewardAudiR8;
    d.prize_podium = tournament::kRewardTisRims;
    d.podium = 3;
    write_time(1, 101000); write_time(2, 102000); write_time(3, 103000);
    awards.NoteServed(d);
    Check(SqlPathScalar(dir / "tournament.sqlite3", "SELECT COUNT(*) FROM weeks;") == 1,
          "tournament NoteServed writes a SQLite week row");
    const uint64_t owner1 = rmr::OwnerKeyFromToken(token(1));
    const uint64_t owner2 = rmr::OwnerKeyFromToken(token(2));
    const uint64_t owner3 = rmr::OwnerKeyFromToken(token(3));
    Check(awards.RewardsFor(owner1, d.ends - 1, nullptr) == 0,
          "tournament week is not settled before it ends");
    larecomp::online::SqliteTestFailNextWrite();
    std::string settle_log;
    Check(awards.RewardsFor(owner1, d.ends, &settle_log) == 0 &&
              settle_log.find("tournament save failed") != std::string::npos,
          "failed tournament settlement save rolls back memory and logs");
    Check(SqlPathScalar(dir / "tournament.sqlite3", "SELECT COUNT(*) FROM awards;") == 0,
          "failed tournament settlement leaves no SQLite award rows");
    Check(SqlPathScalar(dir / "tournament.sqlite3",
                        "SELECT COUNT(*) FROM weeks WHERE week = 701 AND settled = 0;") == 1,
          "failed tournament settlement leaves the week unsettled on disk");
    larecomp::online::SqliteTestFailAfterWrites(2);
    Check(awards.RewardsFor(owner1, d.ends, nullptr) == tournament::kRewardAudiR8,
          "one-transaction settlement succeeds when only a second commit was set to fail");
    larecomp::online::SqliteTestClearWriteFailure();
    Check(awards.RewardsFor(owner1, d.ends, nullptr) == tournament::kRewardAudiR8 &&
              awards.RewardsFor(owner2, d.ends, nullptr) == tournament::kRewardTisRims &&
              awards.RewardsFor(owner3, d.ends, nullptr) == tournament::kRewardTisRims,
          "tournament settlement awards first and podium prizes after retry");
    Check(SqlPathScalar(dir / "tournament.sqlite3", "SELECT COUNT(*) FROM awards;") == 3,
          "tournament settlement writes prize rows to SQLite");
    Check(SqlPathScalar(dir / "tournament.sqlite3",
                        "SELECT COUNT(*) FROM weeks WHERE week = 701 AND settled = 1;") == 1,
          "tournament settlement marks the week settled in the same SQLite commit");
    tournament::Definition next;
    next.week = 702; next.table_id = 14; next.starts = now - 100; next.ends = now + 200;
    next.prize_first = tournament::kRewardAudiR8;
    next.prize_podium = tournament::kRewardTisRims;
    next.podium = 2;
    larecomp::online::SqliteTestFailNextWrite();
    awards.NoteServed(next);
    Check(SqlPathScalar(dir / "tournament.sqlite3",
                        "SELECT COUNT(*) FROM weeks WHERE week = 702;") == 0,
          "failed NoteServed week save rolls back the SQLite transaction");
    awards.NoteServed(next);
    Check(SqlPathScalar(dir / "tournament.sqlite3",
                        "SELECT COUNT(*) FROM weeks WHERE week = 702;") == 1,
          "NoteServed succeeds after a failed week save");
    Check(awards.SaveNow(&error), "tournament SaveNow flushes SQLite");
    Check(!fs::exists(dir / "tournament.sqlite3-wal") ||
              fs::file_size(dir / "tournament.sqlite3-wal") == 0,
          "tournament SaveNow checkpoints the WAL");
    {
      tournament::Awards reopened(dir);
      Check(reopened.Open(&error) &&
                reopened.RewardsFor(owner1, d.ends, nullptr) == tournament::kRewardAudiR8 &&
                reopened.RewardsFor(owner2, d.ends, nullptr) == tournament::kRewardTisRims,
            "tournament restart reads the same SQLite weeks and awards");
    }
  }
  {
    const fs::path dir = root / "tour_import";
    fs::copy(TournamentFixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    auto token = [](uint8_t id) {
      rmr::Token t{};
      t[0] = id; t[15] = 0x5A;
      return t;
    };
    const std::string weeks_before = FileBytes(dir / "tournament_weeks.txt");
    const std::string awards_before = FileBytes(dir / "tournament_awards.txt");
    {
      tournament::Awards awards(dir);
      Check(awards.Open(&error) && fs::exists(dir / "tournament.sqlite3"),
            "tournament fixture imports into tournament.sqlite3");
      Check(FileBytes(dir / "tournament_weeks.txt") == weeks_before &&
                FileBytes(dir / "tournament_awards.txt") == awards_before,
            "tournament import leaves legacy text files untouched");
      Check(awards.RewardsFor(rmr::OwnerKeyFromToken(token(1)), 0, nullptr) == tournament::kRewardAudiR8 &&
                awards.RewardsFor(rmr::OwnerKeyFromToken(token(2)), 0, nullptr) == tournament::kRewardTisRims &&
                awards.RewardsFor(rmr::OwnerKeyFromToken(token(3)), 0, nullptr) == tournament::kRewardTisRims &&
                awards.RewardsFor(rmr::OwnerKeyFromToken(token(9)), 0, nullptr) == 0,
            "tournament fixture import preserves every week and award");
      Check(SqlPathScalar(dir / "tournament.sqlite3", "SELECT COUNT(*) FROM weeks;") == 1 &&
                SqlPathScalar(dir / "tournament.sqlite3", "SELECT COUNT(*) FROM awards;") == 3,
            "tournament fixture import writes the expected row counts");
    }
    {
      rmr::Store store(dir);
      Check(store.Open(&error) && fs::exists(dir / "rmr.sqlite3"),
            "server ride startup opens imported tournament SQLite data");
    }
    std::ofstream(dir / "tournament_awards.txt", std::ios::app) << "changed";
    tournament::Awards stale(dir);
    Check(!stale.Open(&error) && error.find("tournament.sqlite3") != std::string::npos &&
              error.find("tournament_awards.txt") != std::string::npos &&
              error.find("move tournament.sqlite3 aside") != std::string::npos &&
              error.find("move tournament_awards.txt aside") != std::string::npos,
          "changed legacy tournament file refuses stale SQLite database");
  }
  {
    const fs::path dir = root / "tour_bak_only";
    {
      const fs::path verify_dir = root / "tour_verify_fail";
      fs::copy(TournamentFixtureDir() / "primary", verify_dir, fs::copy_options::recursive, ec);
      tournament::TestCorruptTournamentImportVerify() = true;
      tournament::Awards awards(verify_dir);
      Check(!awards.Open(&error) &&
                error.find("tournament import verification field mismatch") != std::string::npos &&
                !fs::exists(verify_dir / "tournament.sqlite3") &&
                !fs::exists(verify_dir / "tournament.sqlite3.tmp"),
            "tournament import verification rejects a changed award field");
      tournament::TestCorruptTournamentImportVerify() = false;
      tournament::Awards retry(verify_dir);
      Check(retry.Open(&error), "tournament later import succeeds after verification failed");
    }
    fs::copy(TournamentFixtureDir() / "backup_only", dir, fs::copy_options::recursive, ec);
    auto token = [](uint8_t id) {
      rmr::Token t{};
      t[0] = id; t[15] = 0x5A;
      return t;
    };
    {
      tournament::Awards awards(dir);
      Check(awards.Open(&error) &&
                awards.RewardsFor(rmr::OwnerKeyFromToken(token(1)), 0, nullptr) == tournament::kRewardAudiR8,
            "tournament .bak-only fixture imports");
      Check(SqlPathScalar(dir / "tournament.sqlite3",
                          "SELECT COUNT(*) FROM weeks WHERE week = 700 AND settled = 1 AND slot = 13;") == 1 &&
                SqlPathScalar(dir / "tournament.sqlite3",
                              "SELECT COUNT(*) FROM awards;") == 3,
            "tournament .bak-only import preserves the backup week 700 and awards");
    }
    std::ofstream(dir / "tournament_weeks.txt") << "701 13 0 1 1 2 2 0\n";
    tournament::Awards stale(dir);
    Check(!stale.Open(&error) && error.find("move tournament.sqlite3 aside") != std::string::npos,
          "new tournament text file after .bak-only import refuses stale SQLite database");
  }
  {
    const fs::path dir = root / "tour_bak_changed";
    fs::copy(TournamentFixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    fs::copy_file(dir / "tournament_weeks.txt", dir / "tournament_weeks.txt.bak", ec);
    {
      tournament::Awards first(dir);
      Check(first.Open(&error), "open tournament fixture with backup file");
    }
    std::ofstream(dir / "tournament_weeks.txt.bak", std::ios::app) << "changed";
    tournament::Awards stale(dir);
    Check(!stale.Open(&error) && error.find("legacy tournament_weeks.txt.bak") != std::string::npos &&
              error.find("move tournament_weeks.txt.bak aside") != std::string::npos &&
              error.find("move tournament_weeks.txt aside") == std::string::npos,
          "changed tournament backup names the backup in its exit");
  }
  {
    const fs::path dir = root / "tour_damaged_primary";
    fs::copy(TournamentFixtureDir() / "backup_only", dir, fs::copy_options::recursive, ec);
    std::ofstream(dir / "tournament_weeks.txt", std::ios::binary) << "damaged\n";
    tournament::Awards awards(dir);
    Check(awards.Open(&error), "damaged tournament primary falls back to backup");
    Check(FileBytes(dir / "tournament_weeks.txt") == "damaged\n",
          "damaged tournament primary stays untouched");
    Check(SqlPathScalar(dir / "tournament.sqlite3",
                        "SELECT COUNT(*) FROM weeks WHERE week = 700 AND settled = 1;") == 1 &&
              SqlPathScalar(dir / "tournament.sqlite3",
                            "SELECT COUNT(*) FROM awards;") == 3,
          "damaged tournament primary fallback imports the backup week 700 and awards");
  }
  {
    const fs::path dir = root / "tour_both_damaged";
    fs::create_directories(dir, ec);
    std::ofstream(dir / "tournament_weeks.txt") << "damaged\n";
    std::ofstream(dir / "tournament_weeks.txt.bak") << "damaged too\n";
    tournament::Awards awards(dir);
    Check(!awards.Open(&error) && error.find("tournament_weeks.txt") != std::string::npos &&
              error.find("tournament_weeks.txt.bak") != std::string::npos &&
              error.find("move both aside") != std::string::npos &&
              error.find("empty tournament") != std::string::npos &&
              !fs::exists(dir / "tournament.sqlite3") &&
              !fs::exists(dir / "tournament.sqlite3.tmp"),
          "failed tournament import names both damaged files, the way out, and leaves no SQLite file");
    rmr::Store store(dir);
    Check(!store.Open(&error) && error.find("cannot import") != std::string::npos &&
              !fs::exists(dir / "tournament.sqlite3"),
          "server ride startup refuses a failed tournament import");
  }
  {
    const fs::path dir = root / "tour_primary_create_fail";
    fs::copy(TournamentFixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    std::ofstream(dir / "tournament_weeks.txt.bak") << "690 14 0 1 1 2 2 2\n";
    std::ofstream(dir / "tournament_awards.txt.bak") << "0000000000000001 1\n";
    const std::string weeks_before = FileBytes(dir / "tournament_weeks.txt");
    const std::string awards_before = FileBytes(dir / "tournament_awards.txt");
    const std::string weeks_backup_before = FileBytes(dir / "tournament_weeks.txt.bak");
    const std::string awards_backup_before = FileBytes(dir / "tournament_awards.txt.bak");
    {
      const fs::path old_only = root / "tour_old_bak_only";
      fs::create_directories(old_only, ec);
      fs::copy_file(dir / "tournament_weeks.txt.bak",
                    old_only / "tournament_weeks.txt.bak", ec);
      fs::copy_file(dir / "tournament_awards.txt.bak",
                    old_only / "tournament_awards.txt.bak", ec);
      tournament::Awards old_awards(old_only);
      Check(old_awards.Open(&error) &&
                SqlPathScalar(old_only / "tournament.sqlite3",
                              "SELECT COUNT(*) FROM weeks WHERE week = 690;") == 1 &&
                SqlPathScalar(old_only / "tournament.sqlite3",
                              "SELECT COUNT(*) FROM awards;") == 1,
            "hand-built tournament older .bak imports on its own");
    }
    larecomp::online::SqliteTestFailNextWrite();
    tournament::Awards awards(dir);
    Check(!awards.Open(&error) && error.find("injected write failure") != std::string::npos,
          "failed tournament primary import refuses start instead of using older backups");
    Check(!fs::exists(dir / "tournament.sqlite3") &&
              !fs::exists(dir / "tournament.sqlite3.tmp") &&
              FileBytes(dir / "tournament_weeks.txt") == weeks_before &&
              FileBytes(dir / "tournament_awards.txt") == awards_before &&
              FileBytes(dir / "tournament_weeks.txt.bak") == weeks_backup_before &&
              FileBytes(dir / "tournament_awards.txt.bak") == awards_backup_before,
          "failed tournament import creation leaves no SQLite file and primary intact");
    larecomp::online::SqliteTestClearWriteFailure();
    tournament::Awards retry(dir);
    Check(retry.Open(&error) &&
              SqlPathScalar(dir / "tournament.sqlite3",
                            "SELECT COUNT(*) FROM weeks WHERE week = 700 AND settled = 1;") == 1 &&
              SqlPathScalar(dir / "tournament.sqlite3",
                            "SELECT COUNT(*) FROM weeks WHERE week = 690;") == 0 &&
              SqlPathScalar(dir / "tournament.sqlite3",
                            "SELECT COUNT(*) FROM awards;") == 3,
          "tournament imports the newer primary, not the older .bak week");
  }
  {
    const fs::path dir = root / "tour_primary_read_error";
    fs::copy(TournamentFixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    fs::copy_file(dir / "tournament_weeks.txt", dir / "tournament_weeks.txt.bak", ec);
    tournament::TestUnreadableLegacyFile() = (dir / "tournament_weeks.txt").string();
    tournament::Awards awards(dir);
    const bool refused = !awards.Open(&error);
    tournament::TestUnreadableLegacyFile().clear();
    Check(refused && error.find("cannot read") != std::string::npos &&
              !fs::exists(dir / "tournament.sqlite3"),
          "read error on a present tournament file refuses start instead of using .bak");
  }
  {
    const fs::path dir = root / "tour_backup_only_failed";
    fs::create_directories(dir, ec);
    std::ofstream(dir / "tournament_weeks.txt.bak") << "damaged\n";
    tournament::Awards awards(dir);
    Check(!awards.Open(&error) && error.find("tournament_weeks.txt.bak") != std::string::npos &&
              error.find("tournament_weeks.txt (") == std::string::npos,
          "failed backup-only tournament import names only the existing file");
  }
  {
    const fs::path dir = root / "tour_corrupt";
    fs::create_directories(dir, ec);
    std::ofstream(dir / "tournament.sqlite3", std::ios::binary) << "not a database";
    tournament::Awards awards(dir);
    Check(!awards.Open(&error) && error.find("integrity check") != std::string::npos,
          "corrupt existing tournament.sqlite3 refuses start");
  }
  {
    const fs::path dir = root / "tour_child";
    fs::copy(TournamentFixtureDir() / "primary", dir, fs::copy_options::recursive, ec);
    {
      tournament::Awards awards(dir);
      Check(awards.Open(&error), "open tournament fixture before child");
    }
    {
      SqliteDb db;
      Check(db.Open(dir / "tournament.sqlite3", true, &error),
            "open tournament SQLite for killed-child padding");
      std::string padding = "BEGIN IMMEDIATE;";
      for (int i = 0; i < 300; ++i) {
        padding += "INSERT INTO weeks(week, slot, starts, ends, prize_first, prize_podium, podium, settled)"
                   " VALUES (" + std::to_string(1000 + i) + ", 14, 0, 0, 0, 0, 0, 1);";
      }
      padding += "COMMIT;";
      Check(db.Exec(padding.c_str(), &error), "pad tournament weeks for killed-child WAL spill");
    }
    const fs::path marker = root / "tour_child.marker";
    const fs::path base_marker = marker.string() + ".base";
    const fs::path wal_path = dir / "tournament.sqlite3-wal";
    bool wal_grew = false;
    Check(SpawnKillAfterMarker(argv[0], {"--awards-child", dir.string(), marker.string()},
                               marker, &wal_path, &base_marker, &wal_grew),
          "tournament child wrote marker before commit and was killed");
    Check(wal_grew,
          "tournament child spilled uncommitted frames past the WAL baseline before the kill");
    {
      SqliteDb db;
      Check(db.Open(dir / "tournament.sqlite3", true, &error) &&
                db.IntegrityCheck(&error),
            "tournament database passes the SQLite integrity check after the killed child");
    }
    Check(SqlPathScalar(dir / "tournament.sqlite3", "SELECT COUNT(*) FROM weeks;") == 301 &&
              SqlPathScalar(dir / "tournament.sqlite3", "SELECT COUNT(*) FROM awards;") == 3,
          "tournament killed child transaction is absent after reopen");
    Check(SqlPathScalar(dir / "tournament.sqlite3",
                        "SELECT COUNT(*) FROM weeks WHERE week = 700 AND settled = 1;") == 1 &&
              SqlPathScalar(dir / "tournament.sqlite3",
                            "SELECT COUNT(*) FROM weeks WHERE week = 701;") == 0,
          "tournament killed child leaves baseline weeks and no week 701");
    {
      tournament::Awards reopened(dir);
      Check(reopened.Open(&error), "reopen tournament after killed child");
      const int64_t now = static_cast<int64_t>(std::time(nullptr));
      tournament::Definition d;
      d.week = 701; d.table_id = 13; d.starts = now - 3600; d.ends = now + 3600;
      d.prize_first = tournament::kRewardAudiR8;
      d.prize_podium = tournament::kRewardTisRims;
      d.podium = 3;
      reopened.NoteServed(d);
      Check(SqlPathScalar(dir / "tournament.sqlite3",
                          "SELECT COUNT(*) FROM weeks WHERE week = 701;") == 1,
            "tournament later write succeeds after killed child");
    }
  }
  {
    const fs::path dir = root / "settlement_child";
    // This exercises the pause hook and WAL spill on a killed settlement; the
    // single-transaction proof itself is the second-commit check above.
    fs::create_directories(dir, ec);
    const fs::path marker = root / "settlement_child.marker";
    Check(SpawnKillAfterMarker(
              argv[0], {"--settlement-child", dir.string(), marker.string()}, marker),
          "settlement child wrote marker before commit and was killed");
    {
      SqliteDb db;
      Check(db.Open(dir / "tournament.sqlite3", true, &error) &&
                db.IntegrityCheck(&error),
            "tournament database passes integrity check after killed settlement child");
    }
    Check(SqlPathScalar(dir / "tournament.sqlite3",
                        "SELECT COUNT(*) FROM weeks WHERE week = 701 AND settled = 0;") == 1 &&
              SqlPathScalar(dir / "tournament.sqlite3",
                            "SELECT COUNT(*) FROM awards;") == 0,
          "killed settlement child leaves the week unsettled and no award committed");
  }
  fs::remove_all(root, ec);
  std::printf("server store durability: %d failure(s)\n", g_failures);
  return g_failures ? 1 : 0;
}
