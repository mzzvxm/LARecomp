#pragma once
// ===========================================================================
// The guard of the game's "set a shader variable" functions as the driver-in-a-car draw calls them (shader_var_guard.cpp).
// Pure: no guest, no SDK; shader_var_guard_test.cpp checks it.
// ===========================================================================
// sub_823CFCE0 (the driver inside a vehicle) sets several variables of the car's shader group, among them the interior neon. The setters
// (sub_82192A88 and four of the same shape) take r3 = the group, r4 = the variable's number (1-based, 0 = none) and r5 = the value, and
// walk the group without checking any pointer:
//   group +8  -> one word per shader: the shader          +12 (u16) how many shaders
//   group +56 -> 8 bytes per variable: first word -> one handle per shader          +60 (u16) how many variables
//   per shader with a handle that is not 0: shader +20 -> its effect, shader +16 -> its values, effect +8 -> its variable table
// A game crashed in sub_82192A88 reading the handles through a variable entry that held 0x0BBFA3EE: the group, or the table hanging off it,
// had been written over or was still being changed. Which of the two, and by what, could not be read out of the log.
// CheckShaderVarCall makes the same reads in the same order and says whether the setter can make them.
// ===========================================================================

#include <cstdint>
#include <optional>

namespace mcla::hooks {

inline constexpr uint32_t kShaderGroupShaders = 8;
inline constexpr uint32_t kShaderGroupShaderCount = 12;
inline constexpr uint32_t kShaderGroupVars = 56;
inline constexpr uint32_t kShaderGroupVarCount = 60;
inline constexpr uint32_t kShaderValues = 16;
inline constexpr uint32_t kShaderEffect = 20;
inline constexpr uint32_t kEffectVarTable = 8;
// Far above what a car has (a shader group holds tens of shaders, an effect tens of variables).
inline constexpr uint32_t kShaderGroupMaxShaders = 1024;
inline constexpr uint32_t kShaderMaxHandle = 4096;

// The function that draws the driver inside a vehicle: the callers the guard looks at.
inline constexpr bool IsDriverDrawCaller(uint32_t lr) { return lr >= 0x823CFCE0u && lr < 0x823D0650u; }

enum class ShaderVarCall {
  kSound,
  kGroup,        // the group cannot be read
  kShaderCount,  // no real group has that many shaders
  kVarTable,     // the pointer to the variable entries
  kShaderTable,  // the pointer to the shaders
  kHandles,      // the variable's pointer to its handles
  kHandle,       // a handle no effect has
  kShader,       // a shader's pointer, or its values
  kEffect,       // a shader's effect, or the effect's table
};

struct ShaderVarCheck {
  ShaderVarCall result = ShaderVarCall::kSound;
  uint32_t at = 0;     // the guest address the bad word was read from
  uint32_t value = 0;  // the bad word
};

// `read(address)` returns the guest word at an aligned address, or nothing when the address cannot be read.
template <class Read>
ShaderVarCheck CheckShaderVarCall(Read&& read, uint32_t group, uint32_t var) {
  const auto bad = [](ShaderVarCall what, uint32_t at, uint32_t value) { return ShaderVarCheck{what, at, value}; };
  const auto object = [&read](uint32_t p) { return p >= 0x10000u && (p & 3u) == 0 && read(p).has_value(); };
  const auto data = [&read](uint32_t p) { return p >= 0x10000u && read(p & ~3u).has_value(); };

  if (var == 0) return {};  // the setter returns at once
  if (group < 0x10000u || (group & 3u) != 0) return bad(ShaderVarCall::kGroup, 0, group);
  const std::optional<uint32_t> vars_word = read(group + kShaderGroupVarCount);
  if (!vars_word) return bad(ShaderVarCall::kGroup, group + kShaderGroupVarCount, group);
  if (var > (*vars_word >> 16)) return {};
  const std::optional<uint32_t> count_word = read(group + kShaderGroupShaderCount);
  if (!count_word) return bad(ShaderVarCall::kGroup, group + kShaderGroupShaderCount, group);
  const uint32_t count = *count_word >> 16;
  if (count == 0) return {};
  if (count > kShaderGroupMaxShaders) return bad(ShaderVarCall::kShaderCount, group + kShaderGroupShaderCount, count);

  const uint32_t vars = read(group + kShaderGroupVars).value_or(0);
  if (!object(vars)) return bad(ShaderVarCall::kVarTable, group + kShaderGroupVars, vars);
  const uint32_t entry = vars + (var - 1) * 8u;
  const std::optional<uint32_t> handles = read(entry);
  if (!handles || !object(*handles)) return bad(ShaderVarCall::kHandles, entry, handles.value_or(0));
  uint32_t shaders = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const std::optional<uint32_t> handle = read(*handles + i * 4u);
    if (!handle) return bad(ShaderVarCall::kHandles, entry, *handles);
    if (*handle == 0) continue;
    if (*handle > kShaderMaxHandle) return bad(ShaderVarCall::kHandle, *handles + i * 4u, *handle);
    if (shaders == 0) {
      shaders = read(group + kShaderGroupShaders).value_or(0);
      if (!object(shaders)) return bad(ShaderVarCall::kShaderTable, group + kShaderGroupShaders, shaders);
    }
    const std::optional<uint32_t> shader = read(shaders + i * 4u);
    if (!shader || !object(*shader)) return bad(ShaderVarCall::kShader, shaders + i * 4u, shader.value_or(0));
    const std::optional<uint32_t> values = read(*shader + kShaderValues);
    if (!values || !data(*values)) return bad(ShaderVarCall::kShader, *shader + kShaderValues, values.value_or(0));
    const std::optional<uint32_t> effect = read(*shader + kShaderEffect);
    if (!effect || !object(*effect)) return bad(ShaderVarCall::kEffect, *shader + kShaderEffect, effect.value_or(0));
    const std::optional<uint32_t> table = read(*effect + kEffectVarTable);
    if (!table || !data(*table)) return bad(ShaderVarCall::kEffect, *effect + kEffectVarTable, table.value_or(0));
  }
  return {};
}

inline constexpr const char* ShaderVarCallName(ShaderVarCall what) {
  switch (what) {
    case ShaderVarCall::kSound: return "sound";
    case ShaderVarCall::kGroup: return "the group";
    case ShaderVarCall::kShaderCount: return "the shader count";
    case ShaderVarCall::kVarTable: return "the variable table";
    case ShaderVarCall::kShaderTable: return "the shader table";
    case ShaderVarCall::kHandles: return "the variable's handles";
    case ShaderVarCall::kHandle: return "a handle";
    case ShaderVarCall::kShader: return "a shader";
    case ShaderVarCall::kEffect: return "an effect";
  }
  return "?";
}

}  // namespace mcla::hooks
