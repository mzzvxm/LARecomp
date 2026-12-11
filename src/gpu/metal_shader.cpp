#include "metal_shader.h"

#include <plume_metal.h>
#include <rex/logging/log_category.h>
#include <spirv_msl.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <regex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace mcla::gpu::metal_shader {
namespace {
struct Timing { std::string name; bool reported = false; };
std::mutex timing_mutex;
std::unordered_map<const plume::RenderShader*, Timing> timings;
std::string PadSets(const std::string& source) {
  std::istringstream in(source);
  std::ostringstream out;
  std::string line;
  bool in_set = false;
  unsigned next = 0;
  const std::regex id(R"(\[\[id\((\d+)\)\]\])");
  while (std::getline(in, line)) {
    if (line.find("struct spvDescriptorSetBuffer") != std::string::npos) {
      in_set = true;
      next = 0;
      out << line << '\n';
      if (!std::getline(in, line)) throw std::runtime_error("missing descriptor set body");
      out << line << '\n';
      continue;
    }
    if (in_set && line == "};") in_set = false;
    else if (in_set) {
      std::smatch match;
      if (!std::regex_search(line, match, id)) throw std::runtime_error("missing descriptor ID: " + line);
      const auto index = static_cast<unsigned>(std::stoul(match[1].str()));
      if (index < next) throw std::runtime_error("descriptor IDs are out of order");
      while (next < index) {
        out << "\tconstant float* _PadResource" << next << " [[id(" << next << ")]];\n";
        ++next;
      }
      ++next;
    }
    out << line << '\n';
  }
  return out.str();
}
double Milliseconds(std::chrono::steady_clock::duration d) {
  return std::chrono::duration<double, std::milli>(d).count();
}
}  // namespace

Conversion Convert(const void* data, uint64_t size, const char* entry, unsigned version, bool flip_y) {
  Conversion result;
  try {
    if (!data || !size || size % sizeof(uint32_t)) throw std::runtime_error("invalid SPIR-V bytecode");
    std::vector<uint32_t> words(size / sizeof(uint32_t));
    std::memcpy(words.data(), data, size);
    spirv_cross::CompilerMSL compiler(std::move(words));
    auto options = compiler.get_msl_options();
    options.msl_version = version;
    options.argument_buffers = true;
    options.argument_buffers_tier = spirv_cross::CompilerMSL::Options::ArgumentBuffersTier::Tier2;
    options.texture_buffer_native = true;
    options.enable_decoration_binding = true;
    compiler.set_msl_options(options);
    for (uint32_t set = 0; set < 8; ++set) compiler.set_argument_buffer_device_address_space(set, true);
    for (auto stage : {spv::ExecutionModelVertex, spv::ExecutionModelFragment, spv::ExecutionModelGLCompute}) {
      spirv_cross::MSLResourceBinding binding;
      binding.stage = stage;
      binding.desc_set = spirv_cross::kPushConstDescSet;
      binding.binding = spirv_cross::kPushConstBinding;
      binding.msl_buffer = 8;
      compiler.add_msl_resource_binding(binding);
    }
    auto common = compiler.get_common_options();
    common.vertex.flip_vert_y = flip_y;
    compiler.set_common_options(common);
    const std::string old_entry = entry ? entry : "main";
    const auto entries = compiler.get_entry_points_and_stages();
    auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& e) { return e.name == old_entry; });
    if (it == entries.end()) throw std::runtime_error("SPIR-V entry point not found: " + old_entry);
    result.entry = "larecomp_main";
    compiler.rename_entry_point(old_entry, result.entry, it->execution_model);
    compiler.set_entry_point(result.entry, it->execution_model);
    result.source = "// plume_msl_version=" + std::to_string(version) + "\n" + PadSets(compiler.compile());
  } catch (const std::exception& e) {
    result.error = e.what();
  }
  return result;
}

std::unique_ptr<plume::RenderShader> Create(plume::RenderDevice* device, const void* data,
    uint64_t size, const char* entry, const char* name, bool set_name, std::string& error) {
  const auto start = std::chrono::steady_clock::now();
  auto msl = Convert(data, size, entry, plume::kMetalMslVersion);
  const auto converted = std::chrono::steady_clock::now();
  if (!msl.error.empty()) { error = msl.error.substr(0, msl.error.find('\n')); return nullptr; }
  auto shader = device->createShader(msl.source.data(), msl.source.size(), msl.entry.c_str(), plume::RenderShaderFormat::METAL);
  const auto compiled = std::chrono::steady_clock::now();
  auto* metal = static_cast<plume::MetalShader*>(shader.get());
  if (!metal || !metal->library) {
    error = metal ? metal->compileError : "Plume returned no shader";
    const auto newline = error.find('\n');
    if (newline != std::string::npos) error.resize(newline);
    return nullptr;
  }
  if (set_name && name) shader->setName(name);
  {
    std::lock_guard lock(timing_mutex);
    timings[shader.get()] = {name ? name : "?", false};
  }
  static std::atomic<unsigned> count{0};
  REXLOG_INFO("[gpu] Metal shader '{}' converted {:.2f} ms, library {:.2f} ms (count {})",
              name ? name : "?", Milliseconds(converted - start), Milliseconds(compiled - converted), ++count);
  return shader;
}

void RecordFirstPipeline(const plume::RenderShader* shader, double milliseconds) {
  if (!shader) return;
  std::lock_guard lock(timing_mutex);
  auto it = timings.find(shader);
  if (it != timings.end() && !it->second.reported) {
    it->second.reported = true;
    REXLOG_INFO("[gpu] Metal shader '{}' first pipeline {:.2f} ms", it->second.name, milliseconds);
  }
}
}
