#pragma once
// How a symbol's name is shaped before it goes into larecomp.exe.sym (the build tool, src/crash_symtab_tool.cpp, and the host test, crash_symtab_test.cpp):
// ThinLTO's suffix is dropped and a C++ name is demangled. The demangler is the C++ runtime's (<cxxabi.h>: the MinGW, Linux and macOS toolchains); where
// there is none, a name is left as the linker wrote it (kCanDemangle says which).

#include <stdlib.h>

#include <string>

#include "crash_symtab_build.h"

#if defined(__has_include)
#if __has_include(<cxxabi.h>)
#include <cxxabi.h>
#define LARECOMP_SYMTAB_HAS_CXXABI 1
#endif
#endif

namespace larecomp::crash::symtab {

#ifdef LARECOMP_SYMTAB_HAS_CXXABI
inline constexpr bool kCanDemangle = true;
#else
inline constexpr bool kCanDemangle = false;
#endif

// ThinLTO renames a function it made internal to "<name>.llvm.<digits>", and a demangled one then ends in " (.llvm.<digits>)": digits
// that tell the reader nothing and cost bytes in 20,000 names. The suffix is left off, only when it is ".llvm." and digits to the end of a
// name that has something before it; anything else that merely looks like it is kept.
inline std::string WithoutLtoSuffix(const std::string& name) {
  const size_t at = name.rfind(".llvm.");
  if (at == std::string::npos || at == 0 || at + 6 >= name.size()) return name;
  for (size_t i = at + 6; i < name.size(); ++i) {
    if (name[i] < '0' || name[i] > '9') return name;
  }
  return name.substr(0, at);
}

// C++ names are shown demangled; a name that is not one (the translated code's rex_sub_82XXXXXX, C functions) stays as it is, and so does one the
// demangler refuses.
inline std::string Readable(const std::string& original) {
  const std::string name = WithoutLtoSuffix(original);
#ifdef LARECOMP_SYMTAB_HAS_CXXABI
  if (name.size() > 2 && name[0] == '_' && name[1] == 'Z') {
    int status = 0;
    char* text = abi::__cxa_demangle(name.c_str(), nullptr, nullptr, &status);
    if (status == 0 && text) {
      std::string result(text);
      free(text);
      return result;
    }
    free(text);
  }
#endif
  return name;
}

// The name as the file holds it.
inline std::string FileName(const std::string& original) { return CutName(Readable(original)); }

}  // namespace larecomp::crash::symtab
