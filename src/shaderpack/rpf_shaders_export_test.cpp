#include "shaderpack/rpf_shaders.h"

#include <cstdio>
#include <fstream>
#include <iterator>

#include "os/file_replace.h"

namespace fs = std::filesystem;
namespace sp = larecomp::shaderpack;

namespace {

std::vector<uint8_t> ReadBytes(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

}  // namespace

int main() {
  const fs::path root = larecomp::os::UniqueTempPath(fs::temp_directory_path() / "larecomp-rpf-export-test");
  if (!fs::create_directory(root)) return 1;
  const fs::path output = root / "export with spaces";

  int failed = 0;
  const auto check = [&](bool ok, const char* description) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", description);
      ++failed;
    }
  };

  sp::RpfShaders shaders;
  shaders.files = {
      {"0x01234567", 0x01234567, false, {0x00, 0x0A, 0x0D, 0x1A, 0xFF}},
      {"cars/fxl_final/0xAABBCCDD", 0xAABBCCDD, true, {0x10, 0x80}},
      {"city/fxl_final/0xAABBCCDD", 0xAABBCCDD, false, {0x42}},
      {"ui/0x00000000", 0, false, {}},
  };
  check(sp::ExportRpfShaders(shaders, output).empty(), "export synthetic shader files");
  size_t count = 0;
  if (fs::is_directory(output)) {
    for (const auto& entry : fs::recursive_directory_iterator(output)) {
      if (entry.is_regular_file()) ++count;
    }
  }
  check(count == shaders.files.size(), "one export file per reader entry");
  for (const auto& file : shaders.files) {
    const fs::path path = output / file.path;
    check(fs::is_regular_file(path) && ReadBytes(path) == file.bytes, file.path.c_str());
  }

  sp::RpfShaders replacement = shaders;
  replacement.files.front().bytes = {0xFF};
  check(!sp::ExportRpfShaders(replacement, output).empty(), "refuse an existing destination");
  check(ReadBytes(output / shaders.files.front().path) == shaders.files.front().bytes,
        "preserve the existing export");

  const fs::path retry = root / "retry";
  replacement.files.push_back({"0x01234567/0xAABBCCDD", 0xAABBCCDD, false, {0xAA}});
  check(!sp::ExportRpfShaders(replacement, retry).empty(), "report a file and directory collision");
  check(!fs::exists(retry), "remove the incomplete export");
  check(sp::ExportRpfShaders(shaders, retry).empty(), "retry after the failed write");
  check(ReadBytes(retry / shaders.files.front().path) == shaders.files.front().bytes,
        "retry writes the bytes");

  const fs::path invalid = root / "invalid";
  replacement = shaders;
  replacement.files.push_back(shaders.files.front());
  check(!sp::ExportRpfShaders(replacement, invalid).empty(), "refuse duplicate file paths");
  check(!fs::exists(invalid), "remove the duplicate export");
  for (const char* path : {"", "../escaped", "/escaped", "C:escaped", "cars\\escaped",
                           "ui/", "cars//fxl_final/0xAABBCCDD"}) {
    replacement.files = {{path, 0, false, {0xAA}}};
    check(!sp::ExportRpfShaders(replacement, invalid).empty(), "refuse an invalid shader path");
    check(!fs::exists(invalid), "remove the invalid export");
  }
  check(!fs::exists(root / "escaped"), "keep writes in the export directory");

  std::error_code cleanup;
  fs::remove_all(root, cleanup);
  check(!cleanup, "remove test files");
  if (failed == 0) std::puts("RPF shader export: PASS");
  return failed ? 1 : 0;
}
