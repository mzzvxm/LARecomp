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

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  TestPinning();
  std::printf("server abuse store: %d failure(s)\n", g_failures);
  return g_failures ? 1 : 0;
}
