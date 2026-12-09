#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "os/file_replace.h"
#include "vulkan_pipeline_cache_rules.h"

namespace mcla::gpu::pipeline_prebuild_publish {

// After the native cache save, atomically publish the stamp. An empty reason means success.
inline std::string PublishStamp(vulkan_pipeline_cache::SaveResult saved,
                                const std::filesystem::path& path, std::string stamp,
                                std::string_view cache_name, std::string_view receipt,
                                const larecomp::os::MoveHooks& hooks = {}) {
  using vulkan_pipeline_cache::SaveResult;
  if (saved == SaveResult::kFailed) {
    return "The Vulkan pipeline cache could not be saved. See the log for details.";
  }
  if (saved == SaveResult::kHeaderOnly) {
    stamp += vulkan_pipeline_cache::kHeaderOnlyStamp;
    stamp += cache_name;
    stamp += '\n';
  }
  stamp += receipt;

  std::string why;
  const auto moved =
      larecomp::os::WriteFileReplacing(path, stamp.data(), stamp.size(), &why, {}, hooks);
  if (larecomp::os::Succeeded(moved)) {
    return {};
  }
  const std::u8string target = path.u8string();
  return "The pipeline preparation stamp could not be written: " + why + " (" +
         std::string(target.begin(), target.end()) + ").";
}

}  // namespace mcla::gpu::pipeline_prebuild_publish
