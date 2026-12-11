#pragma once
#include <rex/platform/native_window.h>

namespace mcla::gpu {
struct CocoaWindowHandles {
  void* window = nullptr;
  void* layer = nullptr;
  const char* error = nullptr;
};

inline CocoaWindowHandles MapCocoaWindow(const rex::NativeWindow& native) {
  if (native.type != rex::NativeWindow::Type::kCocoa) return {nullptr, nullptr, "the window is not Cocoa"};
  if (!native.window) return {nullptr, nullptr, "the window has no NSWindow"};
  if (!native.layer) return {nullptr, nullptr, "the window has no CAMetalLayer"};
  return {native.window, native.layer, nullptr};
}
}  // namespace mcla::gpu
