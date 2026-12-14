#include "xb_live.h"

namespace larecomp::xb {

// F8 sign-in is the opt-in. The old SDK relay flag cannot authorize xb.live.
bool Enabled() { return Available(); }

}  // namespace larecomp::xb
