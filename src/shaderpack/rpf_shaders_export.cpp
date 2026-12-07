#include "shaderpack/rpf_shaders.h"

#include <fstream>
#include <system_error>

namespace larecomp::shaderpack {

namespace fs = std::filesystem;

std::string ExportRpfShaders(const RpfShaders& shaders, const fs::path& directory) {
  std::error_code error;
  if (!fs::create_directory(directory, error)) {
    return "cannot create a new export directory: " +
           (error ? error.message() : std::string("the directory already exists"));
  }

  const auto fail = [&](std::string message) {
    std::error_code cleanup;
    fs::remove_all(directory, cleanup);
    if (cleanup) message += ". Could not remove the incomplete export: " + cleanup.message();
    return message;
  };

  for (const RpfShaderFile& file : shaders.files) {
    // The reader emits only known names and hashes, separated by '/'.
    constexpr char kPathCharacters[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_/";
    if (file.path.empty() || file.path.front() == '/' || file.path.back() == '/' ||
        file.path.find("//") != std::string::npos ||
        file.path.find_first_not_of(kPathCharacters) != std::string::npos) {
      return fail("invalid archive shader path: " + file.path);
    }
    const fs::path target = directory / file.path;
    fs::create_directories(target.parent_path(), error);
    if (error) return fail("cannot create the parent of " + file.path + ": " + error.message());
    if (fs::exists(target, error) || error) return fail("cannot create " + file.path);

    std::ofstream output(target, std::ios::binary);
    if (!file.bytes.empty()) {
      output.write(reinterpret_cast<const char*>(file.bytes.data()),
                   static_cast<std::streamsize>(file.bytes.size()));
    }
    output.close();
    if (!output) return fail("cannot write " + file.path);
  }
  return {};
}

}  // namespace larecomp::shaderpack
