#pragma once
// Which source names an address in a crash report or a thread report, and how a name found in larecomp.exe.sym is turned into the line's
// numbers (Windows reports; the pieces that need no Windows are portable, so a host test program calls them: src/crash_names_test.cpp).
//
// A MinGW build of the game has no PDB. Its names come from larecomp.exe.sym (crash_symtab.h), and dbghelp, asked for an address in
// larecomp.exe on that build, answers with the executable's only export, a name that is wrong for nearly every frame. So on a MinGW
// build an address inside larecomp.exe is named from the names file or it is "<no symbol>"; dbghelp is asked for every other module.
// A build that makes no names file (the native Windows build, which has a PDB) asks dbghelp for everything, as before.

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "crash_symtab.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace larecomp::crash::names {

// True where the build makes larecomp.exe.sym (the MinGW build; CMakeLists.txt writes it after the link).
#if defined(__MINGW32__)
inline constexpr bool kBuildMakesNamesFile = true;
#else
inline constexpr bool kBuildMakesNamesFile = false;
#endif

// What the report's "Names:" line (and the start-up line "[crash] names for this build:") says about the names of larecomp.exe's own functions.
enum class State {
  kOpen,               // larecomp.exe.sym is open: N names
  kHeadersUnreadable,  // the executable's own headers could not be read, so there is no build id and no image to name
  kPathUnreadable,
  kNoFile,             // larecomp.exe.sym is not beside the executable
  kOtherBuild,         // it is from another build than this executable
  kDamaged,            // it is not a names file, or short, or inconsistent
  kFromPdb,            // this build makes no names file: its PDB names the frames, through dbghelp
};

// Writes the line's text into `out`. `id` is the executable's build id as text (null when unknown); `count` is the number of names (kOpen).
inline void DescribeState(char* out, size_t cap, State state, const char* id, unsigned count, bool build_makes_names_file) {
  char tail[64] = "";
  if (id) std::snprintf(tail, sizeof(tail), " (build id %s)", id);
  switch (state) {
    case State::kOpen:
      std::snprintf(out, cap, "larecomp.exe.sym, %u names%s", count, tail);
      break;
    case State::kHeadersUnreadable:
      std::snprintf(out, cap, build_makes_names_file ? "no names: the executable's headers cannot be read"
                                                      : "names come from the PDB (the executable's headers cannot be read for its build id)");
      break;
    case State::kPathUnreadable:
      std::snprintf(out, cap, "no names: the executable's path is not readable%s", tail);
      break;
    case State::kNoFile:
      std::snprintf(out, cap, "no names: larecomp.exe.sym is not beside the executable%s", tail);
      break;
    case State::kOtherBuild:
      std::snprintf(out, cap, "no names: larecomp.exe.sym is from another build than this executable%s", tail);
      break;
    case State::kDamaged:
      std::snprintf(out, cap, "no names: larecomp.exe.sym is damaged or not a name file%s", tail);
      break;
    case State::kFromPdb:
      std::snprintf(out, cap, "names come from the PDB (this build makes no larecomp.exe.sym)%s", tail);
      break;
  }
}

enum class Source {
  kNames,     // larecomp.exe.sym (and "<no symbol>" when it has no name for the address)
  kNoSymbol,  // the address is in larecomp.exe, the build needs the names file and none is open: "<no symbol>"
  kDbghelp,   // the platform's own symbols
};

inline Source ChooseSource(bool in_own_image, bool names_open, bool build_makes_names_file) {
  if (!in_own_image) return Source::kDbghelp;
  if (names_open) return Source::kNames;
  return build_makes_names_file ? Source::kNoSymbol : Source::kDbghelp;
}

// Where larecomp.exe is loaded: [base, base + size), size being the image's SizeOfImage (0: not known, no address is inside).
struct OwnImage {
  uint64_t base = 0;
  uint64_t size = 0;
  bool Contains(uint64_t address) const { return size != 0 && address >= base && address - base < size; }
};

enum class Answer {
  kNotMine,  // not for the names: ask dbghelp
  kNamed,    // `name` and `displacement` are filled in
  kNoName,   // the address is ours and has no name: "<no symbol>", dbghelp is not asked
};

// The address a name is looked up at: the one the call returns to belongs to the function that made the call, so a return address is looked up
// at the byte before it (a call that ends a function, as one to abort() does, returns to the start of the next function).
inline uint64_t LookupAddress(uint64_t address, bool is_return) { return is_return && address != 0 ? address - 1 : address; }

// The names of the executable: what ResolveOwn needs, read through `io` (the positioned read of the open file).
struct Own {
  const symtab::Table* table = nullptr;
  symtab::Io io;
  OwnImage image;
  bool build_makes_names_file = kBuildMakesNamesFile;
};

// Names `address` of this process. On kNamed, `displacement` is the distance of `address` itself from the start of the function (not of the
// byte the name was looked up at). Allocates nothing, takes no lock: it runs in the crash handler.
inline Answer NameAddress(const Own& own, uint64_t address, bool is_return, char* name, size_t cap, uint64_t* displacement) {
  const uint64_t at = LookupAddress(address, is_return);
  const bool open = own.table && own.table->state() == symtab::Table::State::kOpen;
  switch (ChooseSource(own.image.Contains(at), open, own.build_makes_names_file)) {
    case Source::kDbghelp:
      return Answer::kNotMine;
    case Source::kNoSymbol:
      return Answer::kNoName;
    case Source::kNames:
      break;
  }
  uint32_t start = 0;
  if (!own.table->Lookup(own.io, static_cast<uint32_t>(at - own.image.base), name, cap, &start)) return Answer::kNoName;
  *displacement = (at - own.image.base - start) + (address - at);
  return Answer::kNamed;
}

// What a frame line of the crash report shows, from the names file's answer and whether dbghelp may be asked (the report holds its lock; with the lock
// held by a lookup that has not returned it does not, and the report has addresses where dbghelp would have named them). The names file is asked first and
// needs no dbghelp: an address it answers keeps its name, or its "<no symbol>", while dbghelp is busy.
enum class FrameName {
  kOwnName,     // the name the names file gave
  kNoSymbol,    // an address in larecomp.exe that the names file has no name for: "<no symbol>"
  kFromDbghelp,  // dbghelp names it (and its source line)
  kBusy,        // dbghelp is not ours to ask and the address needs it: the module and the offset only
};

inline FrameName ChooseFrameName(Answer answer, bool dbghelp_available) {
  switch (answer) {
    case Answer::kNamed:
      return FrameName::kOwnName;
    case Answer::kNoName:
      return FrameName::kNoSymbol;
    case Answer::kNotMine:
      break;
  }
  return dbghelp_available ? FrameName::kFromDbghelp : FrameName::kBusy;
}

#ifdef _WIN32
// Reads `size` bytes of `file` at `offset` and nothing else: the offset travels with the call, so two threads can read at once and no file
// position is shared. False: the read failed or came back short.
inline bool ReadFileAt(HANDLE file, uint64_t offset, void* buffer, size_t size) {
  if (file == INVALID_HANDLE_VALUE || size > 0xFFFFu) return false;
  OVERLAPPED at{};
  at.Offset = static_cast<DWORD>(offset);
  at.OffsetHigh = static_cast<DWORD>(offset >> 32);
  DWORD got = 0;
  return ReadFile(file, buffer, static_cast<DWORD>(size), &got, &at) != FALSE && got == size;
}
#endif

}  // namespace larecomp::crash::names
