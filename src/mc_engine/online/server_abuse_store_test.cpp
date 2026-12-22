// Host tests for Rate My Ride owner pins, quotas and admin restore.
// Server storage only (SQLite), no game, SDK, network or real server.
#include "rate_my_ride/rmr_store.h"
#include "rate_my_ride/rmr_protocol.h"
#include "leaderboards/lb_store.h"
#include "leaderboards/lb_protocol.h"
#include "server_abuse/server_abuse.h"
#include "server_status.h"
#include "sqlite_store.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "../../../thirdparty/monocypher/monocypher.h"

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

rmr::Token Tok(uint8_t fill) {
  rmr::Token t;
  t.fill(fill);
  return t;
}

std::string HexBytes(const std::vector<uint8_t>& bytes) {
  static const char* hex = "0123456789abcdef";
  std::string out;
  for (uint8_t b : bytes) {
    out += hex[b >> 4];
    out += hex[b & 15];
  }
  return out;
}

std::string HexOwner(uint64_t owner) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(owner));
  return buf;
}

std::array<uint8_t, 32> ExpectedPin(const rmr::Token& token) {
  static constexpr char kKey[] = "larecomp.rmr.owner-pin.v1";
  std::array<uint8_t, 32> out{};
  crypto_blake2b_keyed(out.data(), out.size(),
                       reinterpret_cast<const uint8_t*>(kKey), sizeof(kKey) - 1,
                       token.data(), token.size());
  return out;
}

rmr::Request UploadTok(const rmr::Token& token, const char* tag,
                       std::vector<uint8_t> car = {1, 2, 3}) {
  rmr::Request req;
  req.op = rmr::Op::kUpload;
  req.token = token;
  req.gamertag = tag;
  req.files = {std::move(car)};
  req.userdata = {1};
  return req;
}

std::string SqlText(const fs::path& dir, const std::string& sql,
                    const std::string& bind = {}) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return {};
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql.c_str(), &error) || (!bind.empty() && !s.BindText(1, bind)) ||
      !s.Step(&ok, &error) || !ok) return {};
  return s.ColumnText(0);
}

int64_t SqlInt(const fs::path& dir, const char* sql, const std::string& bind = {}) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return -1;
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql, &error) || (!bind.empty() && !s.BindText(1, bind)) ||
      !s.Step(&ok, &error) || !ok) return -1;
  return s.ColumnInt(0);
}

std::vector<uint8_t> SqlBlob(const fs::path& dir, const char* sql, const std::string& bind) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return {};
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql, &error) || !s.BindText(1, bind) ||
      !s.Step(&ok, &error) || !ok) return {};
  return s.ColumnBlob(0);
}

void SqlExec(const fs::path& dir, const std::string& sql) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return;
  db.Exec(sql.c_str(), &error);
}

void SqlExecBlob(const fs::path& dir, const char* sql, const std::string& bind,
                 const std::array<uint8_t, 32>& hash) {
  SqliteDb db;
  std::string error;
  SqliteStatement s;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return;
  if (!db.Prepare(s, sql, &error) || !s.BindBlob(1, hash.data(), hash.size()) ||
      !s.BindText(2, bind) || !s.StepDone(&error)) return;
}

std::string LbSqlText(const fs::path& dir, const std::string& sql,
                      const std::string& bind = {}) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "leaderboards.sqlite3", true, &error)) return {};
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql.c_str(), &error) || (!bind.empty() && !s.BindText(1, bind)) ||
      !s.Step(&ok, &error) || !ok) return {};
  return s.ColumnText(0);
}

void LbSqlExec(const fs::path& dir, const std::string& sql) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "leaderboards.sqlite3", true, &error)) return;
  db.Exec(sql.c_str(), &error);
}

void TestPinning() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  const fs::path dir = root / "rmr";
  const rmr::Token token_a = Tok(0x11);
  const rmr::Token token_b = Tok(0x22);
  const uint64_t owner_a = rmr::OwnerKeyFromToken(token_a);
  const std::string owner_hex = HexOwner(owner_a);
  std::string error;

  rmr::Request upload = UploadTok(token_a, "Driver");
  upload.files.push_back({0xFF, 0xD8, 4, 5});
  uint32_t ride_id = 0;
  uint32_t car_id = 0;
  {
    rmr::Store store(dir);
    Check(store.Open(&error), "open store for pin tests");
    std::string log;
    const auto reply = store.Handle(upload, &log);
    Check(reply.err == rmr::kOk && reply.records.size() == 1,
          "first upload with a token succeeds");
    ride_id = reply.records.empty() ? 0 : reply.records[0].id;
    car_id = reply.records.empty() ? 0 : reply.records[0].file_ids[0];
    Check(log.find("owner pinned") != std::string::npos,
          "first upload logs the owner pin");
    Check(log.find(HexBytes(std::vector<uint8_t>(token_a.begin(), token_a.end()))) ==
              std::string::npos,
          "pin log never contains the token");
    Check(SqlText(dir, "SELECT COUNT(*) FROM owner_pins WHERE owner = ?;", owner_hex) == "1",
          "first upload writes one owner_pins row");
    const std::vector<uint8_t> stored = SqlBlob(
        dir, "SELECT token_hash FROM owner_pins WHERE owner = ?;", owner_hex);
    const auto expected = ExpectedPin(token_a);
    Check(stored.size() == expected.size() &&
              std::equal(stored.begin(), stored.end(), expected.begin()),
          "owner_pins stores the domain-separated BLAKE2b of the token");
    Check(HexBytes(stored) != HexBytes(std::vector<uint8_t>(token_a.begin(), token_a.end())),
          "owner_pins never stores the raw token");
    Check(SqlInt(dir, "SELECT legacy FROM owner_pins WHERE owner = ?;", owner_hex) == 0,
          "a fresh upload pin is not marked legacy");
  }
  {
    // Restart: the pin survives and mismatches are refused with the old row
    // and files untouched. A different token hash under the same public owner
    // key models a forged token whose FNV key matches the pinned owner.
    rmr::Store store(dir);
    Check(store.Open(&error), "reopen store after first upload");
    Check(SqlText(dir, "SELECT COUNT(*) FROM owner_pins WHERE owner = ?;", owner_hex) == "1",
          "owner pin survives a restart");
    const auto other = ExpectedPin(token_b);
    SqlExecBlob(dir, "UPDATE owner_pins SET token_hash = ? WHERE owner = ?;", owner_hex, other);
    rmr::Request overwrite;
    overwrite.op = rmr::Op::kOverwrite;
    overwrite.token = token_a;
    overwrite.record_id = ride_id;
    overwrite.gamertag = "Changed";
    overwrite.files = {{9, 9, 9}};
    std::string log;
    const auto refused = store.Handle(overwrite, &log);
    Check(refused.err == rmr::kNotAllowed && log.find("mismatch") != std::string::npos,
          "a token hash mismatch is refused");
    Check(log.find(HexBytes(std::vector<uint8_t>(token_a.begin(), token_a.end()))) ==
              std::string::npos,
          "mismatch log never contains the token");
    Check(SqlText(dir, "SELECT COUNT(*) FROM records;") == "1",
          "refused overwrite leaves the ride row");
    rmr::Request read;
    read.op = rmr::Op::kByOwner;
    read.owner = owner_a;
    read.count = 1;
    const auto still = store.Handle(read);
    Check(still.records.size() == 1 && still.records[0].gamertag == "Driver",
          "refused overwrite leaves the ride fields unchanged");
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = car_id;
    Check(store.Handle(download).data == std::vector<uint8_t>({1, 2, 3}),
          "refused overwrite leaves the ride files unchanged");
    Check(!fs::exists(dir / "files" / "52000003.car"),
          "refused overwrite writes no replacement file");
  }
  {
    // Missing pin row (a ride from before pinning): the owner's first write
    // pins it as legacy and succeeds; a later mismatch is refused.
    SqlExec(dir, "DELETE FROM owner_pins;");
    rmr::Request overwrite;
    overwrite.op = rmr::Op::kOverwrite;
    overwrite.token = token_a;
    overwrite.record_id = ride_id;
    overwrite.gamertag = "LegacyOwner";
    overwrite.files = {{7, 7, 7}};
    std::string log;
    rmr::Store store(dir);
    Check(store.Open(&error), "reopen store without a pin row");
    const auto reply = store.Handle(overwrite, &log);
    Check(reply.err == rmr::kOk && log.find("legacy owner pinned") != std::string::npos,
          "legacy owner first write succeeds and pins as legacy");
    Check(SqlInt(dir, "SELECT legacy FROM owner_pins WHERE owner = ?;", owner_hex) == 1,
          "legacy pin is marked legacy");
  }
  {
    // Corrupt pin row: writes are refused and reads still work.
    SqlExec(dir, "UPDATE owner_pins SET token_hash = X'00' WHERE owner = '" +
                     owner_hex + "';");
    rmr::Store store(dir);
    Check(store.Open(&error), "open store with a corrupt pin row");
    rmr::Request userdata;
    userdata.op = rmr::Op::kUserData;
    userdata.token = token_a;
    userdata.record_id = ride_id;
    userdata.userdata = {2, 3};
    std::string log;
    const auto refused = store.Handle(userdata, &log);
    Check(refused.err == rmr::kUnknown && log.find("corrupt owner pin") != std::string::npos,
          "a corrupt pin row fails closed on writes");
    rmr::Request read;
    read.op = rmr::Op::kByOwner;
    read.owner = owner_a;
    read.count = 1;
    const auto got = store.Handle(read);
    Check(got.records.size() == 1 && got.records[0].gamertag == "LegacyOwner",
          "reads still work with a corrupt pin row");
  }
  {
    // New ride without a matching pin: after the ride is gone but the owner
    // pin remains (for example an admin delete), a mismatching token cannot
    // create a new ride.
    const fs::path newdir = root / "new-ride";
    rmr::Store store(newdir);
    Check(store.Open(&error), "open store for the new-ride pin check");
    Check(store.Handle(UploadTok(token_a, "Pinned")).err == rmr::kOk,
          "seed owner pin for the new-ride check");
    SqlExec(newdir, "DELETE FROM ride_files; DELETE FROM ratings; DELETE FROM records;");
    fs::remove_all(newdir / "files", ec);
    fs::create_directories(newdir / "files", ec);
    SqlExecBlob(newdir, "UPDATE owner_pins SET token_hash = ? WHERE owner = ?;", owner_hex,
                ExpectedPin(token_b));
    rmr::Store reopened(newdir);
    Check(reopened.Open(&error), "reopen store for the new-ride pin check");
    std::string log;
    const auto refused = reopened.Handle(UploadTok(token_a, "Forged"), &log);
    Check(refused.err == rmr::kNotAllowed &&
              reopened.record_count() == 0 &&
              fs::is_empty(newdir / "files"),
          "a mismatching token cannot create a new ride");
    Check(log.find("mismatch") != std::string::npos, "new-ride mismatch is logged");
  }
  {
    // Leaderboard writes use the same owner pin: first use pins, a mismatch
    // is refused, and a legacy row pins on first write.
    const fs::path lb_dir = root / "leaderboards";
    rmr::Store store(dir);
    Check(store.Open(&error), "open store for leaderboard pin checks");
    lb::Store boards(lb_dir);
    Check(boards.Open(&error), "open leaderboard store for pin checks");
    lb::Request write;
    write.op = lb::Op::kWrite;
    write.token = token_b;
    write.gamertag = "Rower";
    write.view = 5;
    write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 7}};
    Check(boards.Handle(write).err == lb::kOk, "seed a leaderboard row before pinning");
    const uint64_t owner_b = rmr::OwnerKeyFromToken(token_b);
    boards.AttachOwnerTokenCheck(
        [&store](uint64_t owner, const rmr::Token& token, bool legacy_row, std::string* log) {
          return store.CheckOwnerToken(owner, token, legacy_row, log);
        });
    boards.AttachOwnerTokenPin(
        [&store](uint64_t owner, const rmr::Token& token, bool legacy_row, std::string* log) {
          return store.PinOwnerToken(owner, token, legacy_row, log);
        });
    std::string lb_log;
    Check(boards.Handle(write, &lb_log).err == lb::kOk &&
              lb_log.find("legacy owner pinned") != std::string::npos,
          "legacy leaderboard row's first write pins it");
    Check(SqlInt(dir, "SELECT legacy FROM owner_pins WHERE owner = ?;", HexOwner(owner_b)) == 1,
          "legacy leaderboard pin is recorded in rmr.sqlite3");
    SqlExecBlob(dir, "UPDATE owner_pins SET token_hash = ? WHERE owner = ?;", HexOwner(owner_b),
                ExpectedPin(token_a));
    lb::Request rewrite = write;
    // Read the row before the refused write so we can compare it after.
    lb::Request row_read;
    row_read.op = lb::Op::kByOwners;
    row_read.view = 5;
    row_read.owners = {owner_b};
    const auto before = boards.Handle(row_read);
    rewrite.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 99}};
    std::string mismatch_log;
    const auto refused = boards.Handle(rewrite, &mismatch_log);
    Check(refused.err == lb::kNotAllowed &&
              mismatch_log.find("mismatch") != std::string::npos,
          "leaderboard write with a mismatching token is refused");
    const auto after = boards.Handle(row_read);
    Check(before.rows.size() == 1 && after.rows.size() == 1 &&
              before.rows[0].rating == after.rows[0].rating,
          "refused leaderboard write leaves the row unchanged");
    Check(SqlText(dir, "SELECT COUNT(*) FROM owner_pins WHERE owner = ?;",
                  HexOwner(owner_b)) == "1" &&
              !fs::exists(dir / "owner_pins.db"),
          "leaderboard pin lives in the SQLite store, not a sidecar file");
  }
  fs::remove_all(root, ec);
}

void TestLeaderboardRefusedWritesLeaveNoPin() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_lbpin_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  auto write_req = [](uint8_t token, uint32_t view, const char* tag, int64_t rating = 10) {
    lb::Request r;
    r.op = lb::Op::kWrite;
    r.token = Tok(token);
    r.gamertag = tag;
    r.view = view;
    r.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, rating}};
    return r;
  };
  auto attach = [](rmr::Store& store, lb::Store& boards) {
    boards.AttachOwnerTokenCheck(
        [&store](uint64_t owner, const rmr::Token& token, bool legacy_row, std::string* log) {
          return store.CheckOwnerToken(owner, token, legacy_row, log);
        });
    boards.AttachOwnerTokenPin(
        [&store](uint64_t owner, const rmr::Token& token, bool legacy_row, std::string* log) {
          return store.PinOwnerToken(owner, token, legacy_row, log);
        });
  };
  auto pin_count = [](const fs::path& rmr_dir) {
    return SqlText(rmr_dir, "SELECT COUNT(*) FROM owner_pins;");
  };

  {
    const fs::path rmr_dir = root / "invalid" / "rmr";
    const fs::path lb_dir = root / "invalid" / "lb";
    rmr::Store store(rmr_dir);
    lb::Store boards(lb_dir);
    Check(store.Open(&error) && boards.Open(&error),
          "open stores for refused leaderboard write pin checks");
    attach(store, boards);
    lb::Request bad_view = write_req(0x21, 0, "BadView");
    Check(boards.Handle(bad_view).err == lb::kInvalidArgs && pin_count(rmr_dir) == "0",
          "an invalid leaderboard view leaves no owner pin");
    lb::Request bad_columns = write_req(0x21, 5, "BadColumns");
    bad_columns.columns.clear();
    Check(boards.Handle(bad_columns).err == lb::kInvalidArgs && pin_count(rmr_dir) == "0",
          "missing leaderboard columns leave no owner pin");
    const rmr::Token pinned_token = Tok(0x22);
    const uint64_t pinned_owner = rmr::OwnerKeyFromToken(pinned_token);
    Check(boards.Handle(write_req(0x22, 5, "Pinned"), nullptr, "203.0.113.50").err == lb::kOk &&
              pin_count(rmr_dir) == "1" &&
              SqlInt(rmr_dir, "SELECT COUNT(*) FROM owner_pins WHERE owner = ?;",
                     HexOwner(pinned_owner)) == 1,
          "an accepted leaderboard write pins the new token");
    SqlExecBlob(rmr_dir, "UPDATE owner_pins SET token_hash = ? WHERE owner = ?;",
                HexOwner(pinned_owner), ExpectedPin(Tok(0x23)));
    lb::Request read;
    read.op = lb::Op::kByOwners;
    read.view = 5;
    read.owners = {pinned_owner};
    const auto before = boards.Handle(read);
    lb::Request forged = write_req(0x22, 5, "Forged", 99);
    std::string forged_log;
    const auto refused = boards.Handle(forged, &forged_log);
    const auto after = boards.Handle(read);
    Check(refused.err == lb::kNotAllowed &&
              forged_log.find("mismatch") != std::string::npos &&
              before.rows.size() == 1 && after.rows.size() == 1 &&
              before.rows[0].rating == after.rows[0].rating &&
              pin_count(rmr_dir) == "1",
          "a forged token for a pinned owner is refused before the leaderboard lock");
  }
  {
    const fs::path rmr_dir = root / "new-row-cap" / "rmr";
    const fs::path lb_dir = root / "new-row-cap" / "lb";
    lb::Store boards(lb_dir);
    lb::Store::Limits limits;
    limits.new_rows_per_address_day = 1;
    boards.SetLimits(limits);
    rmr::Store store(rmr_dir);
    Check(store.Open(&error) && boards.Open(&error),
          "open stores for the new-row cap pin check");
    attach(store, boards);
    const std::string address = "203.0.113.50";
    Check(boards.Handle(write_req(0x31, 1, "First"), nullptr, address).err == lb::kOk &&
              pin_count(rmr_dir) == "1",
          "the first new leaderboard row pins its token");
    Check(boards.Handle(write_req(0x32, 1, "Second"), nullptr, address).err == lb::kNotAllowed &&
              pin_count(rmr_dir) == "1" &&
              SqlInt(rmr_dir, "SELECT COUNT(*) FROM owner_pins WHERE owner = ?;",
                     HexOwner(rmr::OwnerKeyFromToken(Tok(0x32)))) == 0,
          "a write refused by the daily new-row cap leaves no owner pin");
  }
  {
    const fs::path rmr_dir = root / "row-cap" / "rmr";
    const fs::path lb_dir = root / "row-cap" / "lb";
    lb::Store boards(lb_dir);
    lb::Store::Limits limits;
    limits.new_rows_per_address_day = 0;
    limits.max_rows = 1;
    boards.SetLimits(limits);
    rmr::Store store(rmr_dir);
    Check(store.Open(&error) && boards.Open(&error),
          "open stores for the row quota pin check");
    attach(store, boards);
    Check(boards.Handle(write_req(0x41, 1, "Row"), nullptr, "203.0.113.51").err == lb::kOk &&
              pin_count(rmr_dir) == "1",
          "seed one leaderboard row at the row cap");
    Check(boards.Handle(write_req(0x42, 1, "OverRow"), nullptr, "203.0.113.51").err ==
                  lb::kNotAllowed &&
              pin_count(rmr_dir) == "1",
          "a write refused by the row quota leaves no owner pin");
  }
  {
    const fs::path rmr_dir = root / "view-cap" / "rmr";
    const fs::path lb_dir = root / "view-cap" / "lb";
    lb::Store boards(lb_dir);
    lb::Store::Limits limits;
    limits.new_rows_per_address_day = 0;
    limits.max_views = 1;
    boards.SetLimits(limits);
    rmr::Store store(rmr_dir);
    Check(store.Open(&error) && boards.Open(&error),
          "open stores for the view quota pin check");
    attach(store, boards);
    Check(boards.Handle(write_req(0x51, 1, "View"), nullptr, "203.0.113.52").err == lb::kOk &&
              pin_count(rmr_dir) == "1",
          "seed one leaderboard view at the view cap");
    Check(boards.Handle(write_req(0x52, 2, "OverView"), nullptr, "203.0.113.52").err ==
                  lb::kNotAllowed &&
              pin_count(rmr_dir) == "1",
          "a write refused by the view quota leaves no owner pin");
  }
  {
    const fs::path rmr_dir = root / "byte-cap" / "rmr";
    const fs::path lb_dir = root / "byte-cap" / "lb";
    lb::Store boards(lb_dir);
    lb::Store::Limits limits;
    limits.new_rows_per_address_day = 0;
    limits.max_bytes = 36;
    boards.SetLimits(limits);
    rmr::Store store(rmr_dir);
    Check(store.Open(&error) && boards.Open(&error),
          "open stores for the byte quota pin check");
    attach(store, boards);
    Check(boards.Handle(write_req(0x61, 1, "A"), nullptr, "203.0.113.53").err == lb::kOk &&
              pin_count(rmr_dir) == "1",
          "seed one leaderboard row at the byte cap");
    Check(boards.Handle(write_req(0x62, 1, "B"), nullptr, "203.0.113.53").err == lb::kNotAllowed &&
              pin_count(rmr_dir) == "1",
          "a write refused by the byte quota leaves no owner pin");
  }
  fs::remove_all(root, ec);
}

void TestRmrQuotasAndClock() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_quota_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  {
    const fs::path dir = root / "rides";
    rmr::Store store(dir);
    rmr::Store::Limits limits;
    limits.max_rides = 2;
    limits.max_ride_bytes = 1000;
    store.SetLimits(limits);
    Check(store.Open(&error), "open store for the ride count cap");
    Check(store.Handle(UploadTok(Tok(1), "One", std::vector<uint8_t>(20, 1))).err == rmr::kOk &&
              store.usage().rides == 1 && store.usage().ride_bytes == 20,
          "first ride within the count cap is stored");
    Check(store.Handle(UploadTok(Tok(2), "Two", std::vector<uint8_t>(20, 2))).err == rmr::kOk &&
              store.usage().rides == 2 && store.usage().ride_bytes == 40,
          "second ride reaches the count cap");
    const auto files_before = std::distance(fs::directory_iterator(dir / "files"),
                                            fs::directory_iterator());
    std::string log;
    const auto refused = store.Handle(UploadTok(Tok(3), "Three",
                                                std::vector<uint8_t>(20, 3)), &log);
    Check(refused.err == rmr::kNotAllowed && store.usage().rides == 2 &&
              store.record_count() == 2 &&
              std::distance(fs::directory_iterator(dir / "files"), fs::directory_iterator()) ==
                  files_before &&
              log.find("quota") != std::string::npos,
          "ride count cap refuses before writing a row or a file");
    Check(store.usage().quota_alert, "usage at the ride count cap reports the 85% alert");
  }
  {
    const fs::path dir = root / "bytes";
    rmr::Store store(dir);
    rmr::Store::Limits limits;
    limits.max_ride_bytes = 45;
    store.SetLimits(limits);
    Check(store.Open(&error), "open store for the byte cap");
    Check(store.Handle(UploadTok(Tok(1), "A", std::vector<uint8_t>(20, 1))).err == rmr::kOk &&
              store.Handle(UploadTok(Tok(2), "B", std::vector<uint8_t>(20, 2))).err == rmr::kOk,
          "two rides fit below the byte cap");
    Check(store.Handle(UploadTok(Tok(3), "C", std::vector<uint8_t>(6, 3))).err == rmr::kNotAllowed &&
              store.usage().ride_bytes == 40 && store.record_count() == 2,
          "byte cap refuses an upload that would cross it");
    Check(store.Handle(UploadTok(Tok(3), "C", std::vector<uint8_t>(5, 3))).err == rmr::kOk &&
              store.usage().ride_bytes == 45 && store.record_count() == 3,
          "an upload at the exact byte cap is accepted");
    // Overwrite accounting: replace 20 bytes with 10 in the 45-byte store.
    rmr::Request over;
    over.op = rmr::Op::kOverwrite;
    over.token = Tok(1);
    over.gamertag = "A2";
    over.files = {std::vector<uint8_t>(10, 9)};
    Check(store.Handle(over).err == rmr::kOk && store.usage().ride_bytes == 35,
          "overwrite subtracts the replaced ride's file bytes");
    rmr::Request too_big = over;
    too_big.files = {std::vector<uint8_t>(21, 9)};
    Check(store.Handle(too_big).err == rmr::kNotAllowed &&
              store.usage().ride_bytes == 35,
          "overwrite crossing the byte cap is refused");
  }
  {
    const fs::path dir = root / "alert";
    rmr::Store store(dir);
    rmr::Store::Limits limits;
    limits.max_ride_bytes = 100;
    limits.quota_alert_percent = 85;
    store.SetLimits(limits);
    Check(store.Open(&error), "open store for the 85% alert boundary");
    Check(store.Handle(UploadTok(Tok(1), "A", std::vector<uint8_t>(84, 1))).err == rmr::kOk &&
              !store.usage().quota_alert,
          "usage below the 85% byte threshold does not alert");
    Check(store.Handle(UploadTok(Tok(2), "B", std::vector<uint8_t>(1, 2))).err == rmr::kOk &&
              store.usage().ride_bytes == 85 && store.usage().quota_alert,
          "usage at 85% of the byte cap alerts");
  }
  {
    const fs::path dir = root / "daily";
    rmr::Store::Limits limits;
    limits.new_rides_per_address_day = 2;
    limits.writes_per_address_day = 4;
    int64_t now = 1767225600;  // 2026-01-01T00:00:00Z
    const std::string addr = "203.0.113.9";
    {
      rmr::Store store(dir);
      store.SetLimits(limits);
      store.SetClock([&]{ return now; });
      Check(store.Open(&error), "open store for the per-address day limits");
      Check(store.Handle(UploadTok(Tok(1), "A", {1}), nullptr, addr).err == rmr::kOk &&
                store.Handle(UploadTok(Tok(2), "B", {2}), nullptr, addr).err == rmr::kOk,
            "two new rides from one address on one day pass");
      Check(store.Handle(UploadTok(Tok(3), "C", {3}), nullptr, addr).err == rmr::kNotAllowed &&
                store.record_count() == 2,
            "the address new-ride cap refuses the next new ride");
      rmr::Request overwrite;
      overwrite.op = rmr::Op::kOverwrite;
      overwrite.token = Tok(1);
      overwrite.gamertag = "A2";
      overwrite.files = {{4}};
      Check(store.Handle(overwrite, nullptr, addr).err == rmr::kOk,
            "overwriting the first ride counts as a write");
      rmr::Request userdata;
      userdata.op = rmr::Op::kUserData;
      userdata.token = Tok(1);
      userdata.userdata = {5};
      userdata.record_id = rmr::kIdTag | 1;
      Check(store.Handle(userdata, nullptr, addr).err == rmr::kOk,
            "the fourth write from the address passes");
      std::string log;
      const auto refused = store.Handle(overwrite, &log, addr);
      Check(refused.err == rmr::kNotAllowed && log.find("daily write") != std::string::npos &&
                store.record_count() == 2,
            "the address write cap refuses the next write");
    }
    {
      // Accounting survives a restart; the same day still refuses.
      rmr::Store store(dir);
      store.SetLimits(limits);
      store.SetClock([&]{ return now; });
      Check(store.Open(&error), "reopen store for persisted daily counters");
      rmr::Request overwrite;
      overwrite.op = rmr::Op::kOverwrite;
      overwrite.token = Tok(1);
      overwrite.gamertag = "A3";
      overwrite.files = {{6}};
      Check(store.Handle(overwrite, nullptr, addr).err == rmr::kNotAllowed,
            "per-address write accounting survives a restart");
    }
    {
      now += 86400;
      rmr::Store store(dir);
      store.SetLimits(limits);
      store.SetClock([&]{ return now; });
      Check(store.Open(&error), "reopen store after the UTC day rolls over");
      rmr::Request overwrite;
      overwrite.op = rmr::Op::kOverwrite;
      overwrite.token = Tok(1);
      overwrite.gamertag = "A4";
      overwrite.files = {{7}};
      Check(store.Handle(overwrite, nullptr, addr).err == rmr::kOk,
            "the per-address limits roll over on the next UTC day");
      Check(store.Handle(UploadTok(Tok(4), "D", {8}), nullptr, addr).err == rmr::kOk,
            "new rides are allowed again on the next day");
    }
  }
  fs::remove_all(root, ec);
}

void TestAdminRideDeleteRestore() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_admin_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  const fs::path dir = root / "rides";
  std::string error;
  const rmr::Token token_a = Tok(0x33);
  const rmr::Token token_b = Tok(0x44);
  uint32_t ride_id = 0;
  std::vector<uint8_t> car_bytes(12, 0x55);
  std::vector<uint8_t> photo_bytes = {0xFF, 0xD8, 1, 2, 3, 4};
  uint32_t car_id = 0;
  uint32_t photo_id = 0;
  {
    rmr::Store store(dir);
    Check(store.Open(&error), "open store for admin ride tests");
    rmr::Request upload = UploadTok(token_a, "AdminRide", car_bytes);
    upload.files.push_back(photo_bytes);
    std::string log;
    const auto reply = store.Handle(upload, &log);
    Check(reply.err == rmr::kOk && reply.records.size() == 1,
          "upload a ride with a photo before admin delete");
    ride_id = reply.records[0].id;
    car_id = reply.records[0].file_ids[0];
    photo_id = reply.records[0].file_ids[1];
    rmr::Request rate;
    rate.op = rmr::Op::kRate;
    rate.token = token_b;
    rate.record_id = ride_id;
    rate.rating = 9;
    Check(store.Handle(rate).err == rmr::kOk, "rate the ride before admin delete");
    Check(store.usage().rides == 1 && store.usage().ride_bytes == car_bytes.size() + photo_bytes.size(),
          "usage counts the ride files before delete");
    std::string deleted_log;
    Check(store.AdminDeleteRide(ride_id, &deleted_log) &&
              deleted_log.find("deleted ride") != std::string::npos,
          "admin delete removes the ride");
    Check(store.record_count() == 0 && store.usage().ride_bytes == 0,
          "admin delete clears the ride count and byte usage");
    Check(!fs::exists(dir / "files" / "52000001.car") &&
              !fs::exists(dir / "files" / "52000002.jpg") &&
              fs::exists(dir / "deleted" / "files" / "52000001.car") &&
              fs::exists(dir / "deleted" / "files" / "52000002.jpg"),
          "admin delete moves the record's files into the deleted folder");
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = car_id;
    Check(store.Handle(download).err == rmr::kFileNotFound,
          "a deleted ride file is no longer downloadable");
    rmr::Request read;
    read.op = rmr::Op::kByOwner;
    read.owner = rmr::OwnerKeyFromToken(token_a);
    read.count = 1;
    Check(store.Handle(read).records.empty(), "a deleted ride is absent from owner reads");
    Check(SqlText(dir, "SELECT COUNT(*) FROM owner_pins WHERE owner = ?;",
                  HexOwner(rmr::OwnerKeyFromToken(token_a))) == "1",
          "admin delete keeps the owner pin");
    Check(!store.AdminDeleteRide(ride_id, &deleted_log),
          "deleting an already deleted ride is refused");
  }
  {
    rmr::Store store(dir);
    Check(store.Open(&error), "reopen store with a deleted ride");
    Check(store.record_count() == 0, "deleted ride stays archived across restart");
    std::string restored_log;
    Check(store.AdminRestoreRide(ride_id, &restored_log) &&
              restored_log.find("restored ride") != std::string::npos,
          "admin restore brings the ride back after restart");
    Check(store.record_count() == 1 && store.usage().rides == 1 &&
              store.usage().ride_bytes == car_bytes.size() + photo_bytes.size(),
          "admin restore restores the ride count and byte usage");
    rmr::Request read;
    read.op = rmr::Op::kByOwner;
    read.owner = rmr::OwnerKeyFromToken(token_a);
    read.count = 1;
    const auto ride = store.Handle(read);
    Check(ride.records.size() == 1 && ride.records[0].id == ride_id &&
              ride.records[0].gamertag == "AdminRide" &&
              ride.records[0].file_ids[0] == car_id &&
              ride.records[0].file_ids[1] == photo_id &&
              ride.records[0].num_ratings == 1 && ride.records[0].average == 9.0f,
          "admin restore preserves record fields, file ids and ratings");
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.file_id = car_id;
    Check(store.Handle(download).data == car_bytes, "restored car file downloads");
    download.file_id = photo_id;
    Check(store.Handle(download).data == photo_bytes, "restored photo file downloads");
    Check(fs::exists(dir / "files" / "52000001.car") &&
              !fs::exists(dir / "deleted" / "files" / "52000001.car"),
          "admin restore moves files back to the active folder");
    Check(!store.AdminRestoreRide(ride_id, &restored_log),
          "restoring an already active ride is refused");
    Check(!store.AdminDeleteRide(0x52009999u, &restored_log),
          "deleting an unknown ride is refused");
  }
  fs::remove_all(root, ec);
}

void TestLeaderboardCapsAndAdmin() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_lb_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  auto write_req = [](uint8_t token, uint32_t view, const char* tag, int64_t rating) {
    lb::Request r;
    r.op = lb::Op::kWrite;
    r.token = Tok(token);
    r.view = view;
    r.gamertag = tag;
    r.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, rating}};
    return r;
  };
  {
    const fs::path dir = root / "views";
    lb::Store store(dir);
    lb::Store::Limits limits;
    limits.max_views = 1;
    limits.max_rows = 1000;
    limits.max_bytes = 100000;
    store.SetLimits(limits);
    Check(store.Open(&error), "open leaderboard store for the view cap");
    Check(store.Handle(write_req(1, 1, "A", 5)).err == lb::kOk &&
              store.Handle(write_req(2, 2, "B", 5)).err == lb::kNotAllowed,
          "leaderboard view cap refuses a new view");
    Check(store.usage().views == 1 && store.usage().rows == 1,
          "refused new view leaves the view and row counts");
  }
  {
    const fs::path dir = root / "rows";
    lb::Store store(dir);
    lb::Store::Limits limits;
    limits.max_views = 10;
    limits.max_rows = 2;
    limits.max_bytes = 100000;
    store.SetLimits(limits);
    Check(store.Open(&error), "open leaderboard store for the row cap");
    Check(store.Handle(write_req(1, 1, "A", 5)).err == lb::kOk &&
              store.Handle(write_req(2, 1, "B", 5)).err == lb::kOk,
          "two leaderboard rows fill the row cap");
    std::string log;
    const auto refused = store.Handle(write_req(3, 2, "C", 5), &log);
    Check(refused.err == lb::kNotAllowed && log.find("row quota") != std::string::npos &&
              store.usage().rows == 2 && store.usage().views == 1,
          "leaderboard row cap refuses a new row");
    Check(store.Handle(write_req(1, 1, "A2", 7)).err == lb::kOk,
          "an existing row can still be updated at the row cap");
  }
  {
    const fs::path dir = root / "bytes";
    lb::Store store(dir);
    lb::Store::Limits limits;
    limits.max_views = 10;
    limits.max_rows = 100;
    limits.max_bytes = 36;  // RowBytes: 24 + tag(1) + one cell(11)
    store.SetLimits(limits);
    Check(store.Open(&error), "open leaderboard store for the byte cap");
    Check(store.Handle(write_req(1, 1, "A", 5)).err == lb::kOk &&
              store.usage().bytes == 36,
          "a row at the exact leaderboard byte cap is accepted");
    std::string log;
    const auto refused = store.Handle(write_req(2, 1, "A", 5), &log);
    Check(refused.err == lb::kNotAllowed && log.find("byte quota") != std::string::npos &&
              store.usage().rows == 1 && store.usage().bytes == 36,
          "leaderboard byte cap refuses another row");
    lb::Request add_cell = write_req(1, 1, "A", 5);
    add_cell.columns.push_back({10, lb::kTypeInt64, lb::kAggLast, 1});
    Check(store.Handle(add_cell).err == lb::kNotAllowed && store.usage().bytes == 36,
          "leaderboard byte cap refuses a row growing past the cap");
    Check(store.usage().quota_alert, "leaderboard usage reports the 85% alert");
  }
  {
    const fs::path dir = root / "restart";
    lb::Store::Limits limits;
    limits.max_views = 10;
    limits.max_rows = 1;
    limits.max_bytes = 100000;
    {
      lb::Store store(dir);
      store.SetLimits(limits);
      Check(store.Open(&error) &&
                store.Handle(write_req(1, 1, "A", 5)).err == lb::kOk,
            "seed a leaderboard row before the cap restart check");
    }
    {
      lb::Store store(dir);
      store.SetLimits(limits);
      Check(store.Open(&error) && store.usage().rows == 1,
            "leaderboard accounting survives a restart");
      Check(store.Handle(write_req(2, 1, "B", 5)).err == lb::kNotAllowed &&
                store.usage().rows == 1,
            "the leaderboard row cap still holds after a restart");
    }
  }
  {
    const fs::path dir = root / "alert";
    lb::Store store(dir);
    lb::Store::Limits limits;
    limits.max_views = 10;
    limits.max_rows = 20;
    limits.max_bytes = 1000000;
    store.SetLimits(limits);
    Check(store.Open(&error), "open leaderboard store for the 85% alert boundary");
    for (uint8_t i = 1; i <= 17; ++i) {
      const auto reply = store.Handle(write_req(i, 1, "A", 5));
      const bool want = i >= 17;
      Check(reply.err == lb::kOk && store.usage().quota_alert == want,
            i == 16 ? "leaderboard usage below 85% does not alert"
                    : (i == 17 ? "leaderboard usage at 85% alerts" : "leaderboard rows under the alert boundary"));
    }
  }
  {
    const fs::path dir = root / "admin";
    lb::Store store(dir);
    Check(store.Open(&error), "open leaderboard store for admin tests");
    lb::Request write = write_req(7, 5, "Rower", 42);
    write.columns.push_back({10, lb::kTypeInt64, lb::kAggLast, -3});
    Check(store.Handle(write).err == lb::kOk, "write a leaderboard row for admin delete");
    const uint64_t owner = rmr::OwnerKeyFromToken(Tok(7));
    const auto usage_before = store.usage();
    std::string log;
    Check(store.AdminDeleteRow(5, owner, &log) &&
              log.find("deleted leaderboard row") != std::string::npos,
          "admin delete removes a leaderboard row");
    lb::Request read;
    read.op = lb::Op::kByOwners;
    read.view = 5;
    read.owners = {owner};
    Check(store.Handle(read).rows.empty() && store.usage().rows == 0 &&
              store.usage().views == 0,
          "deleted leaderboard row is absent and accounting drops");
    Check(!store.AdminDeleteRow(5, owner, &log),
          "deleting an absent leaderboard row is refused");
    {
      lb::Store reopened(dir);
      Check(reopened.Open(&error), "reopen leaderboard store with a deleted row");
      Check(reopened.usage().rows == 0, "deleted leaderboard row stays archived");
      Check(reopened.AdminRestoreRow(5, owner, &log) &&
                log.find("restored leaderboard row") != std::string::npos,
            "admin restore brings the leaderboard row back after restart");
      const auto rows = reopened.Handle(read);
      Check(rows.rows.size() == 1 && rows.rows[0].gamertag == "Rower" &&
                rows.rows[0].rating == 42 && rows.rows[0].columns.size() == 2 &&
                reopened.usage().bytes == usage_before.bytes,
            "admin restore preserves the leaderboard row fields and cells");
      Check(!reopened.AdminRestoreRow(5, owner, &log),
            "restoring an active leaderboard row is refused");
    }
  }
  fs::remove_all(root, ec);
}

void TestOldClientEncodingRefusals() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_wire_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  {
    rmr::Store store(root / "rmr");
    rmr::Store::Limits limits;
    limits.max_rides = 1;
    store.SetLimits(limits);
    Check(store.Open(&error), "open store for old RMR wire encoding");
    const rmr::Request first = UploadTok(Tok(9), "OldClient", {1, 2, 3});
    const auto first_bytes = rmr::EncodeRequest(first);
    rmr::Response first_reply;
    Check(rmr::DecodeResponse(store.HandleWire(first_bytes), first_reply),
          "the old-client upload reply decodes");
    Check(first_reply.err == rmr::kOk && first_reply.records.size() == 1,
          "an old-client encoded upload is accepted");
    const auto refused_bytes = store.HandleWire(
        rmr::EncodeRequest(UploadTok(Tok(8), "Second", {4, 5, 6})));
    rmr::Response refused;
    Check(rmr::DecodeResponse(refused_bytes, refused) &&
              refused.err == rmr::kNotAllowed && refused.records.empty(),
          "a quota refusal keeps the old RMR wire encoding and decodes as an error");
  }
  {
    lb::Store store(root / "lb");
    lb::Store::Limits limits;
    limits.max_views = 1;
    store.SetLimits(limits);
    Check(store.Open(&error), "open leaderboard store for old wire encoding");
    lb::Request write;
    write.op = lb::Op::kWrite;
    write.token = Tok(9);
    write.gamertag = "OldClient";
    write.view = 1;
    write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 3}};
    lb::Response ok;
    Check(lb::DecodeResponse(store.HandleWire(lb::EncodeRequest(write)), ok) &&
              ok.err == lb::kOk,
          "an old-client encoded leaderboard write is accepted");
    lb::Request other = write;
    other.view = 2;
    lb::Response refused;
    Check(lb::DecodeResponse(store.HandleWire(lb::EncodeRequest(other)), refused) &&
              refused.err == lb::kNotAllowed,
          "a leaderboard quota refusal keeps the old wire encoding");
  }
  fs::remove_all(root, ec);
}

void TestLegacyFixturesAndSchemaMigration() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_legacy_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  const fs::path fixtures = fs::path(__FILE__).parent_path() / "rate_my_ride" / "fixtures" /
                            "rmr_legacy" / "primary";
  const fs::path legacy = root / "legacy";
  fs::copy(fixtures, legacy, fs::copy_options::recursive, ec);
  {
    rmr::Store store(legacy);
    Check(store.Open(&error) && store.record_count() == 2,
          "old Rate My Ride fixture still imports with the pin table");
    Check(SqlText(legacy, "SELECT COUNT(*) FROM owner_pins;") == "0",
          "old rows import without a pin row");
    rmr::Request overwrite;
    overwrite.op = rmr::Op::kOverwrite;
    overwrite.token[0] = 1;
    overwrite.gamertag = "OldTimer2";
    overwrite.files = {{7, 7, 7}};
    std::string log;
    Check(store.Handle(overwrite, &log).err == rmr::kOk &&
              log.find("legacy owner pinned") != std::string::npos,
          "the first write to an old fixture ride pins it as legacy");
    Check(SqlInt(legacy, "SELECT legacy FROM owner_pins WHERE owner = ?;",
                 HexOwner(rmr::OwnerKeyFromToken(overwrite.token))) == 1,
          "old fixture first write records a legacy pin");
  }
  const fs::path old_sqlite = root / "old-sqlite";
  {
    rmr::Store store(old_sqlite);
    Check(store.Open(&error), "create an SQLite store before the schema addition");
    Check(store.Handle(UploadTok(Tok(5), "BeforeSchema", {1})).err == rmr::kOk,
          "seed a ride in the pre-pin SQLite store");
  }
  {
    SqliteDb db;
    Check(db.Open(old_sqlite / "rmr.sqlite3", true, &error), "open the pre-pin SQLite file");
    Check(db.Exec("DROP TABLE owner_pins; DROP TABLE address_daily;", &error),
          "drop the new tables to model an older SQLite database");
  }
  {
    rmr::Store store(old_sqlite);
    Check(store.Open(&error) && store.record_count() == 1,
          "an SQLite database from before the schema addition still opens");
    Check(SqlText(old_sqlite, "SELECT COUNT(*) FROM owner_pins;") == "0",
          "opening an older SQLite database adds an empty pin table");
    Check(store.Handle(UploadTok(Tok(6), "AfterSchema", {2})).err == rmr::kOk,
          "writes work after the schema addition on an older database");
  }
  const fs::path old_pins = root / "old-pins-schema";
  fs::copy(old_sqlite, old_pins, fs::copy_options::recursive, ec);
  {
    SqliteDb db;
    Check(db.Open(old_pins / "rmr.sqlite3", true, &error) &&
              db.Exec("DROP TABLE owner_pins;"
                      "CREATE TABLE owner_pins (owner TEXT PRIMARY KEY, token_hash BLOB NOT NULL,"
                      " pinned_at INTEGER NOT NULL, legacy INTEGER NOT NULL);"
                      "INSERT INTO owner_pins VALUES"
                      " ('18E4C2F3B08D5444', zeroblob(32), 123, 0);",
                      &error),
          "model an owner_pins table before the token_key column");
  }
  {
    rmr::Store store(old_pins);
    Check(store.Open(&error),
          "an owner_pins table from before token_key migrates on open");
    Check(SqlText(old_pins, "SELECT token_key FROM owner_pins WHERE owner = "
                            "'18E4C2F3B08D5444';").empty(),
          "the owner pin migration adds an empty token_key");
    std::string key = "stale";
    std::string log;
    Check(!store.AdminPinKeyHex(0x18E4C2F3B08D5444ull, &key, &log) && key.empty() &&
              log.find("has no key hex") != std::string::npos,
          "an old pin without a stored key asks for clear-pin and a new write");
  }
  const fs::path old_daily = root / "old-daily-schema";
  {
    rmr::Store store(old_daily);
    Check(store.Open(&error), "create an RMR store before the address ratings column");
  }
  {
    SqliteDb db;
    const int64_t now = 1767225600;
    const int64_t day = now / 86400;
    Check(db.Open(old_daily / "rmr.sqlite3", true, &error) &&
              db.Exec(("DROP TABLE address_daily; CREATE TABLE address_daily ("
                       "address TEXT NOT NULL, day INTEGER NOT NULL, new_rides INTEGER NOT NULL,"
                       " writes INTEGER NOT NULL, PRIMARY KEY(address, day));"
                       "INSERT INTO address_daily VALUES ('203.0.113.9', " +
                       std::to_string(day) + ", 2, 3);").c_str(),
                      &error),
          "model an older address_daily table without the ratings column");
  }
  {
    rmr::Store store(old_daily);
    store.SetClock([] { return 1767225600; });
    Check(store.Open(&error), "an older address_daily table migrates on open");
    Check(SqlText(old_daily,
                  "SELECT writes FROM address_daily WHERE address = '203.0.113.9';") == "3" &&
              SqlText(old_daily,
                      "SELECT ratings FROM address_daily WHERE address = '203.0.113.9';") == "0",
          "the address ratings migration keeps old counters and adds zero ratings");
  }
  const fs::path lb_fixtures = fs::path(__FILE__).parent_path() / "leaderboards" / "fixtures" /
                               "lb_legacy" / "primary";
  const fs::path lb_legacy = root / "lb-legacy";
  fs::copy(lb_fixtures, lb_legacy, fs::copy_options::recursive, ec);
  {
    lb::Store boards(lb_legacy);
    Check(boards.Open(&error) && boards.usage().rows == 5,
          "old leaderboard fixture still imports with the archive tables");
  }
  fs::remove_all(root, ec);
}

void TestRatingPin() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_ratepin_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  const fs::path dir = root / "rmr";
  std::string error;
  rmr::Store store(dir);
  Check(store.Open(&error), "open store for rating pin test");
  const rmr::Token victim = Tok(0x91);
  const rmr::Token rater = Tok(0x92);
  const rmr::Token other = Tok(0x93);
  const auto uploaded = store.Handle(UploadTok(victim, "Victim", {1, 2, 3}));
  Check(uploaded.err == rmr::kOk && uploaded.records.size() == 1,
        "upload a ride for the rating pin test");
  const uint32_t ride = uploaded.records.empty() ? 0 : uploaded.records[0].id;
  rmr::Request rate;
  rate.op = rmr::Op::kRate;
  rate.token = rater;
  rate.record_id = ride;
  rate.rating = 9;
  std::string log;
  Check(store.Handle(rate, &log).err == rmr::kOk &&
            log.find("owner pinned") != std::string::npos,
        "first rating pins the rater's owner key");
  const std::string rater_hex = HexOwner(rmr::OwnerKeyFromToken(rater));
  Check(SqlText(dir, "SELECT COUNT(*) FROM owner_pins WHERE owner = ?;", rater_hex) == "1",
        "rating creates an owner pin row");
  SqlExecBlob(dir, "UPDATE owner_pins SET token_hash = ? WHERE owner = ?;", rater_hex,
              ExpectedPin(other));
  rmr::Request forged = rate;
  forged.rating = 1;
  log.clear();
  Check(store.Handle(forged, &log).err == rmr::kNotAllowed &&
            log.find("mismatch") != std::string::npos,
        "a forged rater token is refused by the pin check");
  rmr::Request read;
  read.op = rmr::Op::kByOwner;
  read.owner = rmr::OwnerKeyFromToken(victim);
  read.count = 1;
  const auto rows = store.Handle(read);
  Check(rows.records.size() == 1 && rows.records[0].num_ratings == 1 &&
            rows.records[0].average == 9.0f,
        "a refused forged rating leaves the ride rating unchanged");
  fs::remove_all(root, ec);
}

void TestRatingPurchaseAndWriteCaps() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_caps_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  const fs::path dir = root / "rmr";
  std::string error;
  int64_t now = 1767225600;  // 2026-01-01T00:00:00Z
  const std::string addr_a = "203.0.113.9";
  const std::string addr_b = "198.51.100.9";
  const std::string addr_c = "192.0.2.9";
  const std::string day = std::to_string(now / 86400);
  rmr::Store::Limits limits;
  limits.new_rides_per_address_day = 5;
  limits.writes_per_address_day = 3;
  limits.ratings_per_address_day = 2;
  uint32_t sale_ride = 0;
  {
    rmr::Store store(dir);
    store.SetLimits(limits);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "open store for rating/purchase/write caps");
    Check(store.Handle(UploadTok(Tok(1), "One", {1}), nullptr, addr_a).err == rmr::kOk &&
              store.Handle(UploadTok(Tok(2), "Two", {2}), nullptr, addr_a).err == rmr::kOk,
          "two uploads count as two writes");
    rmr::Request overwrite;
    overwrite.op = rmr::Op::kOverwrite;
    overwrite.token = Tok(1);
    overwrite.gamertag = "One2";
    overwrite.files = {{3}};
    Check(store.Handle(overwrite, nullptr, addr_a).err == rmr::kOk,
          "overwrite counts as the third write");
    rmr::Request owner_data;
    owner_data.op = rmr::Op::kUserData;
    owner_data.token = Tok(1);
    owner_data.record_id = rmr::kIdTag | 1;
    owner_data.userdata = {4};
    std::string log;
    Check(store.Handle(owner_data, &log, addr_a).err == rmr::kNotAllowed &&
              log.find("daily write") != std::string::npos,
          "owner user-data save is refused by the 50-write-style cap");
    for (uint8_t fill : {0x31, 0x32}) {
      rmr::Request rate;
      rate.op = rmr::Op::kRate;
      rate.token = Tok(fill);
      rate.record_id = rmr::kIdTag | 1;
      rate.rating = 8;
      Check(store.Handle(rate, nullptr, addr_a).err == rmr::kOk,
            "ratings pass while the write cap is full");
    }
    rmr::Request rate_refused;
    rate_refused.op = rmr::Op::kRate;
    rate_refused.token = Tok(0x35);
    rate_refused.record_id = rmr::kIdTag | 1;
    rate_refused.rating = 8;
    log.clear();
    Check(store.Handle(rate_refused, &log, addr_a).err == rmr::kNotAllowed &&
              log.find("rating/purchase") != std::string::npos,
          "ratings have their own daily per-address cap");
    Check(SqlText(dir, "SELECT writes FROM address_daily WHERE address = ? AND day = " + day + ";",
                  addr_a) == "3" &&
              SqlText(dir, "SELECT ratings FROM address_daily WHERE address = ? AND day = " +
                               day + ";", addr_a) == "2",
          "ratings do not consume the write counter");

    std::vector<uint8_t> sale(rmr::kUdUsedBytes, 0);
    sale[rmr::kUdForSale + 3] = 1;
    rmr::Request sale_upload;
    sale_upload.op = rmr::Op::kUpload;
    sale_upload.token = Tok(6);
    sale_upload.gamertag = "Seller";
    sale_upload.files = {{1, 2}};
    sale_upload.userdata = sale;
    const auto sale_reply = store.Handle(sale_upload, nullptr, addr_b);
    Check(sale_reply.err == rmr::kOk && sale_reply.records.size() == 1,
          "upload a ride for sale");
    sale_ride = sale_reply.records.empty() ? 0 : sale_reply.records[0].id;
    rmr::Request purchase;
    purchase.op = rmr::Op::kUserData;
    purchase.token = Tok(7);
    purchase.record_id = sale_ride;
    purchase.userdata = {9};
    Check(store.Handle(purchase, nullptr, addr_c).err == rmr::kOk &&
              store.Handle(purchase, nullptr, addr_c).err == rmr::kOk,
          "purchases use the rating/purchase cap, not the write cap");
    log.clear();
    Check(store.Handle(purchase, &log, addr_c).err == rmr::kNotAllowed &&
              log.find("rating/purchase") != std::string::npos,
          "the third purchase from one address is refused");
    Check(SqlText(dir, "SELECT writes FROM address_daily WHERE address = ? AND day = " + day + ";",
                  addr_c) == "0" &&
              SqlText(dir, "SELECT ratings FROM address_daily WHERE address = ? AND day = " +
                               day + ";", addr_c) == "2",
          "purchases count as rating/purchase activity only");
  }
  {
    rmr::Store store(dir);
    store.SetLimits(limits);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "reopen store for persisted rating cap");
    rmr::Request rate_refused;
    rate_refused.op = rmr::Op::kRate;
    rate_refused.token = Tok(0x36);
    rate_refused.record_id = rmr::kIdTag | 1;
    rate_refused.rating = 5;
    Check(store.Handle(rate_refused, nullptr, addr_a).err == rmr::kNotAllowed,
          "the rating/purchase cap survives a restart");
  }
  now += 86400;
  {
    rmr::Store store(dir);
    store.SetLimits(limits);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "reopen store after the rating cap day rolls over");
    rmr::Request rate_ok;
    rate_ok.op = rmr::Op::kRate;
    rate_ok.token = Tok(0x37);
    rate_ok.record_id = rmr::kIdTag | 1;
    rate_ok.rating = 5;
    Check(store.Handle(rate_ok, nullptr, addr_a).err == rmr::kOk,
          "the rating/purchase cap rolls over on the next UTC day");
  }
  fs::remove_all(root, ec);
}

void TestLoweredCapAndClearPin() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_lower_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  const fs::path dir = root / "rmr";
  std::string error;
  rmr::Store store(dir);
  rmr::Store::Limits limits;
  limits.max_ride_bytes = 100;
  store.SetLimits(limits);
  Check(store.Open(&error), "open store for lowered-cap overwrite test");
  const rmr::Token token = Tok(0xA1);
  Check(store.Handle(UploadTok(token, "Big", std::vector<uint8_t>(100, 1))).err == rmr::kOk &&
            store.usage().ride_bytes == 100,
        "upload fills the 100-byte cap");
  limits.max_ride_bytes = 50;
  store.SetLimits(limits);
  rmr::Request overwrite;
  overwrite.op = rmr::Op::kOverwrite;
  overwrite.token = token;
  overwrite.gamertag = "Grow";
  overwrite.files = {std::vector<uint8_t>(120, 2)};
  Check(store.Handle(overwrite).err == rmr::kNotAllowed,
        "over an already lowered cap a growing overwrite is still refused");
  overwrite.gamertag = "Shrink";
  overwrite.files = {std::vector<uint8_t>(40, 3)};
  Check(store.Handle(overwrite).err == rmr::kOk && store.usage().ride_bytes == 40,
        "an overwrite that makes a ride smaller is allowed below a lowered cap");
  overwrite.gamertag = "Same";
  overwrite.files = {std::vector<uint8_t>(40, 4)};
  Check(store.Handle(overwrite).err == rmr::kOk && store.usage().ride_bytes == 40,
        "an overwrite that keeps the same size is allowed below a lowered cap");
  overwrite.gamertag = "GrowMore";
  overwrite.files = {std::vector<uint8_t>(60, 5)};
  Check(store.Handle(overwrite).err == rmr::kNotAllowed && store.usage().ride_bytes == 40,
        "an overwrite that grows past the lowered cap is refused");
  const uint64_t owner = rmr::OwnerKeyFromToken(token);
  const std::string owner_hex = HexOwner(owner);
  std::string log;
  Check(store.AdminClearPin(owner, &log) && log.find("cleared owner pin") != std::string::npos &&
            SqlText(dir, "SELECT COUNT(*) FROM owner_pins WHERE owner = ?;", owner_hex) == "0",
        "admin clear-pin removes one owner pin");
  Check(!store.AdminClearPin(owner, &log) && log.find("not found") != std::string::npos,
        "clear-pin on a missing owner is refused");
  overwrite.gamertag = "Repinned";
  overwrite.files = {std::vector<uint8_t>(30, 6)};
  log.clear();
  Check(store.Handle(overwrite, &log).err == rmr::kOk &&
            log.find("pinned") != std::string::npos &&
            SqlText(dir, "SELECT COUNT(*) FROM owner_pins WHERE owner = ?;", owner_hex) == "1",
        "a write after clear-pin pins the owner again");
  fs::remove_all(root, ec);
}

void TestAddressKeyAndPrune() {
  using larecomp::online::PeerAddressKey;
  Check(PeerAddressKey("203.0.113.9:5555") == "203.0.113.9" &&
            PeerAddressKey("203.0.113.9") == "203.0.113.9" &&
            PeerAddressKey("[2001:db8::1]:5555") == "[2001:db8::1]" &&
            PeerAddressKey("2001:db8::1:5555") == "2001:db8::1:5555" &&
            PeerAddressKey("not-an-ip:123") == "not-an-ip:123" &&
            PeerAddressKey("203.0.113.9:notaport") == "203.0.113.9:notaport" &&
            PeerAddressKey("[2001:db8::1]:notaport") == "[2001:db8::1]:notaport" &&
            PeerAddressKey("[2001:db8::1]") == "[2001:db8::1]",
        "peer address key parses IPv4 and strips a bracketed IPv6 port only");
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_prune_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  int64_t now = 1767225600;
  const int64_t day = now / 86400;
  const fs::path rmr_dir = root / "rmr";
  {
    rmr::Store store(rmr_dir);
    store.SetClock([&] { return now; });
    std::string error;
    Check(store.Open(&error), "create RMR store for address prune test");
  }
  SqlExec(rmr_dir, "INSERT INTO address_daily(address, day, new_rides, writes, ratings)"
                   " VALUES ('old', " + std::to_string(day - 8) + ", 1, 1, 1);");
  SqlExec(rmr_dir, "INSERT INTO address_daily(address, day, new_rides, writes, ratings)"
                   " VALUES ('edge', " + std::to_string(day - 7) + ", 1, 1, 1);");
  SqlExec(rmr_dir, "INSERT INTO address_daily(address, day, new_rides, writes, ratings)"
                   " VALUES ('today', " + std::to_string(day) + ", 1, 1, 1);");
  {
    rmr::Store store(rmr_dir);
    store.SetClock([&] { return now; });
    std::string error;
    Check(store.Open(&error), "reopen RMR store to prune address counters");
    Check(SqlText(rmr_dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'old';") == "0" &&
              SqlText(rmr_dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'edge';") ==
                  "1" &&
              SqlText(rmr_dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'today';") ==
                  "1",
          "RMR address_daily rows older than seven days are pruned");
  }
  const fs::path lb_dir = root / "lb";
  {
    lb::Store store(lb_dir);
    store.SetClock([&] { return now; });
    std::string error;
    Check(store.Open(&error), "create leaderboard store for address prune test");
  }
  LbSqlExec(lb_dir, "INSERT INTO address_daily(address, day, new_rows)"
                    " VALUES ('old', " + std::to_string(day - 8) + ", 1);");
  LbSqlExec(lb_dir, "INSERT INTO address_daily(address, day, new_rows)"
                    " VALUES ('edge', " + std::to_string(day - 7) + ", 1);");
  LbSqlExec(lb_dir, "INSERT INTO address_daily(address, day, new_rows)"
                    " VALUES ('today', " + std::to_string(day) + ", 1);");
  {
    lb::Store store(lb_dir);
    store.SetClock([&] { return now; });
    std::string error;
    Check(store.Open(&error), "reopen leaderboard store to prune address counters");
    Check(LbSqlText(lb_dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'old';") == "0" &&
              LbSqlText(lb_dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'edge';") ==
                  "1" &&
              LbSqlText(lb_dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'today';") ==
                  "1",
          "leaderboard address_daily rows older than seven days are pruned");
  }
  fs::remove_all(root, ec);
}

void TestRunningPruneAndByteTotals() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_running_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  int64_t now = 1767225600;
  const int64_t day = now / 86400;
  {
    const fs::path dir = root / "rmr-day";
    rmr::Store store(dir);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "open RMR store for running day-change prune");
    Check(store.Handle(UploadTok(Tok(1), "Seed", {1}), nullptr, "203.0.113.60").err == rmr::kOk,
          "seed RMR write to set the prune day");
    SqlExec(dir, "INSERT INTO address_daily(address, day, new_rides, writes, ratings)"
                 " VALUES ('old', " + std::to_string(day - 8) + ", 1, 1, 1),"
                 " ('edge', " + std::to_string(day - 7) + ", 1, 1, 1),"
                 " ('today', " + std::to_string(day) + ", 1, 1, 1);");
    now += 86400;
    Check(store.Handle(UploadTok(Tok(2), "Next", {2}), nullptr, "203.0.113.60").err == rmr::kOk &&
              SqlText(dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'old';") == "0" &&
              SqlText(dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'edge';") == "0" &&
              SqlText(dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'today';") == "1",
          "RMR prunes old address rows when the clock crosses a day while running");
  }
  now = 1767225600;
  {
    const fs::path dir = root / "lb-day";
    lb::Store store(dir);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "open leaderboard store for running day-change prune");
    LbSqlExec(dir, "INSERT INTO address_daily(address, day, new_rows)"
                   " VALUES ('old', " + std::to_string(day - 8) + ", 1),"
                   " ('edge', " + std::to_string(day - 7) + ", 1),"
                   " ('today', " + std::to_string(day) + ", 1);");
    now += 86400;
    lb::Request write;
    write.op = lb::Op::kWrite;
    write.token = Tok(1);
    write.gamertag = "Day";
    write.view = 1;
    write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 5}};
    Check(store.Handle(write, nullptr, "203.0.113.61").err == lb::kOk &&
              LbSqlText(dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'old';") == "0" &&
              LbSqlText(dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'edge';") == "0" &&
              LbSqlText(dir, "SELECT COUNT(*) FROM address_daily WHERE address = 'today';") == "1",
          "the leaderboard prunes old address rows on a day change while running");
  }
  auto write_req = [](uint8_t token, uint32_t view, const char* tag, int64_t rating) {
    lb::Request r;
    r.op = lb::Op::kWrite;
    r.token = Tok(token);
    r.gamertag = tag;
    r.view = view;
    r.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, rating}};
    return r;
  };
  auto row_bytes = [](const std::string& tag, size_t cells) {
    return 24 + tag.size() + cells * 11;
  };
  now = 1767225600;
  {
    const fs::path dir = root / "lb-drop-bytes";
    lb::Store store(dir);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "open leaderboard store for drop byte total");
    Check(store.Handle(write_req(1, 1, "A", 5)).err == lb::kOk,
          "write the first row before DropWrittenBefore");
    now += 100;
    Check(store.Handle(write_req(2, 1, "B", 5)).err == lb::kOk &&
              store.usage().bytes == row_bytes("A", 1) + row_bytes("B", 1),
          "seed two rows before DropWrittenBefore");
    const size_t dropped = store.DropWrittenBefore(1, now - 50);
    Check(dropped == 1 && store.usage().bytes == row_bytes("B", 1),
          "running byte total drops the removed row after DropWrittenBefore");
    store.SaveNow();
    lb::Store reopened(dir);
    Check(reopened.Open(&error) && reopened.usage().bytes == row_bytes("B", 1),
          "byte total after DropWrittenBefore matches a reopen");
  }
  now = 1767225600;
  {
    const fs::path dir = root / "lb-failed-save";
    lb::Store store(dir);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "open leaderboard store for failed-save byte total");
    Check(store.Handle(write_req(1, 1, "A", 5)).err == lb::kOk &&
              store.usage().bytes == row_bytes("A", 1),
          "seed one row before a failed leaderboard save");
    lb::Request grow = write_req(1, 1, "LongTag", 9);
    grow.columns.push_back({10, lb::kTypeInt64, lb::kAggLast, 1});
    larecomp::online::SqliteTestFailNextWrite();
    const auto failed = store.Handle(grow);
    larecomp::online::SqliteTestClearWriteFailure();
    lb::Request read;
    read.op = lb::Op::kByOwners;
    read.view = 1;
    read.owners = {rmr::OwnerKeyFromToken(Tok(1))};
    const auto rows = store.Handle(read);
    Check(failed.err == lb::kUnknown && store.usage().bytes == row_bytes("A", 1) &&
              rows.rows.size() == 1 && rows.rows[0].rating == 5,
          "a failed leaderboard save rolls back the row and leaves the byte total unchanged");
  }
  fs::remove_all(root, ec);
}

void TestLeaderboardDailyDeleteAndBytes() {
  auto write_req = [](uint8_t token, uint32_t view, const char* tag, int64_t rating) {
    lb::Request r;
    r.op = lb::Op::kWrite;
    r.token = Tok(token);
    r.view = view;
    r.gamertag = tag;
    r.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, rating}};
    return r;
  };
  auto row_bytes = [](const std::string& tag, size_t cells) {
    return 24 + tag.size() + cells * 11;
  };
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_lbcap_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  int64_t now = 1767225600;
  {
    const fs::path dir = root / "daily";
    lb::Store::Limits limits;
    limits.max_views = 10;
    limits.max_rows = 100;
    limits.max_bytes = 100000;
    limits.new_rows_per_address_day = 2;
    const std::string addr_a = "203.0.113.9";
    const std::string addr_b = "198.51.100.9";
    {
      lb::Store store(dir);
      store.SetLimits(limits);
      store.SetClock([&] { return now; });
      Check(store.Open(&error), "open leaderboard store for daily new-row cap");
      Check(store.Handle(write_req(1, 1, "A", 5), nullptr, addr_a).err == lb::kOk &&
                store.Handle(write_req(2, 1, "B", 5), nullptr, addr_a).err == lb::kOk,
            "two new rows from one address pass the daily new-row cap");
      std::string log;
      Check(store.Handle(write_req(3, 1, "C", 5), &log, addr_a).err == lb::kNotAllowed &&
                log.find("daily new-row") != std::string::npos,
            "the third new row from one address is refused");
      Check(store.Handle(write_req(1, 1, "A2", 7), nullptr, addr_a).err == lb::kOk,
            "updating an existing row does not count as a new row");
      Check(store.Handle(write_req(4, 2, "D", 5), nullptr, addr_b).err == lb::kOk,
            "another address has its own new-row budget");
    }
    {
      lb::Store store(dir);
      store.SetLimits(limits);
      store.SetClock([&] { return now; });
      Check(store.Open(&error), "reopen leaderboard store for persisted new-row cap");
      Check(store.Handle(write_req(5, 1, "E", 5), nullptr, addr_a).err == lb::kNotAllowed,
            "the leaderboard new-row cap survives a restart");
    }
    now += 86400;
    {
      lb::Store store(dir);
      store.SetLimits(limits);
      store.SetClock([&] { return now; });
      Check(store.Open(&error), "reopen leaderboard store after the new-row day rolls over");
      Check(store.Handle(write_req(5, 1, "E", 5), nullptr, addr_a).err == lb::kOk,
            "the leaderboard new-row cap rolls over on the next UTC day");
    }
  }
  now = 1767225600;
  {
    const fs::path dir = root / "bytes";
    lb::Store store(dir);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "open leaderboard store for running byte total");
    Check(store.Handle(write_req(1, 1, "A", 5)).err == lb::kOk &&
              store.usage().bytes == row_bytes("A", 1),
          "running byte total after first write");
    Check(store.Handle(write_req(2, 1, "B", 5)).err == lb::kOk &&
              store.usage().bytes == row_bytes("A", 1) + row_bytes("B", 1),
          "running byte total after second row");
    lb::Request grow = write_req(1, 1, "AA", 6);
    grow.columns.push_back({10, lb::kTypeInt64, lb::kAggLast, 1});
    Check(store.Handle(grow).err == lb::kOk &&
              store.usage().bytes == row_bytes("AA", 2) + row_bytes("B", 1),
          "running byte total after overwrite");
    const uint64_t owner_a = rmr::OwnerKeyFromToken(Tok(1));
    const uint64_t owner_b = rmr::OwnerKeyFromToken(Tok(2));
    Check(store.AdminDeleteRow(1, owner_a) &&
              store.usage().bytes == row_bytes("B", 1),
          "running byte total after delete");
    Check(store.AdminRestoreRow(1, owner_a) &&
              store.usage().bytes == row_bytes("AA", 2) + row_bytes("B", 1),
          "running byte total after restore");
    Check(store.AdminDeleteRow(1, owner_b) &&
              store.usage().bytes == row_bytes("AA", 2),
          "running byte total after a second delete");
    Check(store.AdminRestoreRow(1, owner_b) &&
              store.usage().bytes == row_bytes("AA", 2) + row_bytes("B", 1),
          "running byte total after second restore");
    store.SaveNow();
    const uint64_t expected = row_bytes("AA", 2) + row_bytes("B", 1);
    lb::Store reopened(dir);
    Check(reopened.Open(&error) && reopened.usage().bytes == expected,
          "running byte total matches a full count after reopen");
  }
  {
    const fs::path dir = root / "lowered-bytes";
    lb::Store store(dir);
    lb::Store::Limits limits;
    limits.max_bytes = 36;
    store.SetLimits(limits);
    store.SetClock([&] { return now; });
    Check(store.Open(&error) && store.Handle(write_req(1, 1, "A", 5)).err == lb::kOk &&
              store.usage().bytes == 36,
          "seed a leaderboard row at the byte cap");
    limits.max_bytes = 20;
    store.SetLimits(limits);
    Check(store.Handle(write_req(1, 1, "A", 6)).err == lb::kOk &&
              store.usage().bytes == 36,
          "a leaderboard overwrite that does not grow is allowed below a lowered cap");
    Check(store.Handle(write_req(1, 1, "AA", 7)).err == lb::kNotAllowed &&
              store.usage().bytes == 36,
          "a growing leaderboard overwrite below a lowered cap is refused");
  }
  {
    const fs::path dir = root / "double-delete";
    lb::Store store(dir);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "open leaderboard store for a second delete");
    const uint64_t owner = rmr::OwnerKeyFromToken(Tok(7));
    Check(store.Handle(write_req(7, 5, "First", 42)).err == lb::kOk &&
              store.AdminDeleteRow(5, owner),
          "delete the first archived leaderboard row");
    lb::Request second = write_req(7, 5, "Second", 99);
    second.columns.push_back({10, lb::kTypeInt64, lb::kAggLast, -7});
    Check(store.Handle(second).err == lb::kOk && store.AdminDeleteRow(5, owner),
          "deleting the row posted again replaces the archive entry");
    Check(store.AdminRestoreRow(5, owner),
          "restoring after a second delete brings the newest row back");
    lb::Request read;
    read.op = lb::Op::kByOwners;
    read.view = 5;
    read.owners = {owner};
    const auto rows = store.Handle(read);
    Check(rows.rows.size() == 1 && rows.rows[0].gamertag == "Second" &&
              rows.rows[0].rating == 99 && rows.rows[0].columns.size() == 2 &&
              store.usage().bytes == row_bytes("Second", 2),
          "restore keeps the newest deleted row and its cells");
  }
  fs::remove_all(root, ec);
}

void TestAdminCrashRecovery() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_crash_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  struct SimulatedCrash {};
  auto crash = [] { throw SimulatedCrash{}; };
  {
    // Delete crash seam: files moved to the deleted archive, SQL rolled back.
    const fs::path dir = root / "delete-crash-seam";
    uint32_t ride = 0;
    std::vector<uint8_t> car = {1, 2, 3};
    std::vector<uint8_t> photo = {0xFF, 0xD8, 4, 5};
    {
      rmr::Store store(dir);
      Check(store.Open(&error), "open store for delete crash recovery");
      rmr::Request upload = UploadTok(Tok(0xC1), "CrashDelete", car);
      upload.files.push_back(photo);
      const auto uploaded = store.Handle(upload);
      Check(uploaded.err == rmr::kOk && !uploaded.records.empty(),
            "upload a ride before simulating a delete crash");
      ride = uploaded.records.empty() ? 0 : uploaded.records[0].id;
      rmr::TestRmrAdminCommitHook() = crash;
      bool threw = false;
      try {
        store.AdminDeleteRide(ride);
      } catch (const SimulatedCrash&) {
        threw = true;
      }
      rmr::TestRmrAdminCommitHook() = {};
      Check(threw && fs::exists(dir / "deleted" / "files" / "52000001.car") &&
                fs::exists(dir / "deleted" / "files" / "52000002.jpg") &&
                !fs::exists(dir / "files" / "52000001.car"),
            "the delete crash seam leaves the files archived before commit");
    }
    {
      rmr::Store store(dir);
      Check(store.Open(&error) && store.record_count() == 1,
            "reopen sees the active record after a delete crash");
      Check(store.AdminDeleteRide(ride) && store.record_count() == 0,
            "the next delete finishes the interrupted delete");
      Check(store.AdminRestoreRide(ride) && store.record_count() == 1,
            "restore after the interrupted delete succeeds");
      rmr::Request dl;
      dl.op = rmr::Op::kDownload;
      dl.file_id = 0x52000001u;
      Check(store.Handle(dl).data == car, "restored car survives the delete crash");
      dl.file_id = 0x52000002u;
      Check(store.Handle(dl).data == photo, "restored photo survives the delete crash");
    }
  }
  {
    // Restore crash seam with another active record: the reopen sweep moves
    // the unreferenced file to files.orphan and a second restore finds it.
    const fs::path dir = root / "restore-crash-orphan";
    const std::vector<uint8_t> car = {4, 5, 6};
    uint32_t ride = 0;
    {
      rmr::Store store(dir);
      Check(store.Open(&error), "open store for restore crash recovery");
      Check(store.Handle(UploadTok(Tok(0xC2), "Other", {9})).err == rmr::kOk,
            "upload a second ride for orphan sweep context");
      const auto uploaded = store.Handle(UploadTok(Tok(0xC3), "CrashRestore", car));
      Check(uploaded.err == rmr::kOk && !uploaded.records.empty(),
            "upload a ride before simulating a restore crash");
      ride = uploaded.records.empty() ? 0 : uploaded.records[0].id;
      Check(store.AdminDeleteRide(ride),
            "delete the ride before simulating a restore crash");
      rmr::TestRmrAdminCommitHook() = crash;
      bool threw = false;
      try {
        store.AdminRestoreRide(ride);
      } catch (const SimulatedCrash&) {
        threw = true;
      }
      rmr::TestRmrAdminCommitHook() = {};
      Check(threw && fs::exists(dir / "files" / "52000002.car") &&
                !fs::exists(dir / "deleted" / "files" / "52000002.car"),
            "the restore crash seam leaves the file active before commit");
    }
    {
      rmr::Store store(dir);
      Check(store.Open(&error), "reopen the store after a restore crash");
      const fs::path active = dir / "files";
      const fs::path orphan = dir / "files.orphan";
      bool kept = false;
      for (fs::directory_iterator it(orphan, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().string().rfind("52000002.car", 0) == 0) kept = true;
      }
      Check(kept && !fs::exists(active / "52000002.car"),
            "the orphan sweep keeps the unreferenced ride file aside");
      Check(store.AdminRestoreRide(ride) && store.record_count() == 2,
            "a second restore after the crash finds the orphan file");
      rmr::Request dl;
      dl.op = rmr::Op::kDownload;
      dl.file_id = 0x52000002u;
      Check(store.Handle(dl).data == car,
            "restored file from files.orphan downloads after the retry");
    }
  }
  {
    // Restore crash seam with no other active record: the file stays in
    // files/ and a second restore adopts that unreferenced file.
    const fs::path dir = root / "restore-crash-active";
    const std::vector<uint8_t> car = {7, 8, 9};
    uint32_t ride = 0;
    {
      rmr::Store store(dir);
      Check(store.Open(&error), "open store for active-file restore recovery");
      const auto uploaded = store.Handle(UploadTok(Tok(0xC4), "CrashActive", car));
      Check(uploaded.err == rmr::kOk && !uploaded.records.empty(),
            "upload a ride before the active-file restore crash");
      ride = uploaded.records.empty() ? 0 : uploaded.records[0].id;
      Check(store.AdminDeleteRide(ride), "delete the ride before the active-file restore crash");
      rmr::TestRmrAdminCommitHook() = crash;
      bool threw = false;
      try {
        store.AdminRestoreRide(ride);
      } catch (const SimulatedCrash&) {
        threw = true;
      }
      rmr::TestRmrAdminCommitHook() = {};
      Check(threw && fs::exists(dir / "files" / "52000001.car"),
            "the restore crash seam leaves the active file in files");
    }
    {
      rmr::Store store(dir);
      Check(store.Open(&error), "reopen the empty-record store after a restore crash");
      Check(fs::exists(dir / "files" / "52000001.car"),
            "no-record reopen keeps the restore-crash file in files");
      Check(store.AdminRestoreRide(ride) && store.record_count() == 1,
            "a second restore adopts the unreferenced active file");
      rmr::Request dl;
      dl.op = rmr::Op::kDownload;
      dl.file_id = 0x52000001u;
      Check(store.Handle(dl).data == car,
            "restored file from files downloads after the retry");
    }
  }
  fs::remove_all(root, ec);
}

void TestBanLookupCostAndOwnerBan() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_owner_ban_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  rmr::Store store(root / "rmr");
  Check(store.Open(&error), "open store for owner-ban visibility and lookup cost");
  const rmr::Token owner_a = Tok(0x41);
  const rmr::Token owner_b = Tok(0x42);
  const rmr::Token rater = Tok(0x43);
  const auto a_reply = store.Handle(UploadTok(owner_a, "OwnerA", {1, 2, 3}));
  const auto b_reply = store.Handle(UploadTok(owner_b, "OwnerB", {4, 5, 6}));
  Check(a_reply.err == rmr::kOk && b_reply.err == rmr::kOk,
        "upload rides for owner-ban visibility");
  const uint32_t a_id = a_reply.records[0].id;
  const uint32_t a_file = a_reply.records[0].file_ids[0];
  const uint32_t b_id = b_reply.records[0].id;
  rmr::Request rate;
  rate.op = rmr::Op::kRate;
  rate.token = rater;
  rate.rating = 8;
  rate.record_id = a_id;
  Check(store.Handle(rate).err == rmr::kOk, "rate owner A's ride");
  rate.record_id = b_id;
  Check(store.Handle(rate).err == rmr::kOk, "rate owner B's ride");
  std::vector<larecomp::online::abuse::BanEntry> entries;
  larecomp::online::abuse::BanEntry owner_entry;
  owner_entry.kind = larecomp::online::abuse::BanKind::kOwner;
  owner_entry.owner = rmr::OwnerKeyFromToken(owner_a);
  owner_entry.until = 0;
  entries.push_back(owner_entry);
  for (uint32_t i = 0; i < 500; ++i) {
    larecomp::online::abuse::BanEntry ride_entry;
    ride_entry.kind = larecomp::online::abuse::BanKind::kRide;
    ride_entry.ride = 0x60000000u + i;
    entries.push_back(ride_entry);
    larecomp::online::abuse::BanEntry other_owner;
    other_owner.kind = larecomp::online::abuse::BanKind::kOwner;
    other_owner.owner = 0x5000000000000000ull + i;
    entries.push_back(other_owner);
  }
  larecomp::online::abuse::BanSnapshot snapshot(entries);
  Check(snapshot.size() == 1001, "owner-ban snapshot holds all entries");
  rmr::Store::BanSets sets{&snapshot.ride_bans(), &snapshot.owner_bans()};
  constexpr int64_t ban_now = 100;
  rmr::Request read;
  read.op = rmr::Op::kByOwner;
  read.owner = rmr::OwnerKeyFromToken(owner_a);
  read.count = 5;
  Check(store.Handle(read, nullptr, "", sets, ban_now).records.empty(),
        "an owner ban hides that owner's rides from by-owner reads");
  read.owner = rmr::OwnerKeyFromToken(owner_b);
  Check(store.Handle(read, nullptr, "", sets, ban_now).records.size() == 1,
        "another owner's ride stays visible");
  rmr::Request random;
  random.op = rmr::Op::kRandom;
  random.token = rater;
  random.count = 50;
  bool random_has_a = false;
  for (const auto& r : store.Handle(random, nullptr, "", sets, ban_now).records)
    if (r.id == a_id) random_has_a = true;
  Check(!random_has_a, "an owner ban hides that owner's ride from random candidates");
  rmr::Request table;
  table.op = rmr::Op::kTableSize;
  Check(store.Handle(table, nullptr, "", sets, ban_now).count == 1,
        "an owner ban hides that owner's ride from ranked counts");
  rmr::Request rank;
  rank.op = rmr::Op::kByRank;
  rank.min_ratings = 1;
  rank.count = 10;
  bool rank_has_a = false;
  for (const auto& r : store.Handle(rank, nullptr, "", sets, ban_now).records)
    if (r.id == a_id) rank_has_a = true;
  Check(!rank_has_a, "an owner ban hides that owner's ride from rank pages");
  rmr::Request download;
  download.op = rmr::Op::kDownload;
  download.file_id = a_file;
  Check(store.Handle(download, nullptr, "", sets, ban_now).err == rmr::kFileNotFound,
        "an owner ban hides that owner's ride downloads");
  rmr::Request rate_refused = rate;
  rate_refused.record_id = a_id;
  Check(store.Handle(rate_refused, nullptr, "", sets, ban_now).err == rmr::kNotAllowed,
        "an owner ban refuses ratings of that owner's ride");

  for (uint32_t i = 0; i < 198; ++i) {
    const auto reply = store.Handle(UploadTok(Tok(static_cast<uint8_t>(0x44 + i)),
                                              "Bulk", {1}));
    if (reply.err != rmr::kOk) {
      Check(false, "bulk fixture ride upload");
      break;
    }
  }
  Check(store.record_count() == 200, "bulk ride fixture has 200 rides");
  uint64_t lookup_probe = 0;
  sets.lookup_probe = &lookup_probe;
  rmr::Request list;
  list.op = rmr::Op::kByOwner;
  list.owner = rmr::OwnerKeyFromToken(Tok(0xFE));
  list.count = 50;
  store.Handle(list, nullptr, "", sets, ban_now);
  random.min_ratings = 0;
  store.Handle(random, nullptr, "", sets, ban_now);
  store.Handle(rank, nullptr, "", sets, ban_now);
  const uint64_t rides = store.record_count();
  Check(lookup_probe >= 2 * rides && lookup_probe <= 2 * rides + 64,
        "ban lookup work scales with rides, not rides times ban entries");
  fs::remove_all(root, ec);
}

void TestConcurrentCoreUse() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_core_concurrency_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  rmr::Store store(root / "rmr");
  Check(store.Open(&error), "open store for concurrent core use");
  for (uint8_t i = 0; i < 12; ++i) {
    if (store.Handle(UploadTok(Tok(static_cast<uint8_t>(0x30 + i)), "Concurrent", {i})).err !=
        rmr::kOk)
      Check(false, "seed concurrent core fixture");
  }
  constexpr int64_t fake_now_ms = 1'700'000'000'000;
  auto clock = [] { return fake_now_ms; };
  std::atomic<int> generation{0};
  auto reader = [&](const fs::path&) {
    larecomp::online::abuse::BanReadResult out;
    out.ok = true;
    out.content = generation.load() % 2 == 0 ? "ride 7A000001\n" : "owner 0000000000000009\n";
    return out;
  };
  larecomp::online::abuse::BanReloaderOptions ropts;
  ropts.interval_ms = 0;
  larecomp::online::abuse::BanListReloader reloader("/fake/concurrent-bans.txt", clock, ropts,
                                                    reader);
  larecomp::online::abuse::LimiterOptions lopts;
  lopts.max_buckets = 64;
  lopts.bucket_idle_ms = 600000;
  lopts.policies[static_cast<size_t>(larecomp::online::abuse::BucketClass::kRead)] = {
      1000.0, 1000.0, false};
  larecomp::online::abuse::Limiter limiter(lopts, clock);
  std::atomic<bool> stop{false};
  std::atomic<int> done{0};
  std::atomic<int> failed{0};
  std::atomic<int> ops{0};
  std::vector<std::thread> threads;
  threads.emplace_back([&] {
    while (!stop.load()) {
      generation.fetch_add(1);
      if (reloader.ReloadNow() == larecomp::online::abuse::BanReloadResult::kError) ++failed;
      reloader.MaybeReload();
    }
    ++done;
  });
  threads.emplace_back([&] {
    uint64_t n = 0;
    while (!stop.load()) {
      limiter.Consume({{larecomp::online::abuse::BucketScope::kAddress, 0xCB007101u},
                       {larecomp::online::abuse::BucketScope::kOwner, n++}},
                      larecomp::online::abuse::BucketClass::kRead);
      ++ops;
    }
    ++done;
  });
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&, t] {
      rmr::Request random;
      random.op = rmr::Op::kRandom;
      random.token = Tok(static_cast<uint8_t>(0x90 + t));
      random.count = 5;
      while (!stop.load()) {
        auto snapshot = reloader.snapshot();
        rmr::Store::BanSets sets{&snapshot->ride_bans(), &snapshot->owner_bans()};
        if (store.Handle(random, nullptr, "", sets, fake_now_ms / 1000).err != rmr::kOk) ++failed;
        ++ops;
      }
      ++done;
    });
  }
  std::this_thread::sleep_for(std::chrono::seconds(1));
  stop.store(true);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
  while (done.load() < 4 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  if (done.load() < 4) {
    std::printf("FAIL: concurrent limiter/reload/ride lookup did not finish within the hard limit\n");
    std::fflush(stdout);
    std::_Exit(1);
  }
  for (auto& thread : threads) thread.join();
  Check(failed.load() == 0 && ops.load() > 0,
        "limiter, ban reload and ride lookup run concurrently without errors");
  fs::remove_all(root, ec);
}

void TestConcurrentLbAndRmr() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_concurrency_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  rmr::Store store(root / "rmr");
  lb::Store boards(root / "lb");
  if (!store.Open(&error) || !boards.Open(&error)) {
    Check(false, "open stores for concurrent leaderboard/tournament test");
    fs::remove_all(root, ec);
    return;
  }
  store.AttachBoards(&boards);
  boards.AttachOwnerTokenCheck(
      [&store](uint64_t owner, const rmr::Token& token, bool legacy_row, std::string* log) {
        return store.CheckOwnerToken(owner, token, legacy_row, log);
      });
  boards.AttachOwnerTokenPin(
      [&store](uint64_t owner, const rmr::Token& token, bool legacy_row, std::string* log) {
        return store.PinOwnerToken(owner, token, legacy_row, log);
      });
  constexpr int kWriters = 4;
  constexpr int kReaders = 4;
  constexpr int kThreads = kWriters + kReaders;
  std::atomic<bool> go{false};
  std::atomic<bool> stop{false};
  std::atomic<int> ready{0};
  std::atomic<int> done{0};
  std::atomic<int> failed{0};
  std::atomic<int> operations{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < kWriters; ++i) {
    threads.emplace_back([&, i] {
      lb::Request write;
      write.op = lb::Op::kWrite;
      write.token = Tok(static_cast<uint8_t>(0x40 + i));
      write.gamertag = "Rower" + std::to_string(i);
      write.view = 5;
      write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 10 + i}};
      ++ready;
      while (!go.load()) std::this_thread::yield();
      while (!stop.load()) {
        std::string log;
        if (boards.Handle(write, &log).err != lb::kOk) ++failed;
        ++operations;
      }
      ++done;
    });
  }
  for (int i = 0; i < kReaders; ++i) {
    threads.emplace_back([&, i] {
      rmr::Request tournament;
      tournament.op = rmr::Op::kTournament;
      tournament.token = Tok(static_cast<uint8_t>(0x60 + i));
      rmr::Request rewards;
      rewards.op = rmr::Op::kRewards;
      rewards.token = Tok(static_cast<uint8_t>(0x70 + i));
      ++ready;
      while (!go.load()) std::this_thread::yield();
      while (!stop.load()) {
        std::string log;
        if (store.Handle(tournament, &log).err != rmr::kOk) ++failed;
        if (store.Handle(rewards, &log).err != rmr::kOk) ++failed;
        ++operations;
      }
      ++done;
    });
  }
  while (ready.load() < kThreads) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  go.store(true);
  std::this_thread::sleep_for(std::chrono::seconds(2));
  stop.store(true);
  const auto hard_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
  while (done.load() < kThreads && std::chrono::steady_clock::now() < hard_deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  if (done.load() < kThreads) {
    std::printf("FAIL: concurrent leaderboard/tournament requests did not finish within the hard limit\n");
    std::fflush(stdout);
    std::_Exit(1);
  }
  for (auto& thread : threads) thread.join();
  Check(failed.load() == 0 && operations.load() > 0,
        "concurrent leaderboard writes and tournament/rewards requests finish without errors");
  fs::remove_all(root, ec);
}

void TestRideBanVisibility() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_ride_ban_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  const fs::path dir = root / "rides";
  std::string error;
  rmr::Store store(dir);
  Check(store.Open(&error), "open store for ride ban visibility");
  const rmr::Token owner_a = Tok(0x31);
  const rmr::Token owner_b = Tok(0x32);
  const rmr::Token rater = Tok(0x33);
  const auto a_reply = store.Handle(UploadTok(owner_a, "BannedRide", {1, 2, 3}));
  const auto b_reply = store.Handle(UploadTok(owner_b, "VisibleRide", {4, 5, 6}));
  Check(a_reply.err == rmr::kOk && b_reply.err == rmr::kOk,
        "upload two rides before attaching ride bans");
  const uint32_t banned_id = a_reply.records[0].id;
  const uint32_t banned_file = a_reply.records[0].file_ids[0];
  const uint32_t visible_id = b_reply.records[0].id;
  const uint32_t visible_file = b_reply.records[0].file_ids[0];
  rmr::Request rate;
  rate.op = rmr::Op::kRate;
  rate.token = rater;
  rate.record_id = banned_id;
  rate.rating = 8;
  Check(store.Handle(rate).err == rmr::kOk, "rate the future-banned ride");
  std::unordered_map<uint32_t, int64_t> ride_bans;
  ride_bans[banned_id] = 0;
  std::unordered_map<uint64_t, int64_t> owner_bans;
  rmr::Store::BanSets bans{&ride_bans, &owner_bans};
  constexpr int64_t ban_now = 100;
  rmr::Request read;
  read.op = rmr::Op::kByOwner;
  read.owner = rmr::OwnerKeyFromToken(owner_a);
  read.count = 5;
  Check(store.Handle(read, nullptr, "", bans, ban_now).records.empty(),
        "a banned ride is hidden from owner reads");
  rmr::Request all;
  all.op = rmr::Op::kRandom;
  all.token = rater;
  all.count = 10;
  bool random_has_banned = false;
  for (const auto& r : store.Handle(all, nullptr, "", bans, ban_now).records)
    if (r.id == banned_id) random_has_banned = true;
  Check(!random_has_banned, "a banned ride is hidden from random candidates");
  rmr::Request table;
  table.op = rmr::Op::kTableSize;
  Check(store.Handle(table, nullptr, "", bans, ban_now).count == 0,
        "a banned ride is hidden from ranked counts");
  rmr::Request download;
  download.op = rmr::Op::kDownload;
  download.file_id = banned_file;
  Check(store.Handle(download, nullptr, "", bans, ban_now).err == rmr::kFileNotFound,
        "a banned ride file is not downloadable");
  download.file_id = visible_file;
  Check(store.Handle(download, nullptr, "", bans, ban_now).data == std::vector<uint8_t>({4, 5, 6}),
        "a visible ride file still downloads");
  Check(store.Handle(rate, nullptr, "", bans, ban_now).err == rmr::kNotAllowed,
        "rating a banned ride is refused");
  rmr::Request userdata;
  userdata.op = rmr::Op::kUserData;
  userdata.token = owner_a;
  userdata.record_id = banned_id;
  userdata.userdata = {7};
  Check(store.Handle(userdata, nullptr, "", bans, ban_now).err == rmr::kNotAllowed,
        "user data on a banned ride is refused");
  rmr::Request overwrite;
  overwrite.op = rmr::Op::kOverwrite;
  overwrite.token = owner_a;
  overwrite.record_id = banned_id;
  overwrite.gamertag = "Changed";
  overwrite.files = {{9}};
  Check(store.Handle(overwrite, nullptr, "", bans, ban_now).err == rmr::kNotAllowed,
        "overwriting a banned ride is refused");
  Check(store.Handle(UploadTok(owner_a, "Again", {9}), nullptr, "", bans, ban_now).err ==
            rmr::kNotAllowed,
        "uploading over a banned ride is refused");
  read.owner = rmr::OwnerKeyFromToken(owner_b);
  const auto visible = store.Handle(read, nullptr, "", bans, ban_now);
  Check(visible.records.size() == 1 && visible.records[0].id == visible_id,
        "non-banned rides remain visible");
  rmr::Store::BanSets no_bans;
  Check(store.Handle(read, nullptr, "", no_bans, ban_now).records.size() == 1 &&
            store.Handle(overwrite, nullptr, "", no_bans, ban_now).err == rmr::kOk,
        "clearing the ban check makes the ride visible and writable again");
  fs::remove_all(root, ec);
}

}  // namespace

// The rankings and the summary line are kept between reads and rebuilt after every kind of change.
void TestRmrCaches() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_cache_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  rmr::Store store(root / "rmr");
  Check(store.Open(&error), "open store for the cache check");
  const std::string addr = "203.0.113.77";
  Check(store.Handle(UploadTok(Tok(1), "One", {1}), nullptr, addr).err == rmr::kOk, "upload a ride");
  const std::string first = store.Summary();
  const uint64_t builds = store.summary_builds();
  Check(store.Summary() == first && store.summary_builds() == builds,
        "the RMR summary is served from the cache until something changes");
  auto rate = [&](uint8_t who, uint8_t value) {
    rmr::Request r;
    r.op = rmr::Op::kRate;
    r.token = Tok(who);
    r.record_id = rmr::kIdTag | 1;
    r.rating = value;
    return store.Handle(r, nullptr, addr).err == rmr::kOk;
  };
  Check(rate(2, 8), "a first rating");
  Check(store.Summary() != first && store.summary_builds() == builds + 1,
        "a rating refreshes the summary");
  rmr::Request size;
  size.op = rmr::Op::kTableSize;
  size.min_ratings = 1;
  Check(store.Handle(size).count == 1, "one ranked ride");
  const uint64_t ranks = store.rank_builds();
  for (int i = 0; i < 5; ++i) store.Handle(size);
  rmr::Request page;
  page.op = rmr::Op::kByRank;
  page.min_ratings = 1;
  page.start = 1;
  page.count = 10;
  const auto before = store.Handle(page);
  Check(store.rank_builds() == ranks, "reads share one ranking");
  Check(before.records.size() == 1 && before.records[0].average > 7.9f && before.records[0].average < 8.1f,
        "the ranking carries the average");
  Check(rate(3, 4), "a second rating");
  const auto after = store.Handle(page);
  Check(after.records.size() == 1 && after.records[0].average > 5.9f && after.records[0].average < 6.1f &&
            store.rank_builds() > ranks,
        "a rating refreshes the ranking");
  const uint64_t settled = store.rank_builds();
  store.Handle(page);
  store.Handle(size);
  Check(store.rank_builds() == settled, "reads after the refresh share it");
  page.min_ratings = 2;
  auto custom = size;
  custom.min_ratings = 2;
  Check(store.Handle(custom).count == 1 && store.Handle(page).records.size() == 1,
        "a custom threshold works for both count and page");
  Check(store.rank_builds() == settled + 2, "custom rankings are rebuilt on demand");
  store.Handle(size);
  Check(store.rank_builds() == settled + 2, "custom reads keep the common ranking");
  std::string log;
  Check(store.AdminDeleteRide(rmr::kIdTag | 1, &log) && store.Handle(size).count == 0,
        "an admin delete refreshes the ranking");
  Check(store.AdminRestoreRide(rmr::kIdTag | 1, &log) && store.Handle(size).count == 1,
        "an admin restore refreshes the ranking");
  fs::remove_all(root, ec);
}

// One carrier-grade NAT address holds many players: the per-address ceilings leave room for them,
// and the per-owner limits keep what one player may do in a day.
void TestCgnatAndOwnerDailyLimits() {
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_abuse_cgnat_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  std::string error;
  const std::string cgnat = "100.64.0.1";
  int64_t now = 1767225600;
  {
    rmr::Store store(root / "rmr-cgnat");
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "open store for the carrier address check");
    int accepted = 0;
    for (int i = 1; i <= 50; ++i) {
      rmr::Token token{};
      token[0] = static_cast<uint8_t>(i);
      token[1] = 0x77;
      if (store.Handle(UploadTok(token, "Cgnat", {static_cast<uint8_t>(i)}), nullptr, cgnat).err ==
          rmr::kOk) ++accepted;
    }
    Check(accepted == 50, "50 players behind one address each upload a ride");
  }
  // OWNER-LIMIT BEGIN
  {
    rmr::Store::Limits limits;
    limits.writes_per_owner_day = 3;
    limits.ratings_per_owner_day = 2;
    rmr::Store store(root / "rmr-owner");
    store.SetLimits(limits);
    store.SetClock([&] { return now; });
    Check(store.Open(&error), "open store for the per-owner limits");
    Check(store.Handle(UploadTok(Tok(1), "A", {1}), nullptr, "198.51.100.1").err == rmr::kOk,
          "owner write 1 (upload)");
    rmr::Request overwrite;
    overwrite.op = rmr::Op::kOverwrite;
    overwrite.token = Tok(1);
    overwrite.gamertag = "A2";
    overwrite.files = {{2}};
    Check(store.Handle(overwrite, nullptr, "198.51.100.2").err == rmr::kOk, "owner write 2, another address");
    Check(store.Handle(overwrite, nullptr, "198.51.100.3").err == rmr::kOk, "owner write 3, another address");
    std::string log;
    Check(store.Handle(overwrite, &log, "198.51.100.4").err == rmr::kNotAllowed &&
              log.find("limit for owner") != std::string::npos,
          "the owner's fourth write of the day is refused from a fresh address");
    Check(store.Handle(UploadTok(Tok(5), "B", {5}), nullptr, "198.51.100.5").err == rmr::kOk,
          "another owner's upload from a fresh address");
    auto rate = [&](uint8_t who, uint32_t ride, const std::string& address, std::string* out_log) {
      rmr::Request r;
      r.op = rmr::Op::kRate;
      r.token = Tok(who);
      r.record_id = rmr::kIdTag | ride;
      r.rating = 7;
      return store.Handle(r, out_log, address).err;
    };
    Check(rate(9, 1, "198.51.100.6", nullptr) == rmr::kOk && rate(9, 2, "198.51.100.7", nullptr) == rmr::kOk,
          "two ratings by one owner from two addresses");
    log.clear();
    Check(rate(9, 1, "198.51.100.8", &log) == rmr::kNotAllowed &&
              log.find("limit for owner") != std::string::npos,
          "the owner's third rating of the day is refused from a fresh address");
    now += 86400;
    Check(rate(9, 1, "198.51.100.8", nullptr) == rmr::kOk, "the owner limits reset the next day");
  }
  // OWNER-LIMIT END
  auto lb_write = [](uint8_t who, uint32_t view) {
    lb::Request r;
    r.op = lb::Op::kWrite;
    r.token = Tok(who);
    r.gamertag = "Cgnat";
    r.view = view;
    r.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 10}};
    return r;
  };
  {
    lb::Store boards(root / "lb-cgnat");
    boards.SetClock([&] { return now; });
    Check(boards.Open(&error), "open boards for the carrier address check");
    int accepted = 0;
    for (uint8_t who = 1; who <= 30; ++who)
      for (uint32_t view = 1; view <= 20; ++view)
        if (boards.Handle(lb_write(who, view), nullptr, cgnat).err == lb::kOk) ++accepted;
    Check(accepted == 600, "30 players behind one address add 600 leaderboard rows in a day");
  }
  // OWNER-LIMIT BEGIN
  {
    lb::Store boards(root / "lb-owner");
    lb::Store::Limits limits;
    limits.new_rows_per_owner_day = 3;
    boards.SetLimits(limits);
    boards.SetClock([&] { return now; });
    Check(boards.Open(&error), "open boards for the per-owner limit");
    bool first_three = true;
    for (uint32_t view = 1; view <= 3; ++view)
      first_three = first_three &&
          boards.Handle(lb_write(1, view), nullptr, "198.51.100." + std::to_string(view)).err == lb::kOk;
    Check(first_three, "one owner adds three rows from three addresses");
    std::string log;
    Check(boards.Handle(lb_write(1, 4), &log, "198.51.100.9").err == lb::kNotAllowed &&
              log.find("limit for owner") != std::string::npos,
          "the owner's fourth new row of the day is refused from a fresh address");
    Check(boards.Handle(lb_write(1, 1), nullptr, "198.51.100.9").err == lb::kOk,
          "updating a row the owner already has is not a new row");
    Check(boards.Handle(lb_write(2, 4), nullptr, "198.51.100.9").err == lb::kOk,
          "another owner adds a row");
  }
  // OWNER-LIMIT END
  fs::remove_all(root, ec);
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  TestRmrCaches();
  TestCgnatAndOwnerDailyLimits();
  TestPinning();
  TestLeaderboardRefusedWritesLeaveNoPin();
  TestRmrQuotasAndClock();
  TestAdminRideDeleteRestore();
  TestLeaderboardCapsAndAdmin();
  TestOldClientEncodingRefusals();
  TestLegacyFixturesAndSchemaMigration();
  TestRatingPin();
  TestRatingPurchaseAndWriteCaps();
  TestLoweredCapAndClearPin();
  TestAddressKeyAndPrune();
  TestRunningPruneAndByteTotals();
  TestLeaderboardDailyDeleteAndBytes();
  TestAdminCrashRecovery();
  TestRideBanVisibility();
  TestBanLookupCostAndOwnerBan();
  TestConcurrentCoreUse();
  TestConcurrentLbAndRmr();
  std::printf("server abuse store: %d failure(s)\n", g_failures);
  return g_failures ? 1 : 0;
}
