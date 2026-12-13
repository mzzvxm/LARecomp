#include "shaderpack/variants/tone_curve_normal.h"

#include <utility>

#include "shaderpack/variants/tone_curve_embedded.h"

namespace larecomp::shaderpack {
bool MakeToneCurveVariant(VariantDef* out, std::string* why) {
  std::string source;
  uint64_t fingerprint = 0;
  if (!EmbeddedToneCurveSource(&source, &fingerprint, why)) return false;
  *out = MakeToneCurveVariantFromText(std::move(source), fingerprint);
  return true;
}
}  // namespace larecomp::shaderpack
