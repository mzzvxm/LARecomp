#include "metal_shader.h"
#include <plume_metal.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "host_shader_test_spirv.inc"
#include "metal_shader_fixture.spirv.h"
#include "metal_shader_sample_fixture.spirv.h"

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }
namespace {
using Clock = std::chrono::steady_clock;
double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
}

int main(int argc, char** argv) {
  const unsigned version = argc == 2 ? std::strtoul(argv[1], nullptr, 10) : plume::kMetalMslVersion;
  if (version != 30000 && version != 30100 && version != 30200 && version != 40000 && version != 40100) return 2;
  auto api = plume::CreateMetalInterface();
  auto device = api ? api->createDevice("") : nullptr;
  if (!device) { std::fprintf(stderr, "Metal device unavailable\n"); return 2; }
  const auto fixture = mcla::gpu::metal_shader::Convert(g_metal_fixture_spirv, sizeof(g_metal_fixture_spirv), "main", version);
  const auto has = [&](const char* text) { return fixture.source.find(text) != std::string::npos; };
  bool layout_ok = fixture.error.empty() && fixture.entry == "larecomp_main" &&
      has("larecomp_main(") && has("[[buffer(0)]]") && has("[[buffer(1)]]") &&
      has("[[buffer(8)]]") && has("_PadResource") &&
      has(("plume_msl_version=" + std::to_string(version)).c_str());
  for (int i = 0; i < 8; ++i) {
    const auto set = std::to_string(i);
    layout_ok = layout_ok && has(("spvDescriptorSetBuffer" + set + "& spvDescriptorSet" + set + " [[buffer(" + set + ")]]").c_str());
  }
  const auto one_set = mcla::gpu::metal_shader::Convert(g_metal_shader_sample_fixture_spirv,
      sizeof(g_metal_shader_sample_fixture_spirv), "main", version);
  layout_ok = layout_ok && one_set.error.empty() && one_set.source.find("[[buffer(8)]]") != std::string::npos &&
      one_set.source.find("spvDescriptorSetBuffer0") != std::string::npos &&
      one_set.source.find("spvDescriptorSetBuffer1") == std::string::npos;
  std::printf("%s converter layout and entry fixture %s\n", layout_ok ? "PASS" : "FAIL", fixture.error.c_str());
  unsigned count = 0, failed = 0;
  std::vector<double> elapsed;
  const auto total = Clock::now();
#define MCLA_GPU_CHECK_HOST_SHADER(stem, ext) do { \
  const auto begin = Clock::now(); \
  auto converted = mcla::gpu::metal_shader::Convert(g_##stem##_##ext, sizeof(g_##stem##_##ext), "main", version); \
  const auto middle = Clock::now(); \
  std::unique_ptr<plume::RenderShader> shader; \
  if (converted.error.empty() && version < 40000) shader = device->createShader(converted.source.data(), converted.source.size(), converted.entry.c_str(), plume::RenderShaderFormat::METAL); \
  auto* metal = static_cast<plume::MetalShader*>(shader.get()); \
  if (converted.error.empty() && version < 40000 && (!metal || !metal->library)) converted.error = metal ? metal->compileError : "no shader"; \
  if (converted.error.empty() && version < 40000) { \
    auto* function = metal->createFunction(nullptr, 0); \
    if (!function) converted.error = "renamed entry point was not found"; \
    else function->release(); \
  } \
  if (converted.error.empty() && version >= 40000) { \
    auto* pool = NS::AutoreleasePool::alloc()->init(); \
    auto* opts = MTL::CompileOptions::alloc()->init(); \
    opts->setFastMathEnabled(false); \
    opts->setLanguageVersion(static_cast<MTL::LanguageVersion>((4u << 16) | ((version / 100u) % 100u))); \
    NS::Error* error = nullptr; \
    auto* library = static_cast<plume::MetalDevice*>(device.get())->mtl->newLibrary(NS::String::string(converted.source.c_str(), NS::UTF8StringEncoding), opts, &error); \
    if (!library) converted.error = error ? error->localizedDescription()->utf8String() : "no Metal library"; \
    if (library) { \
      auto* values = MTL::FunctionConstantValues::alloc()->init(); \
      auto* function = library->newFunction(NS::String::string(converted.entry.c_str(), NS::UTF8StringEncoding), values, &error); \
      values->release(); \
      if (!function) converted.error = "renamed entry point was not found"; else function->release(); \
      library->release(); \
    } \
    opts->release(); pool->release(); \
  } \
  const auto end = Clock::now(); \
  const double ms = Ms(end - begin); elapsed.push_back(ms); ++count; \
  if (!converted.error.empty()) ++failed; \
  std::printf("%s %s convert_ms=%.3f library_ms=%.3f %s\n", converted.error.empty() ? "PASS" : "FAIL", #stem, Ms(middle - begin), Ms(end - middle), converted.error.c_str()); \
  std::fflush(stdout); \
} while (false);
#include "host_shader_test_spirv.inc"
#undef MCLA_GPU_CHECK_HOST_SHADER
  size_t generated = 0;
#define MCLA_GPU_CHECK_HOST_SHADER(stem, ext) ++generated;
#include "host_shader_test_spirv.inc"
#undef MCLA_GPU_CHECK_HOST_SHADER
  std::sort(elapsed.begin(), elapsed.end());
  const double median = elapsed.empty() ? 0 : elapsed[elapsed.size() / 2];
  const double slowest = elapsed.empty() ? 0 : elapsed.back();
  std::printf("SUMMARY version=%u total=%u passed=%u failed=%u median_ms=%.3f slowest_ms=%.3f total_ms=%.3f\n",
              version, count, count - failed, failed, median, slowest, Ms(Clock::now() - total));
  return layout_ok && generated != 0 && count == generated && failed == 0 ? 0 : 1;
}
