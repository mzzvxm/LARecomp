#include "metal_shader.h"
#include <plume_metal.h>
#include <cstdio>
#include <cstdint>
#include <string>
#include "fullscreen_vs.hlsl.spirv.h"

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }

int main() {
  auto api = plume::CreateMetalInterface();
  auto device = api ? api->createDevice("") : nullptr;
  if (!device) return 2;
  std::string error;
  const uint32_t garbage[] = {0, 0, 0, 0, 0};
  auto shader = mcla::gpu::metal_shader::Create(device.get(), garbage, sizeof(garbage), "main", "garbage", false, error);
  if (shader || error.empty()) { std::fprintf(stderr, "garbage did not fail cleanly\n"); return 1; }
  error.clear();
  shader = mcla::gpu::metal_shader::Create(device.get(), g_fullscreen_vs_spirv, sizeof(g_fullscreen_vs_spirv), "missing_entry", "entry", false, error);
  if (shader || error.empty()) { std::fprintf(stderr, "missing entry did not fail cleanly\n"); return 1; }
  {
    const std::string source = "// plume_msl_version=30200\nthis is not Metal source;";
    auto invalid = device->createShader(source.data(), source.size(), "main", plume::RenderShaderFormat::METAL);
    auto* metal = static_cast<plume::MetalShader*>(invalid.get());
    if (!metal || metal->library || metal->compileError.empty()) {
      std::fprintf(stderr, "invalid MSL did not report a null library and an error\n"); return 1;
    }
  }
  for (const char* marker : {"// plume_msl_version=40000\n", "// plume_msl_version=invalid\n"}) {
    const std::string source = std::string(marker) + "kernel void example() {}";
    auto invalid = device->createShader(source.data(), source.size(), "example", plume::RenderShaderFormat::METAL);
    auto* metal = static_cast<plume::MetalShader*>(invalid.get());
    if (!metal || metal->library || metal->compileError.find("Unsupported") == std::string::npos) {
      std::fprintf(stderr, "unsupported MSL version was not refused\n"); return 1;
    }
  }
  error.clear();
  shader = mcla::gpu::metal_shader::Create(device.get(), g_fullscreen_vs_spirv, sizeof(g_fullscreen_vs_spirv), "main", "timed", false, error);
  auto* timed = static_cast<plume::MetalShader*>(shader.get());
  if (!timed || !timed->library || timed->timingName != "timed" || timed->timingReported) return 1;
  mcla::gpu::metal_shader::RecordFirstPipeline(shader.get(), 1.0);
  if (!timed->timingReported) return 1;
  shader.reset();
  const auto msl = mcla::gpu::metal_shader::Convert(g_fullscreen_vs_spirv, sizeof(g_fullscreen_vs_spirv), "main", plume::kMetalMslVersion);
  auto direct = device->createShader(msl.source.data(), msl.source.size(), msl.entry.c_str(), plume::RenderShaderFormat::METAL);
  auto* untimed = static_cast<plume::MetalShader*>(direct.get());
  if (!untimed || !untimed->library || !untimed->timingName.empty()) return 1;
  mcla::gpu::metal_shader::RecordFirstPipeline(direct.get(), 1.0);
  if (untimed->timingReported) return 1;
  std::puts("PASS garbage, missing entry, invalid MSL and unsupported versions (including destruction)");
  return 0;
}
