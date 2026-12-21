// Host tests for Rate My Ride owner pins, quotas and admin restore.
// Server storage only (SQLite), no game, SDK, network or real server.
#include "rate_my_ride/rmr_store.h"
#include "rate_my_ride/rmr_protocol.h"
#include "leaderboards/lb_store.h"
#include "leaderboards/lb_protocol.h"
#include "sqlite_store.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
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

std::string SqlText(const fs::path& dir, const char* sql, const std::string& bind = {}) {
  SqliteDb db;
  std::string error;
  if (!db.Open(dir / "rmr.sqlite3", true, &error)) return {};
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql, &error) || (!bind.empty() && !s.BindText(1, bind)) ||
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

// ------------------------------------------------------------ round 1 ----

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
          return store.VerifyOwnerToken(owner, token, legacy_row, log);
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

// ------------------------------------------------------------ round 2 ----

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

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  TestPinning();
  TestRmrQuotasAndClock();
  TestAdminRideDeleteRestore();
  TestLeaderboardCapsAndAdmin();
  TestOldClientEncodingRefusals();
  TestLegacyFixturesAndSchemaMigration();
  std::printf("server abuse store: %d failure(s)\n", g_failures);
  return g_failures ? 1 : 0;
}
