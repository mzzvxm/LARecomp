#include "shaderpack/variants/tone_curve_embedded.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "shaderpack/hash.h"
#include "shaderpack/variants/tone_curve_sources.h"

int main(int argc, char** argv) {
  if (argc != 2) { std::puts("FAIL: expected shader source folder"); return 1; }
  const std::filesystem::path folder(argv[1]);
  const auto read = [&](const char* name) {
    std::ifstream file(folder / name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  };
  unsigned checks = 0, failed = 0;
  const auto check = [&](bool ok, const char* name) { ++checks; if (!ok) { ++failed; std::printf("FAIL: %s\n", name); } };
  std::string embedded, expected, error;
  uint64_t hash = 0;
  check(larecomp::shaderpack::EmbeddedToneCurveSource(&embedded, &hash, &error), "embedded sources");
  check(larecomp::shaderpack::FlattenToneCurveSources(read("tone_curve_select.hlsli"), read("tone_curve_gt7.hlsli"),
      read("tone_curve_aces.hlsli"), read("tone_curve_agx.hlsli"), &expected, &error), "source files");
  check(!expected.empty() && embedded == expected, "embedded text matches source files");
  check(hash != 0 && hash == larecomp::shaderpack::Xxh3(expected), "source fingerprint");
  check(hash != larecomp::shaderpack::Xxh3(expected + "changed"), "fingerprint follows source text");
  std::printf("Embedded tone sources: %u checks, %u failed\n", checks, failed);
  return failed ? 1 : 0;
}
