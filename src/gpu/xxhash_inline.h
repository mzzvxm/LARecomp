// XXH3 for the renderer: XXH3_64bits and XXH3_64bits_withSeed, header only.
//
// rexglue 0.10's rex/hash.h pulled xxhash.h in for every includer. In 0.11 it does not (rex::HashXXH3 is a
// function of the SDK library, and there is no seeded form), so the renderer includes xxHash directly,
// as the SDK did: XXH_INLINE_ALL, nothing to link. xxhash.h comes from the folder src/gpu/CMakeLists.txt
// finds (LARECOMP_XXHASH_INCLUDE_DIR, else LAR-XenosRecomp's thirdparty/xxHash, the same copy
// src/shaderpack uses). XXH3's output does not depend on the xxHash version, so the hashes (texture
// contents, pipeline keys) are the ones 0.10 computed.
//
// XXH_X86DISPATCH stays off, as in the SDK: the hashes run on several threads, and the dispatch writes its
// function pointers on the first call without any synchronisation.

#pragma once

#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif

// xxHash reads its input through typed unaligned 64-bit loads by default on GNU-style compilers (clang for MinGW, clang and gcc on
// Linux). The renderer hashes whole structs of pointers and 32-bit integers, and a typed load of memory that was last written as
// another type breaks the strict aliasing rule: under ThinLTO the hash is inlined next to the stores that fill the key, the
// optimiser takes the loads to be unaffected by them, and a lookup and the insert after it can hash the same key to two different
// values, so the lookup never finds what the insert stored. Reading through memcpy has no such rule and is the same load on x86-64
// (the MSVC-style compiler already reads this way).
#ifndef XXH_FORCE_MEMORY_ACCESS
#define XXH_FORCE_MEMORY_ACCESS 0
#endif

#include <xxhash.h>

// If xxhash.h was already included by someone else, or the build set the mode, the define above did not take effect.
#if XXH_FORCE_MEMORY_ACCESS != 0
#error "xxHash must read through memcpy (XXH_FORCE_MEMORY_ACCESS 0) in the renderer: see the note above"
#endif
