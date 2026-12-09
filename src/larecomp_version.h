#pragma once

#define LARECOMP_PRODUCT_NAME "LARecomp"

#ifndef RC_INVOKED
namespace larecomp {

// Defined by the final executable so archived code uses the same identity.
extern const char* const kBuildId;
extern const char* const kBuildCommit;

}  // namespace larecomp
#endif
