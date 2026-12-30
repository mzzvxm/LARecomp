#pragma once
// The tests' own archives are written and read with a key of the tests: the game's isn't in this source.

#include <cstdint>

#include "aes256.h"

namespace mc::modloader {

inline void UseTestArchiveKey() {
    uint8_t key[32];
    for (int i = 0; i < 32; ++i) key[i] = static_cast<uint8_t>(i * 7 + 1);
    SetArchiveKey(key);
}

}  // namespace mc::modloader
