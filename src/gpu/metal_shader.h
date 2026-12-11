#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace plume { struct RenderDevice; struct RenderShader; }

namespace mcla::gpu::metal_shader {
struct Conversion {
  std::string source;
  std::string entry;
  std::string error;
};

Conversion Convert(const void* data, uint64_t size, const char* entry, unsigned version, bool flip_y = true);
std::unique_ptr<plume::RenderShader> Create(plume::RenderDevice* device, const void* data,
    uint64_t size, const char* entry, const char* name, bool set_name, std::string& error);
void RecordFirstPipeline(const plume::RenderShader* shader, double milliseconds);
}
