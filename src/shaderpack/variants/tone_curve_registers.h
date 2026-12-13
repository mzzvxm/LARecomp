#pragma once

#include <charconv>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <system_error>

#include "native_gfx/guest/guest_constants.h"
#include "shaderpack/variants/text_edit.h"

namespace larecomp::shaderpack {

struct ToneParameterRegisters {
  uint32_t white = 0;
  uint32_t gamma = 0;
  uint32_t brightness = 0;
};

// Read the translated shader's SPIR-V definitions and verify that its DXIL
// declarations name the same pixel-bank registers. A mismatch must not be
// used to read a different value from the guest draw's constant bank.
inline bool ToneParameterRegister(std::string_view text, std::string_view name, uint32_t* reg) {
  using namespace textedit;
  if (!reg) return false;
  const std::string macro = "#define " + std::string(name) + " ";
  if (CountOccurrences(text, macro) != 1) return false;
  const size_t start = text.find(macro) + macro.size();
  constexpr std::string_view prefix = "vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + ";
  constexpr std::string_view suffix = ", 0x10)";
  if (text.substr(start, prefix.size()) != prefix) return false;
  const char* first = text.data() + start + prefix.size();
  const char* end = text.data() + text.size();
  uint32_t offset = 0;
  const auto parsed = std::from_chars(first, end, offset);
  if (parsed.ec != std::errc{} || parsed.ptr == first || offset >= mcla::native_gfx::kAluBankBytes ||
      offset % mcla::native_gfx::kAluRegisterBytes != 0 ||
      std::string_view(parsed.ptr, size_t(end - parsed.ptr)).substr(0, suffix.size()) != suffix) return false;
  const char* tail = parsed.ptr + suffix.size();
  while (tail != end && *tail != '\n' && *tail != '\r') {
    if (*tail != ' ' && *tail != '\t') return false;
    ++tail;
  }
  const uint32_t slot = offset / mcla::native_gfx::kAluRegisterBytes;
  const std::string dx_name = "float4 " + std::string(name);
  const std::string dx_binding = std::format("{} : packoffset(c{});", dx_name, slot);
  if (CountOccurrences(text, dx_name) != 1 || CountOccurrences(text, dx_binding) != 1) return false;
  *reg = slot;
  return true;
}

inline bool ToneParameterRegistersFromHlsl(std::string_view text, ToneParameterRegisters* out) {
  if (!out) return false;
  ToneParameterRegisters result;
  if (!ToneParameterRegister(text, "White", &result.white) ||
      !ToneParameterRegister(text, "Gamma", &result.gamma) ||
      !ToneParameterRegister(text, "BrightPassValues", &result.brightness)) return false;
  *out = result;
  return true;
}

}  // namespace larecomp::shaderpack
