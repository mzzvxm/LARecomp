// plume::CocoaWindow outlives nothing it queues: blocks it puts on the main queue must not reach it, or the window
// it wraps, after it is destroyed. The window here is a stand-in object with the few methods CocoaWindow sends, so
// the test needs no window server, shows nothing on any display and can count what reaches the window. It is built
// with AddressSanitizer, together with Plume's own plume_apple.mm, so a block that reads the freed CocoaWindow or
// messages a freed window fails every time, not by chance. Run it with ASAN_OPTIONS=abort_on_error=0: on macOS,
// AddressSanitizer otherwise aborts, and an abort can raise the crash dialog.

// Plume's header first: AppKit's Security headers define a macro named INTEL, which Plume's vendor enum uses.
#include "plume_apple.h"

#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#include <dispatch/dispatch.h>

#include <atomic>
#include <cstdio>
#include <thread>

#if __has_feature(objc_arc)
#error This test releases its objects by hand.
#endif

namespace {

std::atomic<int> g_contentViewCalls{0};
std::atomic<int> g_screenCalls{0};
std::atomic<int> g_toggleCalls{0};
NSRect g_frame = {{10, 20}, {300, 200}};

int g_failures = 0;

void Check(bool ok, const char* what) {
  if (ok) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

void ResetCounts() {
  g_contentViewCalls = 0;
  g_screenCalls = 0;
  g_toggleCalls = 0;
}

}  // namespace

@interface FakeView : NSObject
- (NSRect)frame;
@end

@implementation FakeView
- (NSRect)frame {
  return g_frame;
}
@end

// Answers what CocoaWindow sends to an NSWindow: contentView, screen, backingScaleFactor, toggleFullScreen:.
@interface FakeWindow : NSObject {
  FakeView* view;
}
- (id)contentView;
- (id)screen;
- (CGFloat)backingScaleFactor;
- (void)toggleFullScreen:(id)sender;
@end

@implementation FakeWindow
- (id)init {
  if ((self = [super init])) view = [[FakeView alloc] init];
  return self;
}
- (void)dealloc {
  [view release];
  [super dealloc];
}
- (id)contentView {
  ++g_contentViewCalls;
  return view;
}
- (id)screen {
  ++g_screenCalls;
  return nil;
}
- (CGFloat)backingScaleFactor {
  return 2.0;
}
- (void)toggleFullScreen:(id)sender {
  ++g_toggleCalls;
}
@end

namespace {

#ifdef PLUME_APPLE_RETINA_ENABLED
constexpr int kScale = 2;
#else
constexpr int kScale = 1;
#endif

// Runs the main queue up to a block queued now: it is first in, first out, so every block queued before it has run.
bool DrainMainQueue() {
  __block bool done = false;
  dispatch_async(dispatch_get_main_queue(), ^{ done = true; });
  const CFAbsoluteTime deadline = CFAbsoluteTimeGetCurrent() + 10.0;
  while (!done && CFAbsoluteTimeGetCurrent() < deadline) {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, true);
  }
  return done;
}

// The render thread's calls: each one may queue a block on the main queue, which is not running meanwhile.
void CallFromRenderThread(plume::CocoaWindow* window, int times) {
  std::thread render([&] {
    for (int i = 0; i < times; ++i) {
      plume::CocoaWindowAttributes attributes;
      window->getWindowAttributes(&attributes);
      (void)window->getRefreshRate();
    }
    window->toggleFullscreen();
  });
  render.join();
}

plume::CocoaWindowAttributes AttributesFromRenderThread(plume::CocoaWindow* window) {
  plume::CocoaWindowAttributes attributes = {-1, -1, -1, -1};
  std::thread render([&] { window->getWindowAttributes(&attributes); });
  render.join();
  return attributes;
}

void TestAliveWindowIsUpdatedOnce() {
  FakeWindow* fake = [[FakeWindow alloc] init];
  plume::CocoaWindow* window = new plume::CocoaWindow((__bridge void*)fake);

  g_frame = NSMakeRect(30, 40, 500, 400);
  ResetCounts();
  CallFromRenderThread(window, 1000);
  Check(g_contentViewCalls == 0 && g_screenCalls == 0 && g_toggleCalls == 0,
        "no call from another thread reaches the window before the main queue runs");
  Check(DrainMainQueue(), "the main queue drains");
  Check(g_contentViewCalls == 1, "1000 attribute reads queue one attribute update, not 1000");
  Check(g_screenCalls == 1, "1000 refresh-rate reads queue one refresh-rate update, not 1000");
  Check(g_toggleCalls == 1, "a fullscreen toggle from another thread reaches the live window once");

  const plume::CocoaWindowAttributes attributes = AttributesFromRenderThread(window);
  Check(attributes.x == 30 && attributes.y == 40 && attributes.width == 500 * kScale &&
            attributes.height == 400 * kScale,
        "the queued update reached the cache");

  // A new request after the update ran queues a new update: the flag does not stay set.
  g_frame = NSMakeRect(1, 2, 100, 50);
  ResetCounts();
  CallFromRenderThread(window, 3);
  Check(DrainMainQueue(), "the main queue drains again");
  Check(g_contentViewCalls == 1, "a later request queues a later update");
  const plume::CocoaWindowAttributes later = AttributesFromRenderThread(window);
  Check(later.width == 100 * kScale && later.height == 50 * kScale, "the later update reached the cache");

  delete window;
  [fake release];
  DrainMainQueue();
}

void TestQueuedBlocksAfterDestruction() {
  FakeWindow* fake = [[FakeWindow alloc] init];
  plume::CocoaWindow* window = new plume::CocoaWindow((__bridge void*)fake);

  ResetCounts();
  CallFromRenderThread(window, 50);
  delete window;  // the blocks are still queued
  Check(DrainMainQueue(), "the main queue drains after the window object is destroyed");
  Check(g_contentViewCalls == 0 && g_screenCalls == 0 && g_toggleCalls == 0,
        "no queued block reaches the window after its CocoaWindow is destroyed");
  [fake release];
}

void TestQueuedBlocksAfterWindowIsFreed() {
  FakeWindow* fake = [[FakeWindow alloc] init];
  plume::CocoaWindow* window = new plume::CocoaWindow((__bridge void*)fake);

  CallFromRenderThread(window, 50);
  delete window;
  [fake release];  // the window is gone too, as SDL closes it after the swap chain
  Check(DrainMainQueue(), "the main queue drains after the window is freed");
}

// The CocoaWindow is destroyed on another thread while the main queue runs its blocks.
void TestDestroyWhileTheMainQueueRuns() {
  for (int round = 0; round < 200; ++round) {
    FakeWindow* fake = [[FakeWindow alloc] init];
    plume::CocoaWindow* window = new plume::CocoaWindow((__bridge void*)fake);
    CallFromRenderThread(window, 20);

    std::thread destroyer([&] { delete window; });
    DrainMainQueue();
    destroyer.join();

    // Everything the CocoaWindow queued ran or was dropped: the window can go.
    [fake release];
    DrainMainQueue();
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // keep the failed checks when AddressSanitizer ends the run
  @autoreleasepool {
    TestAliveWindowIsUpdatedOnce();
    TestQueuedBlocksAfterDestruction();
    TestQueuedBlocksAfterWindowIsFreed();
    TestDestroyWhileTheMainQueueRuns();
  }
  if (g_failures != 0) {
    std::printf("%d check(s) failed\n", g_failures);
    return 2;
  }
  std::printf("PASS\n");
  return 0;
}
