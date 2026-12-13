#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

#include "shaderpack/variant_chain.h"
#include "shaderpack/variant_pack_format.h"

namespace mcla::gpu::hdr_tonemap_rules {

enum class ToneCurve : uint32_t { kGame, kGt7, kAces, kAgx };

// Separate switch histories keep each view's previous curve and calibration
// when another view's pipeline is still being prepared.
inline constexpr uint64_t kNormalToneMap = 0xBC5F0EED0A746DEAull;
inline constexpr uint64_t kFogToneMap = 0x3CBEFE8CCD0B259Eull;
inline constexpr uint64_t kPoliceToneMap = 0x8CD1E132C87ED1ABull;
inline constexpr size_t kToneViewCount = 3;
constexpr size_t ToneViewIndex(uint64_t shader) {
  return shader == kNormalToneMap ? 0 : shader == kFogToneMap ? 1 :
         shader == kPoliceToneMap ? 2 : kToneViewCount;
}

// The original HDR scene covered only the normal view. Special views keep
// their old fallback until the pipeline actually drawing a new curve is ready.
constexpr bool HdrToneMapView(uint64_t shader, uint32_t drawn_word) {
  namespace sp = larecomp::shaderpack;
  return (shader != kFogToneMap && shader != kPoliceToneMap) ||
         sp::chain::HasFeature(drawn_word, sp::kFeatureToneCurve);
}

// An unknown setting keeps the guest shader rather than selecting an undefined curve.
constexpr ToneCurve ParseToneCurve(std::string_view choice) {
  if (choice == "gt7") return ToneCurve::kGt7;
  if (choice == "aces") return ToneCurve::kAces;
  if (choice == "agx") return ToneCurve::kAgx;
  return ToneCurve::kGame;
}

// A snapshot of the live setting, shared by pipeline selection and constants.
ToneCurve CurrentToneCurve();

struct ToneDrawParameters {
  float white_squared;
  float gamma;
  float brightness;
};

// Old normal-view HDR packs predate register metadata. Only that shader may
// use its historical register; other views must supply their own metadata.
inline bool HdrDrawGamma(uint32_t registers, bool normal_view, std::span<const uint8_t> bank,
                         float* out) {
  namespace pack = larecomp::shaderpack::variant_pack_detail;
  if (!out || !pack::ToneRegistersValid(registers) || (!registers && !normal_view)) return false;
  const size_t offset = size_t(registers ? (registers >> 8) & 0xffu : 70u) * 16;
  float gamma = 0.0f;
  if (offset + 4 <= bank.size()) {
    const uint32_t bits = (uint32_t(bank[offset]) << 24) | (uint32_t(bank[offset + 1]) << 16) |
                          (uint32_t(bank[offset + 2]) << 8) | uint32_t(bank[offset + 3]);
    gamma = std::bit_cast<float>(bits);
  } else if (!normal_view) {
    return false;
  }
  *out = gamma > 0.2f && gamma < 1.0f ? gamma : 1.0f / 2.2f;
  return true;
}

// Read the same pixel-bank registers the variant reads, from this draw's
// big-endian guest constants. Invalid metadata, white or brightness cannot calibrate a
// new curve. Match the HDR shoulder's fallback for an invalid gamma.
inline bool ToneDrawParametersFromBank(uint32_t registers, std::span<const uint8_t> bank,
                                       ToneDrawParameters* out) {
  namespace pack = larecomp::shaderpack::variant_pack_detail;
  if (!out || registers == 0 || !pack::ToneRegistersValid(registers)) return false;
  const size_t white = size_t(registers & 0xffu) * 16;
  const size_t gamma = size_t((registers >> 8) & 0xffu) * 16;
  const size_t brightness = size_t((registers >> 17) & 0xffu) * 16 + 8;
  if (white + 4 > bank.size() || gamma + 4 > bank.size() || brightness + 4 > bank.size()) return false;
  const auto load = [&](size_t i) {
    const uint32_t bits = (uint32_t(bank[i]) << 24) | (uint32_t(bank[i + 1]) << 16) |
                          (uint32_t(bank[i + 2]) << 8) | uint32_t(bank[i + 3]);
    return std::bit_cast<float>(bits);
  };
  const float white_squared = load(white);
  const float key = load(brightness);
  if (!std::isfinite(white_squared) || white_squared <= 0.0f || !std::isfinite(key) || key <= 0.0f) return false;
  float exponent = load(gamma);
  if (!(exponent > 0.2f && exponent < 1.0f)) exponent = 1.0f / 2.2f;
  *out = {white_squared, exponent, key};
  return true;
}

// The game scales adapted luminance by the draw's brightness before its
// extended Reinhard curve. The new curves still receive the adapted input.
inline bool GameCurveMidGrey(double white_squared, double* grey, double brightness = 1.0) {
  if (!std::isfinite(white_squared) || white_squared <= 0.0 || !grey ||
      !std::isfinite(brightness) || brightness <= 0.0) return false;
  const double input = 0.18 * brightness;
  const double value = input * (1.0 + input / white_squared) / (1.0 + input);
  if (!std::isfinite(value)) return false;
  *grey = value;
  return true;
}

// The GT7 curve is evaluated in 100-nit units. Calibrate its input once per
// change in display levels or target grey, rather than solving per pixel.
inline double Gt7Exposure(double grey, double peak, double paper_white) {
  const double paper = std::max(paper_white, 1e-4);
  const double unit = paper / 100.0;
  const double p = std::max(peak * unit, 1e-6);
  const double mid = std::max(0.538 * paper / 250.0, 1e-6);
  const double target = std::clamp(grey * unit, 0.0, p * 0.999999);
  const auto curve = [=](double x) {
    constexpr double linear = 0.444;
    constexpr double k = (linear - 1.0) / (0.25 - 1.0);
    if (x < linear * p) {
      const double t = std::clamp(x / mid, 0.0, 1.0);
      const double w = t * t * (3.0 - 2.0 * t);
      return (1.0 - w) * mid * std::pow(x / mid, 1.28) + w * x;
    }
    return p * (linear + k) - p * k * std::exp((linear - x / p) / k);
  };
  double low = 0.0, high = 8.0 * p + mid;
  for (int i = 0; i < 64; ++i) {
    const double x = (low + high) / 2.0;
    (curve(x) < target ? low : high) = x;
  }
  return (low + high) / (2.0 * 0.18 * unit);
}

// Calibrate Minimal AgX against the game's neutral grey once per change.
inline double AgxExposure(double grey, double peak) {
  const double target = std::clamp(grey / std::max(peak, 1e-6), 0.0, 0.999999);
  const auto fit = [](double x) {
    const double ev = (std::clamp(std::log2(std::max(x, 1e-10)), -12.47393, 4.026069) + 12.47393) / 16.499999;
    return 15.5*std::pow(ev, 6) - 40.14*std::pow(ev, 5) + 31.96*std::pow(ev, 4)
           - 6.868*std::pow(ev, 3) + 0.4298*ev*ev + 0.1191*ev - 0.00232;
  };
  const auto neutral = [&](double x) {
    const double r = fit(x * (0.842479062253094 + 0.0784335999999992 + 0.0792237451477643));
    const double g = fit(x * (0.0423282422610123 + 0.878468636469772 + 0.0791661274605434));
    const double b = fit(x * (0.0423756549057051 + 0.0784336 + 0.879142973793104));
    const double white = 0.99858 * (1.19687900512017 - 0.0980208811401368 - 0.0990297440797205);
    return std::clamp(std::pow(std::max(1.19687900512017*r - 0.0980208811401368*g - 0.0990297440797205*b, 0.0) / white, 2.2), 0.0, 1.0);
  };
  double low = 0.0, high = 32.0;
  for (int i = 0; i < 64; ++i) {
    const double x = (low + high) / 2.0;
    (neutral(x) < target ? low : high) = x;
  }
  return (low + high) / (2.0 * 0.18);
}

// The feature's four floats occupy one chain constants block. For ACES the
// last float is the calibrated grey; for GT7 and AgX it is their exposure.
// Keeping that value in the block lets a pending switch retain the old draw's
// calibration even if the guest white changes before the pipeline is ready.
struct ToneCurveConstants {
  float choice;
  float peak;
  float paper_white;
  float calibration;
};
static_assert(sizeof(ToneCurveConstants) == 16);

inline bool MakeToneCurveConstants(ToneCurve curve, double white_squared, double peak,
                                   double paper_white, ToneCurveConstants* out, double brightness = 1.0) {
  constexpr double max_float = double(std::numeric_limits<float>::max());
  if (!out || (curve != ToneCurve::kGt7 && curve != ToneCurve::kAces && curve != ToneCurve::kAgx) ||
      !std::isfinite(peak) || peak <= 0.0 || peak > max_float ||
      !std::isfinite(paper_white) || paper_white <= 0.0 || paper_white > max_float) return false;
  double grey;
  if (!GameCurveMidGrey(white_squared, &grey, brightness) || grey >= peak * 0.999999) return false;
  const double exposure = curve == ToneCurve::kGt7 ? Gt7Exposure(grey, peak, paper_white)
                         : curve == ToneCurve::kAgx ? AgxExposure(grey, peak) : grey;
  if (!std::isfinite(exposure) || exposure <= 0.0 || exposure > max_float) return false;
  const ToneCurveConstants result{float(curve), float(peak), float(paper_white), float(exposure)};
  if (!std::isfinite(result.peak) || result.peak <= 0.0f || !std::isfinite(result.paper_white) ||
      result.paper_white <= 0.0f || !std::isfinite(result.calibration) || result.calibration <= 0.0f) return false;
  *out = result;
  return true;
}

// The pipeline ladder may have retained the previous tone curve. Other draws
// keep their guest key for HDR classification, as before.
constexpr uint32_t DrawnToneMapWord(uint32_t guest_word, uint32_t drawn_word) {
  namespace sp = larecomp::shaderpack;
  return sp::chain::HasFeature(guest_word, sp::kFeatureToneCurve) ||
                 sp::chain::HasFeature(drawn_word, sp::kFeatureToneCurve)
             ? drawn_word : guest_word;
}

// The float redraw cannot reproduce alpha testing or unrelated pixel variants.
constexpr bool AcceptsToneMapWord(uint32_t word) {
  namespace sp = larecomp::shaderpack;
  return word == 0 || word == sp::chain::SoloWord(sp::kFeatureToneCurve);
}

// Keep the selected curve when constructing the float redraw's shader word.
constexpr uint32_t FloatToneMapWord(uint32_t word) {
  namespace sp = larecomp::shaderpack;
  return word | sp::chain::SoloWord(sp::kFeatureHdrScene);
}

}  // namespace mcla::gpu::hdr_tonemap_rules
