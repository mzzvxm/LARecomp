// AES-256 ECB.
//
// MCLA's RPF3 table of contents is protected by the rage crypto layer: the key
// schedule is built in sub_821E1610 from 32 bytes of the executable and the
// block loop in sub_821E1658 runs the *decrypt* pass sixteen times over
// (size & ~0xF) bytes. Reading an archive means repeating that; producing one
// the game accepts means running the inverse, encrypt sixteen times.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace mc::modloader {

// The key belongs to the game, so this source doesn't have it. It is read from default.xex in the
// player's own copy (archive_key.cpp), once, when the first archive is opened or written.
using ArchiveKeyReader = bool (*)(const std::filesystem::path& folder, uint8_t key[32]);
void SetArchiveKeyReader(ArchiveKeyReader reader);

// Reads the key out of default.xex in `folder` (archive_key.cpp, which also makes it the reader).
bool ReadArchiveKey(const std::filesystem::path& folder, uint8_t key[32]);

// A key of the caller's own, for programs that only open archives they wrote themselves (the tests).
void SetArchiveKey(const uint8_t key[32]);

// The key for the archive at `archive`: the game's executable is in the same folder. False when
// there is no reader or it found none. A later call tries again.
bool ArchiveKey(const std::filesystem::path& archive, uint8_t key[32]);

// Encrypts `len & ~0xF` bytes of `data` in place, ECB, `rounds` times over.
void Aes256EcbEncrypt(uint8_t* data, size_t len, const uint8_t key[32], int rounds);

// Decrypts `len & ~0xF` bytes of `data` in place, ECB, `rounds` times over.
void Aes256EcbDecrypt(uint8_t* data, size_t len, const uint8_t key[32], int rounds);

}  // namespace mc::modloader
