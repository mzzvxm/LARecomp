// Every compute pipeline of the renderer states its thread group size. Metal dispatches with the size in the pipeline desc; D3D12
// and Vulkan take it from the shader, so a desc without one only fails on the Mac. Reads the sources: no device, no game.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

// The number of top-level arguments between the bracket at `open` and its match.
int Arguments(const std::string& s, size_t open) {
  int depth = 0, commas = 0;
  for (size_t i = open; i < s.size(); ++i) {
    const char c = s[i];
    if (c == '(' || c == '{' || c == '[') {
      ++depth;
    } else if (c == ')' || c == '}' || c == ']') {
      if (--depth == 0) return commas + 1;
    } else if (c == ',' && depth == 1) {
      ++commas;
    }
  }
  return 0;
}

int checks = 0, failures = 0;

void Check(bool ok, const std::string& file, const std::string& s, size_t at) {
  ++checks;
  if (ok) return;
  size_t line = 1;
  for (size_t i = 0; i < at; ++i) line += s[i] == '\n';
  std::printf("FAIL: %s:%zu makes a compute pipeline with no thread group size\n", file.c_str(), line);
  ++failures;
}

}  // namespace

int main(int argc, char** argv) {
  // The folder of the sources: the argument, else the one this file is in.
  const std::filesystem::path dir = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(__FILE__).parent_path();
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    const std::filesystem::path path = entry.path();
    const std::string name = path.filename().string();
    if (path.extension() != ".cpp" || name.ends_with("_test.cpp")) continue;
    std::ifstream in(path, std::ios::binary);
    const std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // A desc written out: layout, shader and the three sizes, or the sizes assigned right after a bare declaration.
    const std::string type = "RenderComputePipelineDesc";
    for (size_t at = s.find(type); at != std::string::npos; at = s.find(type, at + 1)) {
      size_t next = s.find_first_not_of(" \n", at + type.size());
      if (next == std::string::npos || s[next] == '&') continue;  // a parameter
      if (s[next] != '(' && s[next] != '{') {
        next = s.find_first_of("(;{=", next);
        if (next != std::string::npos && s[next] == ';') {
          Check(s.substr(at, 600).find("threadGroupSizeX") != std::string::npos, name, s, at);
          continue;
        }
        if (next == std::string::npos || s[next] == '=') continue;
      }
      Check(Arguments(s, next) == 5, name, s, at);
    }
    // A desc written as a braced list in the call.
    const std::string call = "ComputePipeline({";
    for (size_t at = s.find(call); at != std::string::npos; at = s.find(call, at + 1)) {
      Check(Arguments(s, at + call.size() - 1) == 5, name, s, at);
    }
  }
  std::printf("compute group sizes: %d pipelines, %d failures\n", checks, failures);
  return failures || checks < 30 ? 1 : 0;
}
