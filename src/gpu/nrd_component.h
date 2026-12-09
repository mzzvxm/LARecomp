#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace mcla::gpu {

class NrdModule {
 public:
  using Symbol = void (*)();

  // Supply the build configuration's key and a validator that fills the function table.
  // The returned table keeps the module loaded for the lifetime of the shared pointer.
  // The restricted search covers the module. On Linux, its imports follow the game's
  // usual library resolution and are expected to be mapped already.
  // The receipt binds the verified files to the build configuration, install path and
  // machine. It assumes the install directory is trusted.
  template <typename Api, typename Validate>
  static std::shared_ptr<const Api> Open(const std::filesystem::path& directory,
                                         std::string_view toolchain_key,
                                         const Validate& validate, std::string& error) {
    struct State {
      std::shared_ptr<const NrdModule> module;
      Api api{};
    };
    auto state = std::make_shared<State>();
    state->module = OpenModule(directory, toolchain_key, [&](const NrdModule& module, std::string& reason) {
      return validate(module, state->api, reason);
    }, error);
    if (!state->module) return {};
    return {state, &state->api};
  }

  ~NrdModule();
  NrdModule(const NrdModule&) = delete;
  NrdModule& operator=(const NrdModule&) = delete;

  // Available to the validator while the module is open.
  Symbol Resolve(const char* name) const;

 private:
  using Validator = std::function<bool(const NrdModule&, std::string&)>;
  static std::shared_ptr<const NrdModule> OpenModule(const std::filesystem::path& directory,
                                                    std::string_view toolchain_key,
                                                    const Validator& validate, std::string& error) noexcept;
  NrdModule() = default;
  void* handle_ = nullptr;
};

}  // namespace mcla::gpu
