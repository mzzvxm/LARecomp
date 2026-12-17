#include "citypack/guest_hash.h"

// Header only, as the renderer's own copy (src/gpu/xxhash_inline.h): no dispatch (XXH_X86DISPATCH stays off, as in the SDK), nothing to link.
#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif
// Reads through memcpy (XXH_FORCE_MEMORY_ACCESS 0), as the renderer does (src/gpu/xxhash_inline.h explains why): the default typed loads
// break strict aliasing when the hashed memory was written as another type.
#ifndef XXH_FORCE_MEMORY_ACCESS
#define XXH_FORCE_MEMORY_ACCESS 0
#endif
#include <xxhash.h>

namespace larecomp::citypack {

uint64_t HashGuestBytes(const void* data, size_t size) { return uint64_t(XXH3_64bits(data, size)); }

}  // namespace larecomp::citypack
