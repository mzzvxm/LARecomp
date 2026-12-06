#pragma once

#include <cstdint>
#include <vector>

#include "os/file_replace.h"

namespace mc::cinematic::director {

bool WritePngFile(const std::string& path_utf8, const uint8_t* pixels, uint32_t width, uint32_t height, size_t stride, bool bgra, std::string* error,
                  const larecomp::os::MoveHooks& hooks);

// Publish an already encoded PNG. The hooks allow replacement failures to be tested.
inline bool PublishPng(const std::filesystem::path& path, const std::vector<uint8_t>& png, std::string* error,
                       const larecomp::os::MoveHooks& hooks = {}) {
    return larecomp::os::Succeeded(larecomp::os::WriteFileReplacing(path, png.data(), png.size(), error, {}, hooks));
}

}  // namespace mc::cinematic::director
