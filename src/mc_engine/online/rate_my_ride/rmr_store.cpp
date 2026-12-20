#include "rmr_store.h"

#include "../tournament_schedule.h"
#include "../durable_file.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <limits>
#include <set>
#include <system_error>

namespace rmr {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kDbMagic = 0x44524D52;  // "RMRD"
constexpr uint32_t kDbVersion = 1;
constexpr uint32_t kMaxSeq = 0x00FFFFFF;    // ids are kIdTag | seq
constexpr size_t kMaxRandomCandidates = 32;
constexpr size_t kMaxPage = 50;

int64_t Now() { return static_cast<int64_t>(std::time(nullptr)); }

std::string Hex32(uint32_t v) {
  char b[16];
  std::snprintf(b, sizeof(b), "%08X", v);
  return b;
}

std::string Hex64(uint64_t v) {
  char b[24];
  std::snprintf(b, sizeof(b), "%016llX", static_cast<unsigned long long>(v));
  return b;
}

bool IsJpeg(const std::vector<uint8_t>& d) {
  return d.size() >= 4 && d[0] == 0xFF && d[1] == 0xD8;
}

bool ReadAll(const fs::path& path, std::vector<uint8_t>& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  f.seekg(0, std::ios::end);
  const std::streamoff size = f.tellg();
  if (size < 0) return false;
  f.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(size));
  if (size > 0) f.read(reinterpret_cast<char*>(out.data()), size);
  return static_cast<bool>(f);
}

bool ReadDbReferencedFiles(const fs::path& path, std::set<uint32_t>* ids) {
  ids->clear();
  std::vector<uint8_t> bytes;
  if (!ReadAll(path, bytes)) return false;
  Reader rd(bytes.data(), bytes.size());
  uint32_t magic, version, next_record, next_file, count;
  if (!rd.U32(magic) || magic != kDbMagic || !rd.U32(version) || version != kDbVersion ||
      !rd.U32(next_record) || !rd.U32(next_file) || !rd.U32(count)) return false;
  auto add_files = [&](const Record& r) {
    for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) ids->insert(r.file_ids[i]);
  };
  for (uint32_t i = 0; i < count; ++i) {
    Record r;
    if (!ReadRecord(rd, r)) return false;
    add_files(r);
  }
  uint32_t rated = 0;
  if (!rd.U32(rated)) return false;
  for (uint32_t i = 0; i < rated; ++i) {
    uint32_t id, count_raters;
    if (!rd.U32(id) || !rd.U32(count_raters)) return false;
    for (uint32_t j = 0; j < count_raters; ++j) {
      uint64_t owner;
      uint8_t rating;
      if (!rd.U64(owner) || !rd.U8(rating)) return false;
    }
  }
  return rd.AtEnd();
}

bool MoveOrphanAside(const fs::path& orphan_dir, const fs::path& path, std::string* error) {
  std::error_code ec;
  fs::create_directories(orphan_dir, ec);
  if (ec) {
    if (error) *error = "cannot create " + orphan_dir.string() + ": " + ec.message();
    return false;
  }
  const std::string name = path.filename().string();
  fs::path target = orphan_dir / name;
  if (fs::exists(target, ec)) {
    for (int i = 1; i < 10000; ++i) {
      fs::path candidate = orphan_dir / (name + "." + std::to_string(i));
      std::error_code exists_ec;
      if (!fs::exists(candidate, exists_ec) && !exists_ec) {
        target = candidate;
        break;
      }
    }
  } else if (ec) {
    if (error) *error = "cannot inspect " + target.string() + ": " + ec.message();
    return false;
  }
  fs::rename(path, target, ec);
  if (ec) {
    if (error) *error = "cannot move " + path.string() + " to " + target.string() + ": " + ec.message();
    return false;
  }
  larecomp::online::durable_detail::SyncDirectory(path);
  return true;
}

}  // namespace

Store::Store(fs::path dir) : dir_(std::move(dir)), awards_(dir_) {
  std::random_device rd;
  rng_.seed((static_cast<uint64_t>(rd()) << 32) ^ rd() ^ static_cast<uint64_t>(Now()));
}

void Store::AttachBoards(lb::Store* boards) {
  std::lock_guard<std::mutex> lock(mutex_);
  awards_.Attach(boards);
}

bool Store::Open(std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::error_code ec;
  fs::create_directories(dir_ / "files", ec);
  if (ec) {
    if (error) *error = "cannot create " + (dir_ / "files").string() + ": " + ec.message();
    return false;
  }
  if (!Load(error) || !RemoveUnreferencedFiles(error)) return false;
  // Recover existing tournament files at startup without settling any week.
  // Keep a new store lazy so files supplied before its first tournament request
  // are loaded in the usual way.
  for (const char* name : {"tournament_weeks.txt", "tournament_weeks.txt.bak",
                           "tournament_awards.txt", "tournament_awards.txt.bak"}) {
    std::error_code exists_error;
    if (fs::exists(dir_ / name, exists_error) || exists_error) {
      awards_.RewardsFor(0, (std::numeric_limits<int64_t>::min)(), nullptr);
      break;
    }
  }
  return true;
}

size_t Store::record_count() {
  std::lock_guard<std::mutex> lock(mutex_);
  return records_.size();
}

std::string Store::Summary() {
  std::lock_guard<std::mutex> lock(mutex_);
  size_t ratings = 0, rated = 0;
  for (const auto& [id, r] : ratings_) {
    ratings += r.size();
    rated += r.empty() ? 0 : 1;
  }
  return std::to_string(records_.size()) + " rides, " + std::to_string(ratings) + " ratings on " +
         std::to_string(rated) + " rides, " + std::to_string(Ranked(kDefaultMinRanked).size()) +
         " ranked";
}

Record* Store::FindById(uint32_t id) {
  if (!id) return nullptr;
  for (auto& r : records_)
    if (r.id == id) return &r;
  return nullptr;
}

Record* Store::FindByOwner(uint64_t owner) {
  if (!owner) return nullptr;
  for (auto& r : records_)
    if (r.owner == owner) return &r;
  return nullptr;
}

std::vector<const Record*> Store::Ranked(uint32_t min_ratings) const {
  const uint32_t floor = std::max<uint32_t>(min_ratings, 1);
  std::vector<const Record*> out;
  for (const auto& r : records_)
    if (r.num_ratings >= floor) out.push_back(&r);
  std::stable_sort(out.begin(), out.end(), [](const Record* a, const Record* b) {
    if (a->average != b->average) return a->average > b->average;
    if (a->num_ratings != b->num_ratings) return a->num_ratings > b->num_ratings;
    return a->id < b->id;
  });
  return out;
}

void Store::FillRanks(std::vector<Record>& out, uint32_t min_ratings) const {
  const auto ranked = Ranked(min_ratings);
  for (auto& r : out) {
    r.rank = 0;
    for (size_t i = 0; i < ranked.size(); ++i) {
      if (ranked[i]->id == r.id) {
        r.rank = static_cast<uint32_t>(i + 1);
        break;
      }
    }
  }
}

void Store::Recount(Record& r) {
  auto it = ratings_.find(r.id);
  r.num_ratings = 0;
  r.average = 0.0f;
  if (it == ratings_.end() || it->second.empty()) return;
  uint32_t sum = 0;
  for (const auto& [rater, v] : it->second) sum += v;
  r.num_ratings = static_cast<uint32_t>(it->second.size());
  r.average = static_cast<float>(sum) / static_cast<float>(r.num_ratings);
}

// ------------------------------------------------------------ files -------

bool Store::WriteFile(uint32_t id, const std::vector<uint8_t>& data, bool is_photo) {
  return larecomp::online::DurableWrite(dir_ / "files" / (Hex32(id) + (is_photo ? ".jpg" : ".car")), data);
}

bool Store::ReadFile(uint32_t id, std::vector<uint8_t>& data) {
  bool active = false;
  for (const auto& record : records_)
    for (uint32_t i = 0; i < record.file_count && i < kMaxFiles; ++i)
      if (record.file_ids[i] == id) active = true;
  if (!active) return false;
  for (const char* ext : {".car", ".jpg"}) {
    const fs::path p = dir_ / "files" / (Hex32(id) + ext);
    std::error_code ec;
    if (fs::exists(p, ec)) return ReadAll(p, data);
  }
  for (const char* ext : {".car.bak", ".jpg.bak"}) {
    const fs::path p = dir_ / "files" / (Hex32(id) + ext);
    std::error_code ec;
    if (fs::exists(p, ec)) return ReadAll(p, data);
  }
  return false;
}

bool Store::RemoveUnreferencedFiles(std::string* error) {
  // With no records loaded (a missing or empty database), keep every ride file
  // where it is: a restore can bring the index back without matching files lost.
  if (records_.empty()) return true;
  std::set<uint32_t> active;
  for (const auto& r : records_)
    for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) active.insert(r.file_ids[i]);

  std::error_code ec;
  const fs::path backup_db = dir_ / "rmr.db.bak";
  const bool have_backup = fs::exists(backup_db, ec);
  if (ec) {
    if (error) *error = "cannot inspect ride backup: " + ec.message();
    return false;
  }
  std::set<uint32_t> backup_ids;
  const bool backup_valid = have_backup && ReadDbReferencedFiles(backup_db, &backup_ids);
  fs::directory_iterator it(dir_ / "files", ec), end;
  while (!ec && it != end) {
    const fs::path path = it->path();
    const std::string name = path.filename().string();
    if (name.size() == 12 && (name.substr(8) == ".car" || name.substr(8) == ".jpg")) {
      char* after = nullptr;
      const auto number = std::strtoul(name.c_str(), &after, 16);
      const uint32_t id = static_cast<uint32_t>(number);
      if (after == name.c_str() + 8 && Hex32(id) == name.substr(0, 8) && !active.count(id)) {
        fs::path backup = path; backup += ".bak";
        const bool archived = have_backup && fs::exists(backup, ec);
        if (ec) break;
        if (backup_valid && backup_ids.count(id) && !archived) {
          // Keep the file the database backup still references for a restore.
          fs::rename(path, backup, ec);
          if (!ec) larecomp::online::durable_detail::SyncDirectory(path);
          if (ec) break;
        } else if (!MoveOrphanAside(dir_ / "files.orphan", path, error)) {
          return false;
        }
      }
    }
    it.increment(ec);
  }
  if (ec) {
    if (error) *error = "cannot clean unreferenced ride files: " + ec.message();
    return false;
  }
  if (backup_valid) PruneArchivedFiles();
  return true;
}

void Store::ArchiveFiles(const Record& r) {
  for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) {
    for (const char* ext : {".car", ".jpg"}) {
      const fs::path path = dir_ / "files" / (Hex32(r.file_ids[i]) + ext);
      std::error_code ec;
      if (!fs::exists(path, ec) || ec) continue;
      fs::path backup = path; backup += ".bak";
      fs::rename(path, backup, ec);
      if (!ec) larecomp::online::durable_detail::SyncDirectory(path);
    }
  }
}

// A database backup can reference the files of the previous ride. Keep those
// files until a later database backup no longer references them.
void Store::PruneArchivedFiles() {
  std::set<uint32_t> keep;
  if (!ReadDbReferencedFiles(dir_ / "rmr.db.bak", &keep)) return;
  auto keep_files = [&](const Record& r) {
    for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) keep.insert(r.file_ids[i]);
  };
  for (const auto& r : records_) keep_files(r);
  std::error_code ec;
  fs::directory_iterator it(dir_ / "files", ec), end;
  while (!ec && it != end) {
    const std::string name = it->path().filename().string();
    if (name.size() == 16 && (name.substr(8) == ".car.bak" || name.substr(8) == ".jpg.bak")) {
      char* after = nullptr;
      const unsigned long number = std::strtoul(name.c_str(), &after, 16);
      const uint32_t id = static_cast<uint32_t>(number);
      if (after == name.c_str() + 8 && Hex32(id) == name.substr(0, 8) && !keep.count(id)) {
        std::error_code ignored;
        fs::remove(it->path(), ignored);
      }
    }
    it.increment(ec);
  }
}

void Store::DeleteFiles(const Record& r) {
  std::error_code ec;
  for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) {
    for (const char* ext : {".car", ".jpg"})
      fs::remove(dir_ / "files" / (Hex32(r.file_ids[i]) + ext), ec);
  }
}

// File 0 (the car) is mandatory; photos are kept only while each one is a
// non-empty JPEG, because the game requires the listed files to be contiguous
// with non-zero ids and sizes.
bool Store::StoreFiles(const Request& req, Record& r, std::string* why) {
  if (req.files.empty() || req.files[0].empty() || req.files[0].size() > kMaxCarBytes) {
    if (why) *why = "missing or oversized vehicle data";
    return false;
  }
  r.file_count = 0;
  r.file_ids.fill(0);
  r.file_sizes.fill(0);
  for (size_t i = 0; i < req.files.size() && i < kMaxFiles; ++i) {
    const auto& d = req.files[i];
    if (i > 0 && (d.empty() || d.size() > kMaxPhotoBytes || !IsJpeg(d))) break;
    if (next_file_ > kMaxSeq) {
      DeleteFiles(r);
      if (why) *why = "file id space exhausted";
      return false;
    }
    const uint32_t id = kIdTag | next_file_++;
    if (!WriteFile(id, d, i > 0)) {
      DeleteFiles(r);
      if (why) *why = "cannot write " + Hex32(id);
      return false;
    }
    r.file_ids[r.file_count] = id;
    r.file_sizes[r.file_count] = static_cast<uint32_t>(d.size());
    ++r.file_count;
  }
  return true;
}

// ------------------------------------------------------------ index -------

bool Store::SaveNow() {
  std::lock_guard<std::mutex> lock(mutex_);
  return Save();
}

bool Store::Save() {
  Writer w;
  w.U32(kDbMagic);
  w.U32(kDbVersion);
  w.U32(next_record_);
  w.U32(next_file_);
  w.U32(static_cast<uint32_t>(records_.size()));
  for (const auto& r : records_) WriteRecord(w, r);
  w.U32(static_cast<uint32_t>(ratings_.size()));
  for (const auto& [id, raters] : ratings_) {
    w.U32(id);
    w.U32(static_cast<uint32_t>(raters.size()));
    for (const auto& [rater, v] : raters) {
      w.U64(rater);
      w.U8(v);
    }
  }
  return larecomp::online::DurableWrite(dir_ / "rmr.db", w.buffer());
}

bool Store::Load(std::string* error) {
  records_.clear();
  ratings_.clear();
  next_record_ = next_file_ = 1;
  const fs::path path = dir_ / "rmr.db";
  const fs::path backup = dir_ / "rmr.db.bak";
  std::error_code ec;
  const bool exists = fs::exists(path, ec);
  if (ec) { if (error) *error = "cannot inspect " + path.string(); return false; }
  const bool backup_exists = fs::exists(backup, ec);
  if (ec) { if (error) *error = "cannot inspect " + backup.string(); return false; }
  if (!exists && !backup_exists) return true;
  std::vector<uint8_t> bytes;
  auto parse = [&](const fs::path& file) {
    records_.clear(); ratings_.clear(); next_record_ = next_file_ = 1;
    bytes.clear();
    if (!ReadAll(file, bytes)) return false;
    Reader rd(bytes.data(), bytes.size());
    uint32_t magic, version, nrec, nrated;
    bool ok = rd.U32(magic) && magic == kDbMagic && rd.U32(version) && version == kDbVersion &&
              rd.U32(next_record_) && rd.U32(next_file_) && rd.U32(nrec);
    for (uint32_t i = 0; ok && i < nrec; ++i) {
      Record r;
      ok = ReadRecord(rd, r);
      if (ok) records_.push_back(std::move(r));
    }
    ok = ok && rd.U32(nrated);
    for (uint32_t i = 0; ok && i < nrated; ++i) {
      uint32_t id, n;
      ok = rd.U32(id) && rd.U32(n);
      Ratings& raters = ratings_[id];
      for (uint32_t j = 0; ok && j < n; ++j) {
        uint64_t rater;
        uint8_t v;
        ok = rd.U64(rater) && rd.U8(v);
        if (ok) raters[rater] = v;
      }
    }
    if (!ok || !rd.AtEnd()) {
      records_.clear();
      ratings_.clear();
      return false;
    }
    for (auto& r : records_) Recount(r);
    return true;
  };
  if (exists && parse(path)) return true;
  if (!backup_exists || !parse(backup)) {
    if (error) *error = "cannot load " + path.string() + " or " + backup.string();
    return false;
  }
  // Restore before any new save can rotate the damaged primary into the backup.
  if (!larecomp::online::DurableWrite(path, bytes, false, false)) {
    if (error) *error = "cannot restore " + path.string() + " from " + backup.string();
    return false;
  }
  std::fprintf(stderr, "Rate My Ride: restored %s from %s\n", path.string().c_str(), backup.string().c_str());
  return true;
}

// ------------------------------------------------------------ writes ------

Response Store::Upload(const Request& req, uint64_t requester, std::string& log) {
  if (Record* existing = FindByOwner(requester)) return Overwrite(req, requester, *existing, log);

  Response resp;
  if (req.userdata.size() > kUserDataMax || next_record_ > kMaxSeq) {
    resp.err = kInvalidArgs;
    return resp;
  }
  Record r;
  r.owner = requester;
  r.gamertag = SanitizeGamertag(req.gamertag);
  r.content = static_cast<uint8_t>(req.content & 31);
  r.userdata = req.userdata;
  std::string why;
  const uint32_t old_next_file = next_file_;
  if (!StoreFiles(req, r, &why)) {
    next_file_ = old_next_file;
    log += " rejected: " + why;
    resp.err = kInvalidArgs;
    return resp;
  }
  r.id = kIdTag | next_record_++;
  r.created = r.updated = Now();
  records_.push_back(r);
  if (!Save()) {
    records_.pop_back();
    --next_record_;
    next_file_ = old_next_file;
    DeleteFiles(r);
    resp.err = kUnknown;
    log += " (SAVE FAILED)";
    return resp;
  }
  log += " -> new ride " + Hex32(r.id) + " '" + r.gamertag + "' files=" + std::to_string(r.file_count);
  resp.records.push_back(r);
  FillRanks(resp.records, kDefaultMinRanked);
  return resp;
}

Response Store::Overwrite(const Request& req, uint64_t requester, Record& r, std::string& log) {
  Response resp;
  if (r.owner != requester || req.userdata.size() > kUserDataMax) {
    resp.err = kNotAllowed;
    return resp;
  }
  Record nr = r;  // keeps id, owner and creation time
  nr.gamertag = SanitizeGamertag(req.gamertag);
  nr.content = static_cast<uint8_t>(req.content & 31);
  nr.userdata = req.userdata;
  // A new upload starts with no sales; keep paying out sales of the old ride
  // that the owner has not collected yet.
  if (r.userdata.size() >= kUdUsedBytes && nr.userdata.size() >= kUdUsedBytes) {
    const uint32_t owed = LoadBe32(&r.userdata[kUdPendingReward]) +
                          LoadBe32(&nr.userdata[kUdPendingReward]);
    StoreBe32(&nr.userdata[kUdPendingReward], owed);
  }
  std::string why;
  const uint32_t old_next_file = next_file_;
  if (!StoreFiles(req, nr, &why)) {
    next_file_ = old_next_file;
    log += " rejected: " + why;
    resp.err = kInvalidArgs;
    return resp;
  }
  const Record old = r;
  const auto old_ratings = ratings_.find(r.id);
  const bool had_ratings = old_ratings != ratings_.end();
  const Ratings previous_ratings = had_ratings ? old_ratings->second : Ratings{};
  ratings_.erase(r.id);
  nr.num_ratings = 0;
  nr.average = 0.0f;
  nr.updated = Now();
  r = nr;
  if (!Save()) {
    r = old;
    if (had_ratings) ratings_[old.id] = previous_ratings;
    next_file_ = old_next_file;
    DeleteFiles(nr);
    resp.err = kUnknown;
    log += " (SAVE FAILED)";
    return resp;
  }
  ArchiveFiles(old);
  PruneArchivedFiles();
  log += " -> replaced ride " + Hex32(r.id) + " '" + r.gamertag + "' files=" +
         std::to_string(r.file_count) + " (ratings reset)";
  resp.records.push_back(r);
  FillRanks(resp.records, kDefaultMinRanked);
  return resp;
}

// ------------------------------------------------------------ dispatch ----

Response Store::Handle(const Request& req, std::string* log_line) {
  std::lock_guard<std::mutex> lock(mutex_);
  const uint64_t me = OwnerKeyFromToken(req.token);
  Response resp;
  std::string log = std::string(OpName(req.op)) + " by " + Hex64(me).substr(0, 8);

  switch (req.op) {
    case Op::kTableSize:
      resp.count = static_cast<uint32_t>(Ranked(req.min_ratings).size());
      log += " -> " + std::to_string(resp.count);
      break;

    case Op::kByOwner: {
      const size_t max = std::clamp<size_t>(req.count, 1, kMaxPage);
      for (const auto& r : records_)
        if (r.owner == req.owner && resp.records.size() < max) resp.records.push_back(r);
      FillRanks(resp.records, kDefaultMinRanked);
      log += " owner=" + Hex64(req.owner).substr(0, 8) + " -> " + std::to_string(resp.records.size());
      break;
    }

    case Op::kRandom: {
      std::vector<const Record*> fresh, seen;
      for (const auto& r : records_) {
        if (r.owner == me) continue;
        if (req.content_mask && r.content < 32 && !((req.content_mask >> r.content) & 1)) continue;
        if (r.num_ratings < req.min_ratings) continue;
        if (req.max_ratings && r.num_ratings > req.max_ratings) continue;
        auto it = ratings_.find(r.id);
        const bool rated = it != ratings_.end() && it->second.count(me);
        (rated ? seen : fresh).push_back(&r);
      }
      std::shuffle(fresh.begin(), fresh.end(), rng_);
      std::shuffle(seen.begin(), seen.end(), rng_);
      const size_t want = std::clamp<size_t>(req.count, 1, kMaxRandomCandidates);
      for (const auto* list : {&fresh, &seen})
        for (const Record* r : *list)
          if (resp.records.size() < want) resp.records.push_back(*r);
      FillRanks(resp.records, kDefaultMinRanked);
      log += " max_ratings=" + std::to_string(req.max_ratings) + " -> " +
             std::to_string(resp.records.size()) + " (" + std::to_string(fresh.size()) +
             " unrated by requester)";
      break;
    }

    case Op::kByRank: {
      const auto ranked = Ranked(req.min_ratings);
      const size_t start = req.start ? req.start : 1;
      const size_t count = std::clamp<size_t>(req.count, 1, kMaxPage);
      for (size_t i = start - 1; i < ranked.size() && resp.records.size() < count; ++i) {
        Record r = *ranked[i];
        r.rank = static_cast<uint32_t>(i + 1);
        resp.records.push_back(std::move(r));
      }
      log += " from #" + std::to_string(start) + " -> " + std::to_string(resp.records.size()) +
             " of " + std::to_string(ranked.size());
      break;
    }

    case Op::kRate: {
      Record* r = FindById(req.record_id);
      if (!r) r = FindByOwner(req.owner);
      if (!r) {
        resp.err = kFileNotFound;  // soft failure in the game
        log += " " + Hex32(req.record_id) + " -> no such ride";
        break;
      }
      if (r->owner == me) {
        resp.err = kInvalidArgs;  // soft failure; the game never offers it
        log += " -> own ride refused";
        break;
      }
      const uint8_t v = static_cast<uint8_t>(std::clamp<int>(req.rating, 1, 10));
      const Record old = *r;
      const auto previous = ratings_.find(r->id);
      const bool had_ratings = previous != ratings_.end();
      const Ratings old_ratings = had_ratings ? previous->second : Ratings{};
      ratings_[r->id][me] = v;
      Recount(*r);
      if (!Save()) {
        *r = old;
        if (had_ratings) ratings_[r->id] = old_ratings;
        else ratings_.erase(r->id);
        resp.err = kUnknown;
        log += " (SAVE FAILED)";
        break;
      }
      resp.num_ratings = r->num_ratings;
      resp.average = r->average;
      resp.records.push_back(*r);
      FillRanks(resp.records, kDefaultMinRanked);
      char buf[96];
      std::snprintf(buf, sizeof(buf), " %s = %u -> %.2f over %u", Hex32(r->id).c_str(), v,
                    r->average, r->num_ratings);
      log += buf;
      break;
    }

    case Op::kUpload:
      resp = Upload(req, me, log);
      break;

    case Op::kOverwrite: {
      Record* r = FindById(req.record_id);
      if (!r || r->owner != me) r = FindByOwner(me);
      resp = r ? Overwrite(req, me, *r, log) : Upload(req, me, log);
      break;
    }

    case Op::kUserData: {
      Record* r = FindById(req.record_id);
      if (!r) r = FindByOwner(req.owner);
      if (!r) {
        resp.err = kFileNotFound;
        log += " " + Hex32(req.record_id) + " -> no such ride";
        break;
      }
      const Record old = *r;
      if (r->owner == me) {
        if (req.userdata.size() > kUserDataMax) {
          resp.err = kInvalidArgs;
          break;
        }
        r->userdata = req.userdata;
        log += " owner update " + Hex32(r->id);
      } else {
        // Purchase. Count it here instead of trusting the buyer's copy of the
        // counters, so two buyers at once both count.
        if (r->userdata.size() < kUdUsedBytes || !LoadBe32(&r->userdata[kUdForSale])) {
          resp.err = kNotAllowed;
          log += " purchase of " + Hex32(r->id) + " refused: not for sale";
          break;
        }
        StoreBe32(&r->userdata[kUdPurchases], LoadBe32(&r->userdata[kUdPurchases]) + 1);
        StoreBe32(&r->userdata[kUdPendingReward], LoadBe32(&r->userdata[kUdPendingReward]) + 1);
        log += " purchase of " + Hex32(r->id) + " (sold " +
               std::to_string(LoadBe32(&r->userdata[kUdPurchases])) + "x)";
      }
      r->updated = Now();
      if (!Save()) {
        *r = old;
        resp.err = kUnknown;
        log += " (SAVE FAILED)";
        break;
      }
      resp.records.push_back(*r);
      FillRanks(resp.records, kDefaultMinRanked);
      break;
    }

    case Op::kDownload:
      if (!IsRmrId(req.file_id) || !ReadFile(req.file_id, resp.data)) {
        resp.err = kFileNotFound;
        log += " " + Hex32(req.file_id) + " -> not found";
      } else if (req.max_bytes && resp.data.size() > req.max_bytes) {
        resp.err = kBufferOverflow;
        resp.data.clear();
        log += " " + Hex32(req.file_id) + " -> larger than the game buffer";
      } else {
        log += " " + Hex32(req.file_id) + " -> " + std::to_string(resp.data.size()) + " bytes";
      }
      break;

    case Op::kTournament: {
      const tournament::Definition d =
          tournament::Current(static_cast<int64_t>(std::time(nullptr)), dir_);
      resp.data = tournament::EncodeGuest(d);
      resp.count = d.week;
      awards_.NoteServed(d);
      log += " week " + std::to_string(d.week) + " -> '" + d.name + "' slot " +
             std::to_string(d.table_id);
      break;
    }

    case Op::kRewards: {
      const uint32_t mask = awards_.RewardsFor(me, static_cast<int64_t>(std::time(nullptr)), &log);
      if (mask) {
        resp.data = tournament::EncodeRewardsFile(mask);
        resp.count = mask;
      }
      log += " -> mask " + std::to_string(mask);
      break;
    }
  }

  if (resp.err != kOk) log += " [err " + std::to_string(resp.err) + "]";
  if (log_line) *log_line = log;
  return resp;
}

std::vector<uint8_t> Store::HandleWire(const std::vector<uint8_t>& body, std::string* log_line) {
  Request req;
  Response resp;
  if (!DecodeRequest(body, req)) {
    resp.err = kInvalidArgs;
    if (log_line) *log_line = "malformed request (" + std::to_string(body.size()) + " bytes)";
  } else {
    resp = Handle(req, log_line);
  }
  return EncodeResponse(resp);
}

}  // namespace rmr
