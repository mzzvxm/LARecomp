// A check on the garage picture dictionaries a mod ships.
//
// Two faults are looked for, both measured against the 339 shipped dictionaries.
//
// The texture object. Its second word is the block map pointer the loader
// relocates; every shipped one holds 0 there. A value that is neither 0 nor an
// address inside the resource's own segments stops the game with "Invalid
// fixup" when the garage loads the picture. A file built with the object's
// first words one slot off carries a 1 there.
//
// The name. The garage binds each picture by name: the .xtd under
// garage/dyntextures/<folder>/<stem>.xtd has to hold a texture keyed by the
// hash of "garage/dyntextures/<folder>/<stem>.dds". A dictionary copied from
// another car and renamed only on disk still loads, and its picture is never
// found.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace mc::modloader {

enum class PictureFault {
    kBadTextureObject,  // loading it would stop the game
    kWrongName,         // loads, and the game never finds the picture
};

struct PictureProblem {
    PictureFault fault = PictureFault::kWrongName;
    uint32_t value = 0;    // kBadTextureObject: the bad block map pointer
    std::string expected;  // kWrongName: the texture name the game looks up
    std::string carried;   // kWrongName: the first name the dictionary holds
};

// `archive_path` is the entry the file replaces and `file` the whole RSC5 file as
// the mod ships it: compressed (20-byte header, then the stream) or bare
// segments behind a 16-byte header. True only when the file is a garage picture
// dictionary that was read in full and has one of the faults above; a bad
// texture object is reported ahead of a wrong name. Anything else, a file that
// cannot be read included, is false: the rest of the modloader already reports
// those.
bool FindPictureProblem(std::string_view archive_path, const uint8_t* file, size_t size,
                        PictureProblem& out);

}  // namespace mc::modloader
