// Coverage of Bend's dispatch list, including the shader's pixel projection.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../../thirdparty/bend-sss/bend_sss_cpu.h"
#include "contact_trace_bend.h"
#include "contact_trace_bend_barriers.h"
#include "hlsl/ao_contact_flags.hlsli"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
constexpr int kWave = 64;
int Sign(int x) { return (x > 0) - (x < 0); }

bool Check(const char* name, std::array<float, 4> light, int width, int height) {
  int size[2] = {width, height};
  int min[2] = {0, 0}, max[2] = {width, height};
  const Bend::DispatchList list = Bend::BuildDispatchList(light.data(), size, min, max);
  if (list.DispatchCount < 1 || list.DispatchCount > 8) return false;
  std::vector<unsigned> writes(width * height);
  unsigned outside = 0;
  const float lx = list.LightCoordinate_Shader[0];
  const float ly = list.LightCoordinate_Shader[1];
  const float cx = std::floor(lx) + 0.5f;
  const float cy = std::floor(ly) + 0.5f;
  for (int d = 0; d < list.DispatchCount; ++d) {
    const auto& dispatch = list.Dispatch[d];
    if (dispatch.WaveCount[0] != kWave || dispatch.WaveCount[1] <= 0 || dispatch.WaveCount[2] <= 0) return false;
    for (int z = 0; z < dispatch.WaveCount[2]; ++z) {
      for (int y = 0; y < dispatch.WaveCount[1]; ++y) {
        for (int x = 0; x < dispatch.WaveCount[0]; ++x) {
          int px = y * kWave + dispatch.WaveOffset_Shader[0];
          int py = z * kWave + dispatch.WaveOffset_Shader[1];
          int sx = Sign(px), sy = Sign(py);
          bool horizontal = std::abs(px + sy) < std::abs(py - sx);
          px += horizontal ? sy * x : 0;
          py += horizontal ? 0 : -sx * x;
          bool major_x = std::abs(px) > std::abs(py);
          float major = static_cast<float>(major_x ? px : py);
          float fraction = major_x ? lx - cx : ly - cy;
          fraction = major > 0 ? -fraction : fraction;
          float denominator = std::abs(major) + fraction;
          if (denominator == 0.0f) return false;
          float t = (std::abs(major) - kWave + fraction) / denominator;
          float start_x = px + cx, start_y = py + cy;
          float end_x = lx + (start_x - lx) * t, end_y = ly + (start_y - ly) * t;
          for (int lane = 0; lane < kWave; ++lane) {
            int step = lane ^ (list.LightCoordinate_Shader[3] > 0 ? 0 : kWave - 1);
            float f = static_cast<float>(step) / kWave;
            int ix = static_cast<int>(std::floor(start_x + (end_x - start_x) * f));
            int iy = static_cast<int>(std::floor(start_y + (end_y - start_y) * f));
            if (ix >= 0 && ix < width && iy >= 0 && iy < height) ++writes[iy * width + ix];
            else ++outside;
          }
        }
      }
    }
  }
  unsigned raw_missing = 0;
  for (unsigned n : writes) raw_missing += n == 0;
  // The prepare pass clears the radial singularity to lit when no ray covers it.
  int light_x = static_cast<int>(std::floor(lx)), light_y = static_cast<int>(std::floor(ly));
  const bool light_inside = light_x >= 0 && light_x < width && light_y >= 0 && light_y < height;
  const int singular = light_inside ? light_y * width + light_x : -1;
  const unsigned cleared = singular >= 0 && !writes[singular] ? 1u : 0u;
  unsigned missing = 0, overlap = 0, max_writes = 0;
  for (unsigned n : writes) {
    missing += n == 0;
    overlap += n > 1;
    max_writes = std::max(max_writes, n);
  }
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      if (!writes[y * width + x] && y * width + x != singular) std::printf("%s: missing at %d,%d (light %.3f,%.3f)\n", name, x, y, lx, ly);
    }
  }
  std::printf("%s: dispatches=%d raw_missing=%u cleared=%u missing=%u overlapping=%u max_writes=%u outside=%u\n",
              name, list.DispatchCount, raw_missing, cleared, missing - cleared, overlap, max_writes, outside);
  return missing == cleared;
}
}  // namespace

int main() {
  using namespace mcla::gpu::contact_bend;
  struct BarrierRecorder {
    plume::RenderBarrierStages stages = 0;
    std::vector<plume::RenderTextureBarrier> textures;
    void barriers(plume::RenderBarrierStages s, const plume::RenderTextureBarrier* b, uint32_t count) {
      stages = s;
      textures.assign(b, b + count);
    }
  } recorder;
  auto* linear = reinterpret_cast<plume::RenderTexture*>(uintptr_t(1));
  auto* depth = reinterpret_cast<plume::RenderTexture*>(uintptr_t(2));
  auto* mask = reinterpret_cast<plume::RenderTexture*>(uintptr_t(3));
  PrepareBarriers(&recorder, linear, depth, mask);
  if (recorder.stages != plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE || recorder.textures.size() != 3 ||
      recorder.textures[0].texture != linear || recorder.textures[0].layout != plume::RenderTextureLayout::SHADER_READ ||
      recorder.textures[1].texture != depth || recorder.textures[1].layout != plume::RenderTextureLayout::GENERAL ||
      recorder.textures[2].texture != mask || recorder.textures[2].layout != plume::RenderTextureLayout::GENERAL) {
    std::puts("contact prepare barriers do not cover the later graphics reader");
    return 1;
  }
  for (const auto failure : {RecordStatus::kPending, RecordStatus::kPipelineFailed, RecordStatus::kMissingFeature,
                             RecordStatus::kMissingInput, RecordStatus::kResources}) {
    FallbackTracker tracker;
    unsigned logs = 0;
    RecordStatus reported = RecordStatus::kReady;
    auto log = [&](RecordStatus status) { ++logs; reported = status; };
    const auto first = tracker.Select(true, false, failure, log);
    const auto second = tracker.Select(true, false, failure, log);
    if (first.use_bend || second.use_bend || logs != 1 || reported != failure ||
        first.disable_bend != (failure == RecordStatus::kPipelineFailed || failure == RecordStatus::kMissingFeature)) {
      std::puts("contact fallback did not select the march and log its first failed frame");
      return 1;
    }
    if (tracker.Select(false, false, failure, log).use_bend ||
        !tracker.Select(true, false, RecordStatus::kReady, log).use_bend ||
        tracker.Select(true, false, failure, log).use_bend || logs != 2 ||
        !tracker.Select(true, true, failure, log).use_bend || logs != 2) {
      std::puts("contact fallback recovery or traced sun selection failed");
      return 1;
    }
  }
  {
    FallbackTracker tracker;
    std::vector<RecordStatus> reports;
    auto log = [&](RecordStatus status) { reports.push_back(status); };
    tracker.Select(true, false, RecordStatus::kPending, log);
    tracker.Select(true, false, RecordStatus::kPending, log);
    const auto failed = tracker.Select(true, false, RecordStatus::kPipelineFailed, log);
    tracker.Select(true, false, RecordStatus::kPipelineFailed, log);
    if (failed.use_bend || !failed.disable_bend || reports != std::vector<RecordStatus>{RecordStatus::kPending, RecordStatus::kPipelineFailed}) {
      std::puts("contact fallback did not report a pipeline failure after compilation was pending");
      return 1;
    }
  }
  std::puts("fallback: each failure selects the march on the first frame and logs once; recovery and traced sun pass");
  if (mcla::gpu::contact_trace::kBendFlag != 0x8000u ||
      mcla::gpu::contact_trace::kBendDebugFlag != 0x4000u ||
      (mcla::gpu::contact_trace::kBendFlag & mcla::gpu::contact_trace::kBendDebugFlag) != 0u ||
      ((mcla::gpu::contact_trace::kBendFlag | mcla::gpu::contact_trace::kBendDebugFlag) & 0x3FFFu) != 0u) return 1;
  if (!Enabled(false, true) || Enabled(true, true) || Enabled(false, false) ||
      !Dispatch(true, false) || Dispatch(true, true) || Dispatch(false, false) ||
      Samples(720, false) != 24 || Samples(720, true) != 40 ||
      Samples(1080, false) != 30 || Samples(1080, true) != 60 ||
      Samples(1440, false) != 40 || Samples(1440, true) != 80 ||
      Samples(2160, false) != 60 || Samples(2160, true) != 120) {
    std::puts("contact selection or sample count failed");
    return 1;
  }
  // A -Z-forward perspective projection with near=0.1 and far=1000. The
  // stored depth reverses its NDC result. Translation must not move the sun.
  const double projection[4][4] = {{2, 0, 0, 0}, {0, 3, 0, 0},
                                    {0, 0, -1000.0 / 999.9, -1}, {0, 0, -100.0 / 999.9, 0}};
  const float sun[] = {0.25f, 0.5f, 0.75f};
  const auto projected = mcla::gpu::contact_bend::ProjectLight(sun, projection);
  if (std::abs(projected[0] - 0.5f) > 1e-6f || std::abs(projected[1] - 1.5f) > 1e-6f ||
      std::abs(projected[2] + 0.75f / 9999.0f) > 1e-6f || std::abs(projected[3] - 0.75f) > 1e-6f) {
    std::puts("directional light projection failed");
    return 1;
  }
  const float behind[] = {0.25f, 0.5f, -0.75f};
  if (mcla::gpu::contact_bend::ProjectLight(behind, projection)[3] >= 0) {
    std::puts("behind-camera light sign failed");
    return 1;
  }
  struct Case { const char* name; float x, y, w; };
  const Case cases[] = {{"left", -3, 0, 1}, {"right", 3, 0, 1}, {"above", 0, 3, 1},
                        {"below", 0, -3, 1}, {"above-left", -3, 3, 1}, {"above-right", 3, 3, 1},
                        {"below-left", -3, -3, 1}, {"below-right", 3, -3, 1},
                        {"horizon", 0.1f, 0.05f, 0}, {"top-left", -0.98f, 0.98f, 1},
                        {"top-right", 0.98f, 0.98f, 1}, {"bottom-left", -0.98f, -0.98f, 1},
                        {"bottom-right", 0.98f, -0.98f, 1}, {"centre", 0, 0, 1},
                        {"behind", 0.6f, 0.4f, -1}};
  bool ok = true;
  for (const auto& c : cases) ok &= Check(c.name, {c.x, c.y, 0.5f, c.w}, 191, 107);
  return ok ? 0 : 1;
}
