#pragma once
// ===========================================================================
// TEST ONLY -- not used by the game or by the pack build.
// ===========================================================================
// Compares compiled variants of translated HLSL with blobs in an existing v9
// pack. The pack must be built with the same compiler and settings. When the
// game's own builder produced it, this checks consistency with that build; it
// is not an independent proof of compiler correctness. Contract checks also run
// on the HLSL and compiled blobs.
//
// Entries are found by the hash of DXIL variant 0 (or SPIR-V variant 0). If
// those bytes differ, supply the pack key to compare against the intended entry.
// A dump folder saves differing blobs for inspection with dxc or spirv-dis.
// Run through tools/shaderpack_tool dxc-selftest with the HLSL used by the pack
// builder, including any edits it applies after translation.
// ===========================================================================

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace larecomp::shaderpack {

struct SelfTestFile {
  std::filesystem::path hlsl;  // the shader text used for the pack (the file name is the shader's name)
  std::optional<uint64_t> key;  // the pack key when known; otherwise found through the DXIL blob's hash
};

struct SelfTestOptions {
  std::filesystem::path dxc_dir;  // dxcompiler.dll + dxil.dll of the pinned dxc (assets/D3D12, 1.10.2611.19)
  std::filesystem::path pack;     // the existing mcla_shaders.v9.pack
  std::vector<SelfTestFile> files;
  unsigned threads = 1;           // files in parallel, one DxcWorker each (0 or 1: the calling thread only)
  bool check_contract = true;
  std::filesystem::path dump_dir;  // optional: the new and the old bytes of every blob that differs
  std::function<void(std::string_view)> log;  // optional; called from the calling thread, in file order
};

struct SelfTestResult {
  bool ok = false;     // every file found in the pack, every blob equal, no contract problem
  std::string error;   // set when the test could not run at all (dxc or the pack did not load)
  uint32_t files = 0;
  uint32_t files_ok = 0;
  uint32_t not_found = 0;       // no pack entry for the file
  uint32_t blobs_compared = 0;
  uint32_t blobs_equal = 0;
  uint32_t contract_problems = 0;
  std::vector<std::string> failures;  // the report of every failing file
};

SelfTestResult RunDxcSelfTest(const SelfTestOptions& options);

}  // namespace larecomp::shaderpack
