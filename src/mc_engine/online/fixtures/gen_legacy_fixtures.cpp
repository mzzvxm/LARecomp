// Generates the legacy fixture databases with the local-mode writers.
//
// Build from the repository root without SQLite defines, for example:
//   c++ -std=c++20 -I src/mc_engine/online \
//     src/mc_engine/online/fixtures/gen_legacy_fixtures.cpp \
//     src/mc_engine/online/leaderboards/lb_store.cpp \
//     src/mc_engine/online/leaderboards/lb_protocol.cpp \
//     src/mc_engine/online/rate_my_ride/rmr_protocol.cpp \
//     src/mc_engine/online/tournament_awards.cpp \
//     -o /tmp/gen_legacy_fixtures
//   /tmp/gen_legacy_fixtures /tmp/legacy_fixtures_out
//
// Then copy lb_primary/leaderboards.db and lb_backup_only/leaderboards.db.bak
// into leaderboards/fixtures/lb_legacy/{primary,backup_only}/ and the four
// tournament files into fixtures/tournament_legacy/{primary,backup_only}/.
#include "leaderboards/lb_protocol.h"
#include "leaderboards/lb_store.h"
#include "rate_my_ride/rmr_protocol.h"
#include "tournament_awards.h"
#include "tournament_schedule.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iterator>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  const fs::path out = argv[1];
  std::error_code ec;
  fs::remove_all(out, ec);
  const fs::path lb_dir = out / "lb_work";
  fs::create_directories(lb_dir, ec);
  lb::Store boards(lb_dir);
  std::string error;
  if (!boards.Open(&error)) { std::fprintf(stderr, "lb open: %s\n", error.c_str()); return 1; }
  auto token = [](uint8_t id) {
    rmr::Token t{};
    t[0] = id; t[15] = 0x5A;
    return t;
  };
  for (uint8_t p = 1; p <= 4; ++p) {
    lb::Request req;
    req.op = lb::Op::kWrite;
    req.token = token(p);
    req.view = 5;
    req.gamertag = "Rider" + std::to_string(p);
    req.columns = {
        {lb::kAttrRating, lb::kTypeInt64, lb::kAggMax, 100 * p},
        {10, lb::kTypeInt64, lb::kAggMin, -(1000 + p * 100)},
        {11, lb::kTypeInt32, lb::kAggLast, 500 + p},
        {lb::kAttrGamerName, lb::kTypeInt64, lb::kAggLast, 0},
    };
    if (boards.Handle(req).err != lb::kOk) return 3;
  }
  {
    lb::Request req;
    req.op = lb::Op::kWrite;
    req.token = token(2);
    req.view = 12;
    req.gamertag = "Rider2";
    req.columns = {
        {lb::kAttrRating, lb::kTypeInt64, lb::kAggSum, 7},
        {lb::kAttrRating, lb::kTypeInt64, lb::kAggSum, 8},
        {10, lb::kTypeInt64, lb::kAggMin, -50},
        {11, lb::kTypeInt32, lb::kAggLast, 77},
    };
    if (boards.Handle(req).err != lb::kOk) return 4;
  }
  if (!boards.SaveNow()) return 5;
  fs::create_directories(out / "lb_primary", ec);
  fs::create_directories(out / "lb_backup_only", ec);
  fs::copy_file(lb_dir / "leaderboards.db", out / "lb_primary" / "leaderboards.db",
                fs::copy_options::overwrite_existing, ec);
  fs::copy_file(lb_dir / "leaderboards.db", out / "lb_backup_only" / "leaderboards.db.bak",
                fs::copy_options::overwrite_existing, ec);

  const fs::path tour = out / "tour_work";
  const fs::path tour_boards_dir = out / "tour_boards";
  fs::create_directories(tour, ec);
  fs::create_directories(tour_boards_dir, ec);
  lb::Store tboards(tour_boards_dir);
  if (!tboards.Open(&error)) return 6;
  tournament::Awards awards(tour);
  awards.Attach(&tboards);
  const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
  tournament::Definition d;
  d.week = 700;
  d.table_id = 13;
  d.starts = now - 3600;
  d.ends = now + 3600;
  d.prize_first = tournament::kRewardAudiR8;
  d.prize_podium = tournament::kRewardTisRims;
  d.podium = 3;
  for (uint8_t p = 1; p <= 3; ++p) {
    lb::Request req;
    req.op = lb::Op::kWrite;
    req.token = token(p);
    req.view = 13;
    req.gamertag = "Racer" + std::to_string(p);
    req.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggMax, -100000 - p * 1000},
                   {2, lb::kTypeInt64, lb::kAggMin, 100000 + p * 1000}};
    if (tboards.Handle(req).err != lb::kOk) return 7;
  }
  awards.NoteServed(d);
  const uint64_t winner = rmr::OwnerKeyFromToken(token(1));
  if (awards.RewardsFor(winner, d.ends + 1, nullptr) != tournament::kRewardAudiR8) return 8;
  fs::create_directories(out / "tour_primary", ec);
  fs::create_directories(out / "tour_backup_only", ec);
  for (const char* name : {"tournament_weeks.txt", "tournament_awards.txt"}) {
    if (!fs::exists(tour / name)) return 9;
    fs::copy_file(tour / name, out / "tour_primary" / name,
                  fs::copy_options::overwrite_existing, ec);
    const fs::path bak_name = std::string(name) + ".bak";
    fs::copy_file(tour / name, out / "tour_backup_only" / bak_name,
                  fs::copy_options::overwrite_existing, ec);
  }
  std::printf("fixtures generated in %s\n", out.string().c_str());
  return 0;
}
