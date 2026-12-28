// The system calls behind memory_line.h.

#include "memory_line.h"
#include <sstream>

#include <cstdio>

#include <rex/logging/log_category.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace larecomp::memline {

namespace {

#if defined(__linux__)
// A /proc or /sys file, whole: they report no size, so it is read until it ends. Empty when it cannot be opened.
std::string ReadFile(const std::string& path) {
  std::string out;
  if (std::FILE* file = std::fopen(path.c_str(), "r")) {
    char block[4096];
    for (size_t n; (n = std::fread(block, 1, sizeof(block), file)) > 0 && out.size() < (1u << 16);) out.append(block, n);
    std::fclose(file);
  }
  return out;
}

// The smallest memory.max from the process's group up to the root: a parent's limit holds its children too.
void ReadGroup(Reading& into) {
  for (std::string path = CgroupPath(ReadFile("/proc/self/cgroup")); !path.empty(); path = CgroupParent(path)) {
    const std::string folder = "/sys/fs/cgroup" + (path == "/" ? std::string() : path);
    const Bytes limit = CgroupValue(ReadFile(folder + "/memory.max"));
    if (!limit) continue;
    const Bytes used = CgroupValue(ReadFile(folder + "/memory.current"));
    std::istringstream stats(ReadFile(folder + "/memory.stat"));
    std::string key;
    uint64_t value, inactive = 0;
    while (stats >> key >> value) {
      if (key == "inactive_file") inactive = value;
    }
    AccountGroup(into, *limit, used, inactive);
  }
}
#endif

}  // namespace

Reading Read() {
  Reading r;
#if defined(_WIN32)
  PROCESS_MEMORY_COUNTERS_EX process = {};
  process.cb = sizeof(process);
  if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&process), sizeof(process))) {
    r.resident = process.WorkingSetSize;
    r.peak_resident = process.PeakWorkingSetSize;
    r.committed = process.PrivateUsage;
  }
  MEMORYSTATUSEX pc = {};
  pc.dwLength = sizeof(pc);
  if (GlobalMemoryStatusEx(&pc)) {
    r.ram_total = pc.ullTotalPhys;
    r.ram_available = pc.ullAvailPhys;
    r.commit_total = pc.ullTotalPageFile;
    r.commit_free = pc.ullAvailPageFile;
  }
#elif defined(__linux__)
  ParseStatus(ReadFile("/proc/self/status"), r);
  ParseMeminfo(ReadFile("/proc/meminfo"), r);
  ReadGroup(r);
#endif
  return r;
}

void Tick(bool in_world, bool in_garage) {
  static Schedule schedule;  // one caller: the line's thread (render_phases.cpp)
  const Reading r = Read();
  if (r.empty()) return;
  const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch());
  if (const char* why = schedule.Due(now, Footprint(r), in_world, in_garage)) {
    REXLOG_INFO("[memory] {}: {}", why, Format(r));
    // The log is flushed only at errors, and a system that runs out of memory kills the game without one.
    rex::log::Flush();
  }
}

}  // namespace larecomp::memline
