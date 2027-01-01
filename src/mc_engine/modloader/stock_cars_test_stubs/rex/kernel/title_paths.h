#pragma once
#include <filesystem>
struct TestRuntime {
  struct Paths {
    struct Game {
      std::filesystem::path Get() const { return {}; }
    } game_root;
  };
  Paths GetTitlePaths() { return {}; }
};
inline TestRuntime test_runtime;
#define REX_RUNTIME() (&test_runtime)
