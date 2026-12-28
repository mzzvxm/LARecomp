// One line in the log with the game's memory and the PC's, so a log from a player whose game ran out of memory says what grew.
//
// Written at the start, when a career has loaded into the world, on opening and closing the garage, every five minutes, and
// whenever the game has grown by 1 GiB since the last line. A thread of its own asks once a second (render_phases.cpp).
// The first video memory failure writes the same figures (gpu/device.cpp).
//
// Linux reads /proc/self/status, /proc/meminfo and the control group's limit (a Flatpak or a Steam container can have its own);
// Windows asks the system. macOS writes nothing. GPU buffers that a Linux driver keeps outside the process are not in its
// resident figure; they do lower the PC's available memory.
//
// The parsing, the wording and the timing are here without a system call, so memory_line_test.cpp checks them.
#pragma once

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace larecomp::memline {

using Bytes = std::optional<uint64_t>;  // empty: the system did not say

struct Reading {
  // The game. resident includes shared pages; anonymous and shared are Linux's split of it, committed is Windows' private commit.
  Bytes resident, peak_resident, swapped, anonymous, shared, committed;
  // The PC. commit_* is Windows' commit limit, swap_* Linux's swap.
  Bytes ram_total, ram_available, swap_total, swap_free, commit_total, commit_free;
  // The tightest control group limit above the game, and what that group uses.
  Bytes group_limit, group_used;
  // Least headroom across ancestors, including reclaimable inactive file pages.
  Bytes group_available;

  bool empty() const { return !resident && !ram_total; }
};

inline void AccountGroup(Reading& r, uint64_t limit, Bytes used, uint64_t inactive) {
  if (!r.group_limit || limit < *r.group_limit) {
    r.group_limit = limit;
    r.group_used = used;
  }
  const auto charged = used ? *used - std::min(*used, inactive) : limit;
  const auto available = limit - std::min(limit, charged);
  if (!r.group_available || available < *r.group_available) r.group_available = available;
}

// "Key:   123 kB" in a /proc file, in bytes. The key is matched at the start of a line.
inline Bytes ProcField(std::string_view text, std::string_view key) {
  for (size_t at = 0; at < text.size();) {
    size_t end = text.find('\n', at);
    if (end == std::string_view::npos) end = text.size();
    std::string_view line = text.substr(at, end - at);
    at = end + 1;
    if (line.size() <= key.size() || line.substr(0, key.size()) != key || line[key.size()] != ':') continue;
    line.remove_prefix(key.size() + 1);
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
    uint64_t kib = 0;
    if (std::from_chars(line.data(), line.data() + line.size(), kib).ec != std::errc{}) return std::nullopt;
    return kib * 1024;
  }
  return std::nullopt;
}

inline void ParseStatus(std::string_view status, Reading& into) {
  into.resident = ProcField(status, "VmRSS");
  into.peak_resident = ProcField(status, "VmHWM");
  into.swapped = ProcField(status, "VmSwap");
  into.anonymous = ProcField(status, "RssAnon");
  into.shared = ProcField(status, "RssShmem");
}

inline void ParseMeminfo(std::string_view meminfo, Reading& into) {
  into.ram_total = ProcField(meminfo, "MemTotal");
  into.ram_available = ProcField(meminfo, "MemAvailable");
  into.swap_total = ProcField(meminfo, "SwapTotal");
  into.swap_free = ProcField(meminfo, "SwapFree");
}

// The process's group in the unified hierarchy, from /proc/self/cgroup ("0::/user.slice/x.scope"). Empty: there is none.
inline std::string CgroupPath(std::string_view cgroup) {
  for (size_t at = 0; at < cgroup.size();) {
    size_t end = cgroup.find('\n', at);
    if (end == std::string_view::npos) end = cgroup.size();
    const std::string_view line = cgroup.substr(at, end - at);
    at = end + 1;
    if (line.substr(0, 3) == "0::" && line.size() > 3 && line[3] == '/') return std::string(line.substr(3));
  }
  return {};
}

// memory.max and memory.current: a number of bytes, or "max" for no limit.
inline Bytes CgroupValue(std::string_view text) {
  uint64_t value = 0;
  if (std::from_chars(text.data(), text.data() + text.size(), value).ec != std::errc{}) return std::nullopt;
  return value;
}

// The path's parent, "" above the root: "/a/b" -> "/a" -> "/" -> "".
inline std::string CgroupParent(std::string_view path) {
  if (path.size() <= 1) return {};
  const size_t slash = path.find_last_of('/');
  return std::string(slash == 0 ? path.substr(0, 1) : path.substr(0, slash));
}

// The text after "[memory] <reason>: ". Only what the system said is written.
inline std::string Format(const Reading& r) {
  auto mib = [](uint64_t bytes) { return std::to_string(bytes >> 20); };
  std::string game, pc;
  auto add = [&](std::string& to, const Bytes& value, const char* what) {
    if (!value) return;
    if (!to.empty()) to += ", ";
    to += mib(*value) + " MiB " + what;
  };
  add(game, r.resident, "resident");
  add(game, r.peak_resident, "resident at the peak");
  add(game, r.swapped, "swapped");
  add(game, r.anonymous, "of it private");
  add(game, r.shared, "of it shared");
  add(game, r.committed, "committed");
  auto pair = [&](const Bytes& free, const Bytes& total, const char* what) {
    if (!free && !total) return;
    if (!pc.empty()) pc += ", ";
    pc += (free ? mib(*free) : "?") + " of " + (total ? mib(*total) : "?") + " MiB of " + what;
  };
  pair(r.ram_available, r.ram_total, "RAM available");
  pair(r.swap_free, r.swap_total, "swap free");
  pair(r.commit_free, r.commit_total, "commit free");
  std::string out = "this process " + (game.empty() ? std::string("unknown") : game) + "; PC " + (pc.empty() ? std::string("unknown") : pc);
  if (r.group_limit) out += "; control group limit " + mib(*r.group_limit) + " MiB (" + (r.group_used ? mib(*r.group_used) : "?") + " MiB used)";
  return out;
}

// What the game holds, for the growth rule: in RAM and swapped out, or committed, whichever is more.
inline uint64_t Footprint(const Reading& r) {
  return (std::max)(r.resident.value_or(0) + r.swapped.value_or(0), r.committed.value_or(0));
}

inline constexpr std::chrono::seconds kEvery{300};
inline constexpr uint64_t kGrowth = 1ull << 30;

// When a line is due. Asked about once a second; it remembers what it answered yes to.
struct Schedule {
  bool started = false, world = false, garage = false;
  std::chrono::seconds last{0};
  uint64_t footprint = 0;

  // Why to write a line now, or nullptr.
  const char* Due(std::chrono::seconds now, uint64_t bytes, bool in_world, bool in_garage) {
    const char* why = nullptr;
    if (!started) why = "start";
    else if (in_world && !world) why = "career loaded";
    else if (in_garage != garage) why = in_garage ? "garage opened" : "garage closed";
    else if (bytes >= footprint + kGrowth) why = "grew by 1 GiB";
    else if (now - last >= kEvery) why = "every 5 minutes";
    started = true;
    world = world || in_world;
    garage = in_garage;
    if (why) {
      last = now;
      footprint = bytes;
    }
    return why;
  }
};

// The figures now (memory_line.cpp). Empty on a system it cannot read.
Reading Read();

// Called about once a second from a thread that may wait on a file; writes and flushes the line when one is due.
void Tick(bool in_world, bool in_garage);

}  // namespace larecomp::memline
