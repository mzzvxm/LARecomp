#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "mc_engine/cinematic/director/json.h"

namespace mcla::gpu::denoiser_reference {

inline constexpr uint32_t kBatches = 16;
inline constexpr uint32_t kMaxPixels = 65'536;
using Crop = std::array<uint32_t, 4>;
using Seeds = std::array<uint32_t, kBatches>;

struct Result {
  mc::cinematic::director::Json facts;
  std::vector<uint8_t> bytes;
};

// One debug session, owned by the Director. Results become visible only after
// the render frame carrying the readback has completed.
bool Active();
bool ReplayFeeding();
void RefuseReplay();
void WaitForCity();
void EndCityWait();
mc::cinematic::director::Json CityStatus();
std::string Watch(const Crop& crop, uint32_t capture_offset, bool capture_apply);
std::string Stage(const Seeds& seeds, uint32_t rays_per_group, uint64_t source_frame, uint64_t source_update);
std::string Live(uint32_t frames, bool hold_probes);
std::string Restart();
void Cancel();
enum class Payload { kSource, kStage, kLive, kApplied };
std::shared_ptr<const Result> Poll(Payload payload, std::string& error, mc::cinematic::director::Json& details);

}  // namespace mcla::gpu::denoiser_reference
