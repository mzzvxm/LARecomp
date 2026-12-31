// The check of the game's shader variable setters (shader_var_guard.h), without the game. Exit 0 = passed.
#include "shader_var_guard.h"

#include <cstdio>
#include <map>

namespace {

using namespace mcla::hooks;

constexpr uint32_t kGroup = 0xBC640210u;  // the addresses a car's resource has
constexpr uint32_t kShaders = 0xBC641000u;
constexpr uint32_t kVars = 0x40002000u;
constexpr uint32_t kHandles = 0x40003000u;
constexpr uint32_t kShader = 0xBC650000u;
constexpr uint32_t kValues = 0xBC651000u;
constexpr uint32_t kEffect = 0x40004000u;
constexpr uint32_t kTable = 0x40005000u;

int g_failed = 0;

// A group of two shaders and two variables; the first shader takes variable 2, the second does not.
std::map<uint32_t, uint32_t> Sound() {
  return {{kGroup + 8, kShaders}, {kGroup + 12, 2u << 16},  {kGroup + 56, kVars}, {kGroup + 60, (2u << 16) | 16},
          {kVars, kHandles},      {kVars + 8, kHandles},    {kHandles, 7},        {kHandles + 4, 0},
          {kShaders, kShader},    {kShader + 16, kValues},  {kShader + 20, kEffect}, {kValues, 0},
          {kEffect + 8, kTable},  {kTable, 0},              {kEffect, 0},         {kShader, 0}};
}

void Expect(const char* name, const std::map<uint32_t, uint32_t>& memory, uint32_t group, uint32_t var, ShaderVarCall want) {
  const auto read = [&memory](uint32_t address) -> std::optional<uint32_t> {
    const auto it = memory.find(address);
    if (it == memory.end()) return std::nullopt;
    return it->second;
  };
  const ShaderVarCheck got = CheckShaderVarCall(read, group, var);
  if (got.result != want) {
    std::printf("FAIL %s: got %s (at %08X, %08X), want %s\n", name, ShaderVarCallName(got.result), got.at, got.value,
                ShaderVarCallName(want));
    ++g_failed;
  }
}

std::map<uint32_t, uint32_t> With(uint32_t address, uint32_t value) {
  auto memory = Sound();
  memory[address] = value;
  return memory;
}

}  // namespace

int main() {
  Expect("a sound group", Sound(), kGroup, 2, ShaderVarCall::kSound);
  Expect("no variable", {}, kGroup, 0, ShaderVarCall::kSound);
  Expect("a number past the table", Sound(), kGroup, 3, ShaderVarCall::kSound);
  Expect("no shaders", With(kGroup + 12, 0), kGroup, 2, ShaderVarCall::kSound);
  // The crash: the variable's entry holds 0x0BBFA3EE.
  Expect("the crash's word", With(kVars + 8, 0x0BBFA3EEu), kGroup, 2, ShaderVarCall::kHandles);
  Expect("an aligned address nothing is at", With(kVars + 8, 0x0BBFA3ECu), kGroup, 2, ShaderVarCall::kHandles);
  Expect("a null group", Sound(), 0, 2, ShaderVarCall::kGroup);
  Expect("a group nothing is at", Sound(), 0x10000000u, 2, ShaderVarCall::kGroup);
  Expect("a wild shader count", With(kGroup + 12, 0xFFFFu << 16), kGroup, 2, ShaderVarCall::kShaderCount);
  Expect("a wild variable table", With(kGroup + 56, 0x3F800000u), kGroup, 2, ShaderVarCall::kVarTable);
  Expect("a wild shader table", With(kGroup + 8, 0x0BBFA3EEu), kGroup, 2, ShaderVarCall::kShaderTable);
  Expect("a wild handle", With(kHandles, 0x3F800000u), kGroup, 2, ShaderVarCall::kHandle);
  Expect("a wild shader", With(kShaders, 0x0BBFA3EEu), kGroup, 2, ShaderVarCall::kShader);
  Expect("a wild effect", With(kShader + 20, 0), kGroup, 2, ShaderVarCall::kEffect);
  Expect("a wild effect table", With(kEffect + 8, 0x0BBFA3EEu), kGroup, 2, ShaderVarCall::kEffect);
  if (!IsDriverDrawCaller(0x823D007Cu) || IsDriverDrawCaller(0x823D0650u) || IsDriverDrawCaller(0x82192B04u)) {
    std::printf("FAIL the caller range\n");
    ++g_failed;
  }
  std::printf("shader_var_guard_test: %s\n", g_failed ? "FAILED" : "passed");
  return g_failed ? 1 : 0;
}
