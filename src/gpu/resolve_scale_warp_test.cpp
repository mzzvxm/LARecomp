// Check resolve shaders' scale mapping on D3D12 WARP.
#include "warp_shader_harness.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
constexpr char kShader[] = R"(
#include "resolve_scale.hlsli"
StructuredBuffer<int> inputs : register(t0);
RWStructuredBuffer<int> outputs : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint i = id.x * 6;
  int2 owned = OwnedTexels(inputs[i], inputs[i+1], inputs[i+2], inputs[i+3],
                           inputs[i+4], inputs[i+5]);
  outputs[id.x * 2] = owned.x;
  outputs[id.x * 2 + 1] = owned.y;
}
)";

constexpr char kEncodeShader[] = R"(
#include "resolve_scale.hlsli"
StructuredBuffer<uint> inputs : register(t0);
RWStructuredBuffer<uint> outputs : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint i = id.x * 3;
  uint2 texel = uint2(inputs[i], inputs[i+1]);
  uint n = inputs[i+2];
  uint2 sample_value = ResolveEncodeSample(texel, n);
  uint2 edge = ResolveEncodeEdge(texel, n);
  outputs[id.x * 4] = sample_value.x;
  outputs[id.x * 4 + 1] = sample_value.y;
  outputs[id.x * 4 + 2] = edge.x;
  outputs[id.x * 4 + 3] = edge.y;
}
)";

struct Case { int raw, fill, n, offset, first, end; };
}  // namespace

int main(int argc, char** argv) {
  try {
    const warp_test::fs::path gpu = argc > 1 ? warp_test::fs::path(argv[1])
                                             : warp_test::fs::path(__FILE__).parent_path();
    std::vector<Case> cases;
    for (int n : {20, 60, 72, 80, 94, 120}) {
      for (int offset : {0, 7, 29}) {
        for (int fill : {0, 1, 3}) {
          const int last = (2 * (1280 + offset) + 1) * n / 40;
          for (int raw = 0; raw <= last; raw += 17) {
            cases.push_back({raw, fill, n, offset, 0, 1280});
          }
        }
      }
    }
    std::vector<uint32_t> input;
    for (const Case& c : cases) {
      for (int value : {c.raw, c.fill, c.n, c.offset, c.first, c.end}) {
        input.push_back(uint32_t(value));
      }
    }
    std::vector<uint32_t> output(cases.size() * 2);
    if (!warp_test::Run(gpu, kShader, input, output, uint32_t(cases.size()))) {
      std::puts("FAIL: D3D12 WARP with shader model 6 is required");
      return 1;
    }
    size_t failures = 0;
    for (size_t i = 0; i < cases.size(); ++i) {
      const Case& c = cases[i];
      int first = c.end, last = c.first - 1;
      if (c.raw >= c.fill) {
        for (int guest = c.first; guest < c.end; ++guest) {
          const int sample = std::max((2 * (guest + c.offset) + 1) * c.n / 40, c.fill);
          if (sample == c.raw) { first = std::min(first, guest); last = guest; }
        }
      }
      const int got_first = int32_t(output[2 * i]);
      const int got_last = int32_t(output[2 * i + 1]);
      if ((first <= last) != (got_first <= got_last) ||
          (first <= last && (first != got_first || last != got_last))) {
        if (failures++ < 10) {
          std::printf("FAIL: n=%d raw=%d fill=%d offset=%d got=%d..%d want=%d..%d\n",
                      c.n, c.raw, c.fill, c.offset, got_first, got_last, first, last);
        }
      }
    }
    std::vector<uint32_t> encode_input;
    for (uint32_t n = 2; n <= 120; ++n) {
      for (uint32_t texel : {0u, 1u, 2u, 719u, 1279u, 8191u, 65535u}) {
        encode_input.insert(encode_input.end(), {texel, 65535u - texel, n});
      }
    }
    const size_t encode_cases = encode_input.size() / 3;
    std::vector<uint32_t> encode_output(encode_cases * 4);
    if (!warp_test::Run(gpu, kEncodeShader, encode_input, encode_output,
                        uint32_t(encode_cases))) {
      std::puts("FAIL: could not run the encode scale shader on D3D12 WARP");
      return 1;
    }
    for (size_t i = 0; i < encode_cases; ++i) {
      const uint64_t n = encode_input[3 * i + 2];
      for (size_t axis = 0; axis < 2; ++axis) {
        const uint64_t texel = encode_input[3 * i + axis];
        const uint32_t sample = uint32_t((2 * texel + 1) * n / 40);
        const uint32_t edge = uint32_t((texel * n + 10) / 20);
        if (encode_output[4 * i + axis] != sample ||
            encode_output[4 * i + axis + 2] != edge) {
          if (failures++ < 10) {
            std::printf("FAIL: encode n=%llu texel=%llu axis=%zu\n",
                        static_cast<unsigned long long>(n),
                        static_cast<unsigned long long>(texel), axis);
          }
        }
      }
    }
    std::printf("resolve scale WARP: %zu inverse and %zu encode cases, %zu failed\n",
                cases.size(), encode_cases, failures);
    return failures ? 1 : 0;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
