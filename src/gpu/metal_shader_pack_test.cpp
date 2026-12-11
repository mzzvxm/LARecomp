#include "metal_shader.h"
#include "shaderpack/pack_format.h"
#include <plume_metal.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }
namespace pack = larecomp::shaderpack;

int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: metal_shader_pack_test PACK...\n"); return 2; }
  auto api = plume::CreateMetalInterface();
  auto device = api ? api->createDevice("") : nullptr;
  if (!device) return 2;
  size_t blobs = 0, converted = 0, compiled = 0, failed = 0;
  const auto start = std::chrono::steady_clock::now();
  for (int file = 1; file < argc; ++file) {
    std::ifstream input(argv[file], std::ios::binary);
    if (!input) { std::fprintf(stderr, "cannot open pack: %s\n", argv[file]); return 2; }
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
    if (bytes.size() < pack::kPackHeaderBytes) { std::fprintf(stderr, "truncated pack header\n"); return 2; }
    const bool main_pack = std::memcmp(bytes.data(), pack::kPackMagic, 4) == 0;
    const bool variant_pack = std::memcmp(bytes.data(), pack::kVariantPackMagic, 4) == 0;
    if (!main_pack && !variant_pack) { std::fprintf(stderr, "unknown pack format\n"); return 2; }
    const auto u32 = [&](size_t off) { return uint32_t(bytes[off]) | (uint32_t(bytes[off+1]) << 8) | (uint32_t(bytes[off+2]) << 16) | (uint32_t(bytes[off+3]) << 24); };
    const uint32_t version = u32(pack::kHeaderVersion), count = u32(pack::kHeaderCount);
    if (version != (main_pack ? pack::kPackVersion : pack::kVariantPackVersion) ||
        !(u32(pack::kHeaderFormats) & pack::kSpirv) || count > (bytes.size() - pack::kPackHeaderBytes) / pack::kPackEntryBytes) {
      std::fprintf(stderr, "invalid pack header or entry count\n"); return 2;
    }
    for (uint32_t i = 0; i < count; ++i) {
      const size_t entry = pack::kPackHeaderBytes + size_t(i) * pack::kPackEntryBytes;
      const uint32_t offsets[] = {main_pack ? pack::kEntrySpirv0 : pack::kVariantEntrySpirv, pack::kEntrySpirv1};
      for (unsigned variant = 0; variant < (main_pack ? 2u : 1u); ++variant) {
        const size_t record = entry + offsets[variant];
        const uint32_t offset = u32(record), size = u32(record + 4);
        if (!size) continue;
        if (offset > bytes.size() || size > bytes.size() - offset) { std::fprintf(stderr, "blob outside pack\n"); return 2; }
        ++blobs;
        auto msl = mcla::gpu::metal_shader::Convert(bytes.data() + offset, size, "main", plume::kMetalMslVersion);
        if (!msl.error.empty()) {
          ++failed;
          std::fprintf(stderr, "FAIL %s entry=%u variant=%u conversion: %s\n", main_pack ? "main" : "variant", i, variant, msl.error.substr(0, msl.error.find('\n')).c_str());
          continue;
        }
        ++converted;
        auto shader = device->createShader(msl.source.data(), msl.source.size(), msl.entry.c_str(), plume::RenderShaderFormat::METAL);
        auto* metal = static_cast<plume::MetalShader*>(shader.get());
        if (!metal || !metal->library) {
          ++failed;
          const std::string error = metal ? metal->compileError : "no shader";
          std::fprintf(stderr, "FAIL %s entry=%u variant=%u library: %s\n", main_pack ? "main" : "variant", i, variant, error.substr(0, error.find('\n')).c_str());
          continue;
        }
        auto* function = metal->createFunction(nullptr, 0);
        if (!function) { ++failed; std::fprintf(stderr, "FAIL entry=%u: missing Metal entry point\n", i); continue; }
        function->release(); ++compiled;
        if (blobs % 100 == 0) { std::printf("progress blobs=%zu converted=%zu compiled=%zu failed=%zu\n", blobs, converted, compiled, failed); std::fflush(stdout); }
      }
    }
  }
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::printf("SUMMARY blobs=%zu converted=%zu compiled=%zu failed=%zu seconds=%.2f\n", blobs, converted, compiled, failed, seconds);
  return blobs && !failed ? 0 : 1;
}
