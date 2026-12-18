#pragma once
// The names of our own functions for a crash report (Windows, MinGW build).
//
// A MinGW build of the game is stripped of its COFF symbol table (larecomp.exe.debug keeps what the strip took out), and
// dbghelp reads PDB files, not DWARF, so a frame inside larecomp.exe reads "larecomp.exe+0x770BC  <no symbol>".
// A PDB made by lld holds only the symbols that are visible outside their object file; ThinLTO makes about a third of the
// functions of a player build local by the time it links (21,700 of 61,800 code addresses in one), and for those dbghelp
// would answer with the nearest public symbol before them, a wrong name. Instead the build writes larecomp.exe.sym beside
// the executable: the names of the executable's code symbols, taken from its own symbol table just before the table is
// stripped, sorted by address.
// This file is the format and the lookup; crash_symtab_build.h makes the file (the build tool and the host test).
//
// The lookup runs inside the crash handler, so it allocates nothing, takes no lock and reads the file through one
// callback (ReadFile on Windows, a memory buffer in the test, src/crash_symtab_test.cpp). Every failure is "no name":
// a missing, short, damaged or foreign file leaves the report as it is without the file.
//
// File layout (little endian):
//   Header (64 bytes)
//   entries: count * { uint32 rva; uint32 name }, sorted by rva, one entry for each rva. `name` is an offset into
//            the names blob, or kNoName for the first byte after a code section (nothing is named from there).
//   names:   NUL terminated strings.

#include <stddef.h>
#include <stdint.h>

namespace larecomp::crash::symtab {

constexpr uint32_t kVersion = 1;
constexpr uint32_t kNoName = 0xFFFFFFFFu;
constexpr uint32_t kHeaderBytes = 64;
constexpr size_t kMaxNameBytes = 255;  // what a report shows of one name; longer names are cut when the file is made

struct ImageId {
  uint8_t bytes[16] = {};
  bool operator==(const ImageId& other) const {
    for (int i = 0; i < 16; ++i) {
      if (bytes[i] != other.bytes[i]) return false;
    }
    return true;
  }
  bool operator!=(const ImageId& other) const { return !(*this == other); }
};

struct Header {
  char magic[8];          // "LARSYM01"
  uint32_t version;       // kVersion
  uint32_t header_bytes;  // kHeaderBytes
  uint8_t id[16];         // the executable's build id (ImageIdOf)
  uint32_t count;         // entries
  uint32_t entries_offset;
  uint32_t names_offset;
  uint32_t names_bytes;
  uint32_t code_end;    // where the executable's last code section ends (RVA): an image that ends before it is not the build
  uint32_t reserved[3];
};
static_assert(sizeof(Header) == kHeaderBytes, "the file header is 64 bytes");

struct Entry {
  uint32_t rva;
  uint32_t name;
};
static_assert(sizeof(Entry) == 8, "an entry is 8 bytes");

constexpr char kMagic[8] = {'L', 'A', 'R', 'S', 'Y', 'M', '0', '1'};

// Reads `size` bytes at `offset` of the file; false when it cannot (no partial reads).
struct Io {
  bool (*read)(void* context, uint64_t offset, void* buffer, size_t size) = nullptr;
  void* context = nullptr;
};

// --- the executable's id ------------------------------------------------------------------------------------------
// The id is the GUID of the CodeView record in the debug directory: lld writes one into every executable it links
// (the .buildid section) and it is computed from the contents of the output, so it changes whenever the code does.
// llvm-objcopy leaves it alone, so the exe that has been through --strip-all has the id of the file that was read.
// An image without that record is identified by its time stamp, size of code and entry point (marker byte 0xFD at the
// end): fields the strip leaves alone. SizeOfImage is not among them: stripping removes the debug sections at its end.

// A view of a PE image by RVA: `at(context, rva, size)` returns a pointer to `size` readable bytes of the image at
// that RVA, or null. The loaded process image is one view (base + rva), the file read by the tool is another.
struct ImageView {
  const uint8_t* (*at)(void* context, uint32_t rva, uint32_t size) = nullptr;
  void* context = nullptr;
};

namespace detail {
inline uint16_t Le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
inline uint32_t Le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}
}  // namespace detail

// The id and the size of a PE32+ image. False when the headers are not those of a 64-bit PE image.
inline bool ImageIdOf(const ImageView& view, ImageId* id, uint32_t* image_size) {
  if (!view.at) return false;
  const uint8_t* dos = view.at(view.context, 0, 64);
  if (!dos || dos[0] != 'M' || dos[1] != 'Z') return false;
  const uint32_t nt_rva = detail::Le32(dos + 0x3C);
  if (nt_rva < 64 || nt_rva > 0x10000) return false;
  const uint8_t* nt = view.at(view.context, nt_rva, 24 + 112 + 8 * 8);  // signature, file header, optional header up to the debug entry
  if (!nt || nt[0] != 'P' || nt[1] != 'E' || nt[2] != 0 || nt[3] != 0) return false;
  const uint8_t* optional = nt + 24;
  if (detail::Le16(optional) != 0x20B) return false;  // PE32+
  const uint32_t stamp = detail::Le32(nt + 8);
  *image_size = detail::Le32(optional + 56);
  const uint32_t code_bytes = detail::Le32(optional + 4);
  const uint32_t entry_point = detail::Le32(optional + 16);
  const uint32_t directories = detail::Le32(optional + 108);
  const uint8_t* debug_entry = optional + 112 + 6 * 8;
  *id = ImageId{};
  if (directories > 6) {
    const uint32_t debug_rva = detail::Le32(debug_entry);
    const uint32_t debug_bytes = detail::Le32(debug_entry + 4);
    for (uint32_t at = 0; debug_rva != 0 && at + 28 <= debug_bytes && at < 28 * 8; at += 28) {
      const uint8_t* entry = view.at(view.context, debug_rva + at, 28);
      if (!entry) break;
      const uint32_t type = detail::Le32(entry + 12);
      const uint32_t data_bytes = detail::Le32(entry + 16);
      const uint32_t data_rva = detail::Le32(entry + 20);
      if (type != 2 || data_bytes < 24 || data_rva == 0) continue;  // not CodeView
      const uint8_t* data = view.at(view.context, data_rva, 24);
      if (!data || data[0] != 'R' || data[1] != 'S' || data[2] != 'D' || data[3] != 'S') continue;
      for (int i = 0; i < 16; ++i) id->bytes[i] = data[4 + i];
      return true;
    }
  }
  for (int i = 0; i < 4; ++i) {
    id->bytes[i] = static_cast<uint8_t>(stamp >> (8 * i));
    id->bytes[4 + i] = static_cast<uint8_t>(code_bytes >> (8 * i));
    id->bytes[8 + i] = static_cast<uint8_t>(entry_point >> (8 * i));
  }
  id->bytes[15] = 0xFD;
  return true;
}

// "0123456789ABCDEF0123456789ABCDEF" (32 characters and a NUL).
inline void IdText(const ImageId& id, char out[33]) {
  for (int i = 0; i < 16; ++i) {
    out[2 * i] = "0123456789ABCDEF"[id.bytes[i] >> 4];
    out[2 * i + 1] = "0123456789ABCDEF"[id.bytes[i] & 15];
  }
  out[32] = 0;
}

// --- the table ----------------------------------------------------------------------------------------------------

class Table {
 public:
  enum class State {
    kNotOpened,     // Open was not called, or the file is not there
    kOpen,          // the file belongs to this executable
    kOtherBuild,    // a file of another build: not used
    kNotATable,     // not a file of this format, or short or inconsistent: not used
  };

  State state() const { return state_; }
  uint32_t count() const { return header_.count; }

  // Reads the header and checks it against this executable: the build id, and that the loaded image (`image_size`, its
  // SizeOfImage) reaches as far as the code the names are for. `file_bytes` is the size of the file.
  State Open(const Io& io, uint64_t file_bytes, const ImageId& expected, uint32_t image_size) {
    state_ = State::kNotATable;
    if (!io.read || file_bytes < kHeaderBytes) return state_;
    Header h;
    if (!io.read(io.context, 0, &h, sizeof(h))) return state_;
    for (int i = 0; i < 8; ++i) {
      if (h.magic[i] != kMagic[i]) return state_;
    }
    if (h.version != kVersion || h.header_bytes != kHeaderBytes || h.count == 0) return state_;
    if (h.entries_offset < kHeaderBytes || h.names_offset < h.entries_offset) return state_;
    const uint64_t entries_end = static_cast<uint64_t>(h.entries_offset) + static_cast<uint64_t>(h.count) * sizeof(Entry);
    if (entries_end > h.names_offset || static_cast<uint64_t>(h.names_offset) + h.names_bytes > file_bytes) return state_;
    ImageId stored;
    for (int i = 0; i < 16; ++i) stored.bytes[i] = h.id[i];
    if (stored != expected || h.code_end > image_size) {  // the loaded image is the stripped one: smaller than the file the names were read from
      state_ = State::kOtherBuild;
      return state_;
    }
    header_ = h;
    state_ = State::kOpen;
    return state_;
  }

  // The name of the code symbol that covers `rva`: the last entry at or before it, unless that is the end of a code
  // section. `symbol_rva` is where the symbol starts. False: no name (not open, no entry, a read failed).
  bool Lookup(const Io& io, uint32_t rva, char* name, size_t cap, uint32_t* symbol_rva) const {
    if (state_ != State::kOpen || !io.read || !name || cap < 2) return false;
    uint32_t low = 0;
    uint32_t high = header_.count;  // the answer is in [low, high): entries below `low` start at or before rva
    Entry best{};
    bool found = false;
    while (low < high) {
      const uint32_t middle = low + (high - low) / 2;
      Entry entry;
      if (!io.read(io.context, static_cast<uint64_t>(header_.entries_offset) + static_cast<uint64_t>(middle) * sizeof(Entry),
                   &entry, sizeof(entry))) {
        return false;
      }
      if (entry.rva <= rva) {
        best = entry;
        found = true;
        low = middle + 1;
      } else {
        high = middle;
      }
    }
    if (!found || best.name == kNoName || best.name >= header_.names_bytes) return false;
    size_t want = cap - 1;
    const uint64_t left = header_.names_bytes - best.name;
    if (want > left) want = static_cast<size_t>(left);
    if (!io.read(io.context, static_cast<uint64_t>(header_.names_offset) + best.name, name, want)) return false;
    size_t length = 0;
    while (length < want && name[length] != 0) ++length;
    name[length] = 0;
    if (length == 0) return false;
    if (symbol_rva) *symbol_rva = best.rva;
    return true;
  }

 private:
  State state_ = State::kNotOpened;
  Header header_{};
};

}  // namespace larecomp::crash::symtab
