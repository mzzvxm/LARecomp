#pragma once

#include <cstdint>

namespace larecomp::swf::layout {

// mcUIManager's movie map contains a bucket pointer and a u16 bucket count.
// A node holds a char* key at +0, a u16 key length, a movie** and the next node.
constexpr uint32_t kUiManagerPtr = 0x8286D804;
constexpr uint32_t kMgrMovieMap = 60;
constexpr uint32_t kMgrMovieCount = kMgrMovieMap + 4;
constexpr uint32_t kMovieNodeKeyLength = 4;
constexpr uint32_t kMovieNodeHolder = 8;
constexpr uint32_t kMovieNodeNext = 12;
constexpr uint32_t kMovieContext = 56;  // swfCONTEXT*
constexpr uint32_t kMovieEnabled = 68;  // u8
constexpr uint32_t kCtxRoot = 32;      // root instance

constexpr uint32_t kInstAlpha = 79;  // u8, 255 = opaque, 0 = hidden
constexpr uint32_t kInstDrawn = 177;  // u8, cleared by the timeline
constexpr uint32_t kInstFirstChild = 188;
constexpr uint32_t kInstNext = 192;
constexpr uint32_t kInstName = 196;

}  // namespace larecomp::swf::layout
