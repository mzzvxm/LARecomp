#include "cocoa_window.h"
#include <string_view>

int main() {
  rex::NativeWindow window;
  if (!mcla::gpu::MapCocoaWindow(window).error) return 1;
  window.type = rex::NativeWindow::Type::kCocoa;
  if (!mcla::gpu::MapCocoaWindow(window).error) return 2;
  int native = 1, layer = 2;
  window.window = &native;
  auto missing = mcla::gpu::MapCocoaWindow(window);
  if (!missing.error || std::string_view(missing.error).find("CAMetalLayer") == std::string_view::npos) return 3;
  window.layer = &layer;
  auto mapped = mcla::gpu::MapCocoaWindow(window);
  if (mapped.error || mapped.window != &native || mapped.layer != &layer) return 4;
}
