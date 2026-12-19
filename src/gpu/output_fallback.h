#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "crash_diag_rules.h"

namespace mcla::gpu::output_fallback {

enum class Kind : uint8_t { kTarget, kResolve, kUi, kPresentPair, kUpscaler, kFramebuffer };

inline const char* Name(Kind kind) {
  switch (kind) {
    case Kind::kTarget: return "render target";
    case Kind::kResolve: return "resolve product";
    case Kind::kUi: return "UI layer";
    case Kind::kPresentPair: return "frame generation image";
    case Kind::kUpscaler: return "upscaler";
    case Kind::kFramebuffer: return "framebuffer";
  }
  return "output";
}

// Present images follow the window, but a failure belongs to the renderer's
// output size, which can be smaller than that window or the generated image.
template <typename Notify>
inline bool PresentImagesAvailable(bool ready, uint32_t output_width, uint32_t output_height,
                                   Notify&& notify) {
  if (!ready) notify(output_width, output_height, Kind::kPresentPair);
  return ready;
}

// A Metal registry ID identifies a device across processes, but its API does
// not promise that the ID survives a reboot. Apple Silicon has one integrated
// GPU; its name and reported driver version are stable across game launches.
inline std::string DeviceKey(std::string_view name, uint64_t driver_version) {
  if (name.empty() || name == "Unknown") return {};
  return std::string(name) + ";" + std::to_string(driver_version);
}

// Metal's reported driver version is constant. The OS build identifies the
// system-supplied Metal driver; without it, do not admit large output.
inline std::string MetalDeviceKey(std::string_view name, uint64_t driver_version,
                                  std::string_view os_build) {
  const std::string device = DeviceKey(name, driver_version);
  if (device.empty() || os_build.empty()) return {};
  return device + ";" + std::string(os_build);
}

struct Key {
  std::string device;
  std::string build;
  uint32_t width = 0;
  uint32_t height = 0;
};

enum class Match : uint8_t { kNo, kYes, kUnavailable };

// The caller holds the shared marker lock. Lines for other builds naturally
// stop applying after an update, while records for other devices and sizes
// remain available. The file is renderer state, never a player's settings.
inline Match ReadLocked(const std::filesystem::path& path, const Key& key,
                        std::error_code& error) {
  error.clear();
  if (!std::filesystem::exists(path, error)) {
    return error ? Match::kUnavailable : Match::kNo;
  }
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    error = std::make_error_code(std::errc::io_error);
    return Match::kUnavailable;
  }
  std::string line;
  while (std::getline(file, line)) {
    std::string device, build;
    uint32_t width, height, kind;
    std::istringstream fields(line);
    if (!(fields >> std::quoted(device) >> std::quoted(build) >> width >> height >> kind) ||
        (fields >> std::ws && !fields.eof()) || kind > static_cast<uint32_t>(Kind::kFramebuffer)) {
      continue;
    }
    if (device == key.device && build == key.build && width == key.width && height == key.height) {
      return Match::kYes;
    }
  }
  if (!file.eof()) {
    error = std::make_error_code(std::errc::illegal_byte_sequence);
    return Match::kUnavailable;
  }
  return Match::kNo;
}

inline Match Read(const std::filesystem::path& path, const Key& key, std::error_code& error) {
  error.clear();
  if (path.empty()) {
    error = std::make_error_code(std::errc::invalid_argument);
    return Match::kUnavailable;
  }
  const device_fault::LossMarkerLock lock(path, error);
  return error ? Match::kUnavailable : ReadLocked(path, key, error);
}

inline bool Record(const std::filesystem::path& path, const Key& key, Kind kind,
                   std::error_code& error) {
  error.clear();
  if (path.empty() || key.device.empty() || key.build.empty() || !key.width || !key.height) {
    error = std::make_error_code(std::errc::invalid_argument);
    return false;
  }
  const device_fault::LossMarkerLock lock(path, error);
  if (error) return false;
  const Match old = ReadLocked(path, key, error);
  if (old == Match::kUnavailable) return false;
  if (old == Match::kYes) return true;
  std::ofstream file(path, std::ios::binary | std::ios::app);
  // A previous interrupted write may have left a partial final line.
  file << '\n' << std::quoted(key.device) << ' ' << std::quoted(key.build) << ' '
       << key.width << ' ' << key.height << ' ' << unsigned(kind) << '\n';
  file.close();
  if (!file) error = std::make_error_code(std::errc::io_error);
  return !error;
}

// Cache what was present before this session wrote a record. A failure affects
// the next launch, not a later resize in the session that recorded it. The
// caller serializes access when failures can arrive from another thread.
class Session {
 public:
  Session(std::filesystem::path path, std::string device, std::string build)
      : path_(std::move(path)), device_(std::move(device)), build_(std::move(build)) {}

  const std::filesystem::path& path() const { return path_; }

  Match Previous(uint32_t width, uint32_t height, std::error_code& error) {
    const auto size = std::pair{width, height};
    const auto found = previous_.find(size);
    if (found != previous_.end()) {
      error = found->second.error;
      return found->second.match;
    }
    const Match match = Read(path_, {device_, build_, width, height}, error);
    previous_.emplace(size, Result{match, error});
    return match;
  }

  bool Remember(uint32_t width, uint32_t height, Kind kind, std::error_code& error) {
    if (Previous(width, height, error) == Match::kUnavailable) return false;
    return Record(path_, {device_, build_, width, height}, kind, error);
  }

 private:
  struct Result { Match match; std::error_code error; };
  std::filesystem::path path_;
  std::string device_, build_;
  std::map<std::pair<uint32_t, uint32_t>, Result> previous_;
};

}  // namespace mcla::gpu::output_fallback
