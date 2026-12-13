#include "shaderpack/variants/tone_curve_embedded.h"

#include <string_view>

#include "shaderpack/hash.h"
#include "shaderpack/variants/tone_curve_sources.h"

#ifdef LARECOMP_TONE_CURVES_EMBEDDED
namespace {
const unsigned char kSelector[] = {
#include "tone_curve_select_bytes.inc"
};
const unsigned char kGt7[] = {
#include "tone_curve_gt7_bytes.inc"
};
const unsigned char kAces[] = {
#include "tone_curve_aces_bytes.inc"
};
const unsigned char kAgx[] = {
#include "tone_curve_agx_bytes.inc"
};
template <size_t N>
std::string_view Source(const unsigned char (&bytes)[N]) {
  return {reinterpret_cast<const char*>(bytes), N - 1};
}
}  // namespace
#endif

namespace larecomp::shaderpack {
bool EmbeddedToneCurveSource(std::string* output, uint64_t* fingerprint, std::string* error) {
  *fingerprint = 0;
#ifdef LARECOMP_TONE_CURVES_EMBEDDED
  if (!FlattenToneCurveSources(Source(kSelector), Source(kGt7), Source(kAces), Source(kAgx), output, error)) return false;
  *fingerprint = Xxh3(*output);
  return true;
#else
  output->clear();
  *error = "tone curve shader sources were not embedded in this build";
  return false;
#endif
}
}  // namespace larecomp::shaderpack
