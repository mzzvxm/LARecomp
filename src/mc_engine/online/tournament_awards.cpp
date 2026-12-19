#include "tournament_awards.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>
#include <utility>

#include "leaderboards/lb_store.h"
#include "durable_file.h"

namespace tournament {
namespace {

namespace fs = std::filesystem;

constexpr char kWeeksFile[] = "tournament_weeks.txt";
constexpr char kAwardsFile[] = "tournament_awards.txt";

std::string Hex64(uint64_t v) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%016" PRIX64, v);
  return buf;
}

}  // namespace

Awards::Awards(fs::path dir) : dir_(std::move(dir)) {}

void Awards::Load() {
  if (loaded_) return;
  auto load = [&](const fs::path& path, const auto& parse) {
    fs::path backup = path; backup += ".bak";
    std::error_code ec;
    const bool exists = fs::exists(path, ec);
    if (ec) return false;
    const bool backup_exists = fs::exists(backup, ec);
    if (ec) return false;
    if (!exists && !backup_exists) return true;
    auto read = [&](const fs::path& file, std::string& text) {
      std::ifstream in(file, std::ios::binary);
      if (!in) return false;
      text.assign(std::istreambuf_iterator<char>(in), {});
      return !in.bad() && parse(text);
    };
    std::string text;
    if (exists && read(path, text)) return true;
    if (!backup_exists || !read(backup, text) ||
        !larecomp::online::DurableWrite(path, text, false, false)) {
      std::fprintf(stderr, "tournament: cannot load %s or %s\n", path.string().c_str(), backup.string().c_str());
      return false;
    }
    std::fprintf(stderr, "tournament: restored %s from %s\n", path.string().c_str(), backup.string().c_str());
    return true;
  };
  auto parse_weeks = [&](const std::string& text) {
    std::map<uint32_t, Week> parsed;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
      if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
      std::istringstream ss(line);
      Week w;
      int settled = 0;
      if (ss >> w.week >> w.slot >> w.starts >> w.ends >> w.prize_first >> w.prize_podium >> w.podium >> settled) {
        ss >> std::ws;
        if (!ss.eof()) return false;
        // 1 is what the servers before the view fix wrote: they looked for the winners in the board named by the slot, which
        // is the wrong one from slot 351 (the game keeps those times in slot + 31), so such a week is open again and settles
        // once more on the right board (the prizes only ever add up). 2 is a week settled on the right board.
        w.settled = settled >= 2 || (settled == 1 && StatsViewForSlot(w.slot) == w.slot);
        parsed[w.week] = w;
      } else return false;
    }
    weeks_ = std::move(parsed);
    return true;
  };
  auto parse_awards = [&](const std::string& text) {
    std::map<uint64_t, uint32_t> parsed;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
      if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
      std::istringstream ss(line);
      std::string owner_hex;
      uint32_t mask = 0;
      if (!(ss >> owner_hex >> mask)) return false;
      ss >> std::ws;
      if (!ss.eof()) return false;
      char* end = nullptr;
      const uint64_t owner = std::strtoull(owner_hex.c_str(), &end, 16);
      if (!*owner_hex.c_str() || *end || !owner) return false;
      parsed[owner] |= mask & kRewardsKnown;
    }
    awards_ = std::move(parsed);
    return true;
  };
  loaded_ = load(dir_ / kWeeksFile, parse_weeks) && load(dir_ / kAwardsFile, parse_awards);
  if (!loaded_) { weeks_.clear(); awards_.clear(); }
}

bool Awards::SaveWeeks() const {
  std::string text;
  for (const auto& [n, w] : weeks_) {
    text += std::to_string(w.week) + " " + std::to_string(w.slot) + " " +
            std::to_string(w.starts) + " " + std::to_string(w.ends) + " " +
            std::to_string(w.prize_first) + " " + std::to_string(w.prize_podium) + " " +
            std::to_string(w.podium) + " " + (w.settled ? "2" : "0") + "\n";
  }
  return larecomp::online::DurableWrite(dir_ / kWeeksFile, text);
}

bool Awards::SaveAwards() const {
  std::string text;
  for (const auto& [owner, mask] : awards_) text += Hex64(owner) + " " + std::to_string(mask) + "\n";
  return larecomp::online::DurableWrite(dir_ / kAwardsFile, text);
}

void Awards::NoteServed(const Definition& d) {
  Load();
  if (!loaded_) return;
  // The weeks that ended before this one began are settled now, before the slot's old rows are dropped below.
  Settle(d.starts, nullptr);
  // Never discard a slot while an ended week still needs its results saved.
  for (const auto& [number, week] : weeks_)
    if (!week.settled && d.starts >= week.ends) return;
  auto it = weeks_.find(d.week);
  if (it != weeks_.end() && !it->second.settled && it->second.slot == d.table_id &&
      it->second.prize_first == d.prize_first && it->second.prize_podium == d.prize_podium &&
      it->second.podium == d.podium) {
    if (boards_) boards_->DropWrittenBefore(StatsViewForSlot(d.table_id), d.starts);
    return;
  }
  if (it != weeks_.end() && it->second.settled) return;  // a closed week never changes
  Week w;
  w.week = d.week;
  w.slot = d.table_id;
  w.starts = d.starts;
  w.ends = d.ends;
  w.prize_first = d.prize_first;
  w.prize_podium = d.prize_podium;
  w.podium = d.podium;
  const bool had_week = it != weeks_.end();
  const Week old = had_week ? it->second : Week{};
  weeks_[d.week] = w;
  if (!SaveWeeks()) {
    if (had_week) weeks_[d.week] = old;
    else weeks_.erase(d.week);
    std::fprintf(stderr, "tournament: cannot save weeks\n");
    return;
  }
  // Times left in this slot from an earlier week are not part of this one.
  if (boards_) boards_->DropWrittenBefore(StatsViewForSlot(d.table_id), d.starts);
}

void Awards::Settle(int64_t now, std::string* log) {
  if (!boards_) return;
  const auto old_weeks = weeks_;
  const auto old_awards = awards_;
  const size_t old_log_size = log ? log->size() : 0;
  bool weeks_changed = false, awards_changed = false;
  for (auto& [n, w] : weeks_) {
    if (w.settled || now < w.ends) continue;
    // A slot's times are in its stats view: the slot itself below 351, slot + 31 from there.
    const std::vector<uint64_t> top =
        boards_->TopWrittenBetween(StatsViewForSlot(w.slot), w.podium ? w.podium : 1, w.starts, w.ends);
    for (size_t i = 0; i < top.size(); ++i) {
      const uint32_t prize = i == 0 ? w.prize_first : w.prize_podium;
      if (!prize) continue;
      uint32_t& mask = awards_[top[i]];
      if ((mask | prize) != mask) awards_changed = true;
      mask |= prize;
    }
    w.settled = true;
    weeks_changed = true;
    if (log) {
      *log += " settled week " + std::to_string(w.week) + " (slot " + std::to_string(w.slot) +
              ", " + std::to_string(top.size()) + " winner(s))";
    }
  }
  // Awards go first: if the second write fails, retrying is safe because
  // prizes only add bits. Marking a week settled first could lose prizes.
  if ((awards_changed && !SaveAwards()) || (weeks_changed && !SaveWeeks())) {
    weeks_ = old_weeks;
    awards_ = old_awards;
    if (log) { log->resize(old_log_size); *log += " (tournament save failed)"; }
    std::fprintf(stderr, "tournament: cannot save settlement\n");
  }
}

uint32_t Awards::RewardsFor(uint64_t owner, int64_t now, std::string* log) {
  Load();
  if (!loaded_) return 0;
  Settle(now, log);
  auto it = awards_.find(owner);
  return it == awards_.end() ? 0 : it->second;
}

}  // namespace tournament
