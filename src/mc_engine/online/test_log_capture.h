#pragma once

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

#include "log_writer.h"

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

// Captures the actual stdout of a server log site in an in-process test.
class TestLogCapture {
 public:
  explicit TestLogCapture(std::filesystem::path path) : path_(std::move(path)) {
    larecomp::online::FlushLog(std::chrono::seconds(1));
    std::fflush(stdout);
    std::FILE* capture = std::fopen(path_.string().c_str(), "wb");
    if (!capture) return;
#ifdef _WIN32
    saved_ = _dup(_fileno(stdout));
    const bool redirected = saved_ >= 0 && _dup2(_fileno(capture), _fileno(stdout)) == 0;
#else
    saved_ = dup(fileno(stdout));
    const bool redirected = saved_ >= 0 && dup2(fileno(capture), fileno(stdout)) >= 0;
#endif
    std::fclose(capture);
    if (!redirected) Restore();
  }
  TestLogCapture(const TestLogCapture&) = delete;
  TestLogCapture& operator=(const TestLogCapture&) = delete;
  ~TestLogCapture() { Restore(); }

  bool good() const { return saved_ >= 0; }
  std::string Finish() {
    Restore();
    std::ifstream in(path_, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }

 private:
  void Restore() {
    if (saved_ < 0) return;
    larecomp::online::FlushLog(std::chrono::seconds(1));
    std::fflush(stdout);
#ifdef _WIN32
    _dup2(saved_, _fileno(stdout));
    _close(saved_);
#else
    dup2(saved_, fileno(stdout));
    close(saved_);
#endif
    saved_ = -1;
  }
  std::filesystem::path path_;
  int saved_ = -1;
};
