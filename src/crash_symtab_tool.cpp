// larecomp_symtab_tool IMAGE OUTPUT
//
// Writes the names of IMAGE's code symbols to OUTPUT (crash_symtab.h), for the crash report. The build runs it on
// larecomp.exe after the link and before llvm-objcopy strips the symbol table. A problem with the image leaves no
// OUTPUT and the build goes on: the game then reports offsets only, as it did before (the exit status is 0). Only a
// wrong command line returns another status.

#include "crash_symtab_build.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cxxabi.h>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

bool ReadAll(const char* path, std::vector<uint8_t>* bytes) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  bytes->assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !file.bad();
}

// ThinLTO renames a function it made internal to "<name>.llvm.<digits>", and a demangled one then ends in " (.llvm.<digits>)": digits
// that tell the reader nothing and cost bytes in 20,000 names. The suffix is left off.
std::string WithoutLtoSuffix(const std::string& name) {
  const size_t at = name.rfind(".llvm.");
  if (at == std::string::npos || at + 6 >= name.size()) return name;
  for (size_t i = at + 6; i < name.size(); ++i) {
    if (name[i] < '0' || name[i] > '9') return name;
  }
  return name.substr(0, at);
}

// C++ names are shown demangled; a name that is not one (the translated code's rex_sub_82XXXXXX, C functions) stays as it is.
std::string Readable(const std::string& original) {
  const std::string name = WithoutLtoSuffix(original);
  if (name.size() > 2 && name[0] == '_' && name[1] == 'Z') {
    int status = 0;
    char* text = abi::__cxa_demangle(name.c_str(), nullptr, nullptr, &status);
    if (status == 0 && text) {
      std::string result(text);
      std::free(text);
      return result;
    }
    std::free(text);
  }
  return name;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: larecomp_symtab_tool IMAGE OUTPUT\n");
    return 2;
  }
  namespace symtab = larecomp::crash::symtab;
  const auto start = std::chrono::steady_clock::now();
  const std::string output = argv[2];
  std::remove(output.c_str());  // a failed run must not leave the file of an earlier link

  std::vector<uint8_t> image;
  if (!ReadAll(argv[1], &image)) {
    std::fprintf(stderr, "[symtab] warning: cannot read %s; no name file\n", argv[1]);
    return 0;
  }
  symtab::Extracted extracted;
  std::string error;
  if (!symtab::ExtractFromPe(image.data(), image.size(), &extracted, &error)) {
    std::fprintf(stderr, "[symtab] warning: %s: %s; no name file\n", argv[1], error.c_str());
    return 0;
  }
  if (extracted.symbols.empty()) {
    std::fprintf(stderr, "[symtab] warning: %s has no code symbols (%u in its table); no name file\n", argv[1],
                 extracted.symbols_in_table);
    return 0;
  }
  const size_t raw = extracted.symbols.size();
  for (symtab::Symbol& symbol : extracted.symbols) symbol.name = symtab::CutName(Readable(symbol.name));
  const std::vector<uint8_t> file =
      symtab::BuildFile(std::move(extracted.symbols), extracted.sections, extracted.id);

  const std::string partial = output + ".tmp";
  {
    std::ofstream out(partial, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    out.close();
    if (!out) {
      std::fprintf(stderr, "[symtab] warning: cannot write %s; no name file\n", partial.c_str());
      std::remove(partial.c_str());
      return 0;
    }
  }
  if (std::rename(partial.c_str(), output.c_str()) != 0) {
    std::fprintf(stderr, "[symtab] warning: cannot move %s to %s; no name file\n", partial.c_str(), output.c_str());
    std::remove(partial.c_str());
    return 0;
  }
  char id[33];
  symtab::IdText(extracted.id, id);
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::printf("[symtab] %s: %zu code symbols of %u in the table, %zu bytes, build id %s, %.2f s\n", output.c_str(), raw,
              extracted.symbols_in_table, file.size(), id, seconds);
  return 0;
}
