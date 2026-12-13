#pragma once

#include <cstdint>
#include <string>

namespace larecomp::shaderpack {

// Assemble the four shader sources embedded in this build and fingerprint the
// normalized result. A missing, empty or malformed source returns false.
bool EmbeddedToneCurveSource(std::string* output, uint64_t* fingerprint, std::string* error);

}  // namespace larecomp::shaderpack
