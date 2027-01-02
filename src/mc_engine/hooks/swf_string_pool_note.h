#pragma once
// The state of the UI movies' text pool, kept for the crash report (swf_string_pool.cpp writes it, the crash reports
// read it). No heap, no locks: it may be read inside a crash handler.

#include <atomic>
#include <cstdint>

#include "../../crash_report_util.h"

namespace larecomp::swf_pool {

class Note {
 public:
  // The pool that gave out a block last, and the most blocks any pool has had in use.
  void Record(uint32_t in_use, uint32_t blocks, uint32_t highest, uint32_t cut) {
    in_use_.store(in_use, std::memory_order_relaxed);
    blocks_.store(blocks, std::memory_order_relaxed);
    if (highest > highest_.load(std::memory_order_relaxed)) highest_.store(highest, std::memory_order_relaxed);
    cut_.store(cut, std::memory_order_relaxed);
  }

  bool Append(crash::Text& text) const {
    const uint32_t blocks = blocks_.load(std::memory_order_relaxed);
    if (!blocks) return false;
    Put(text, "UI text pool: ");
    text.Dec(in_use_.load(std::memory_order_relaxed));
    Put(text, " of ");
    text.Dec(blocks);
    Put(text, " blocks in use (most of any pool ");
    text.Dec(highest_.load(std::memory_order_relaxed));
    Put(text, ", texts cut ");
    text.Dec(cut_.load(std::memory_order_relaxed));
    Put(text, ")");
    return true;
  }

 private:
  template <size_t N>
  static void Put(crash::Text& text, const char (&piece)[N]) { text.Chars(piece, N - 1); }

  std::atomic<uint32_t> in_use_{0}, blocks_{0}, highest_{0}, cut_{0};
};

inline constinit Note latest;
inline constexpr size_t kLineBytes = 192;

}  // namespace larecomp::swf_pool
