// plume::CocoaWindow outlives nothing it queues: blocks it puts on the main queue must not reach it, or the window
// it wraps, after it is destroyed, and the window must stay a valid object for as long as the CocoaWindow or a queued
// block holds it, even when its owner has already let go of it. The window here is a stand-in object with the few
// methods CocoaWindow sends, so the test needs no window server, shows nothing on any display and can count what
// reaches the window and when it is freed. It is built with AddressSanitizer, together with Plume's own
// plume_apple.mm, so a block that reads the freed CocoaWindow or messages a freed window fails every time, not by
// chance. The test sets AddressSanitizer's options itself (see __asan_default_options): on macOS it otherwise
// aborts on an error, and an abort can raise the crash dialog.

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
std::atomic<int> g_deallocs{0};
std::atomic<int> g_deallocsOffMainThread{0};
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
  g_deallocs = 0;
  g_deallocsOffMainThread = 0;
}

}  // namespace

// AddressSanitizer reads this before main. On macOS it aborts on an error unless told otherwise, and an abort can
// raise the "quit unexpectedly" dialog; with abort_on_error=0 a report ends the run with exit code 1.
extern "C" const char* __asan_default_options() {
  return "abort_on_error=0";
}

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
  ++g_deallocs;
  if (![NSThread isMainThread]) ++g_deallocsOffMainThread;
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
  ResetCounts();
  FakeWindow* fake = [[FakeWindow alloc] init];
  plume::CocoaWindow* window = new plume::CocoaWindow((__bridge void*)fake);

  CallFromRenderThread(window, 50);
  delete window;
  [fake release];  // the window's owner lets go too, as SDL closes the window after the swap chain
  Check(g_deallocs == 0, "a queued block keeps the window of a destroyed CocoaWindow alive");
  Check(DrainMainQueue(), "the main queue drains after the window is freed");
  Check(g_deallocs == 1 && g_deallocsOffMainThread == 0,
        "the window is freed once, on the main thread, when the last queued block is gone");
}

// The last owner of the window's state is a CocoaWindow destroyed on another thread: the window is not released
// there, because AppKit objects are deallocated on the main thread. The main queue releases it.
void TestLastOwnerOnAnotherThreadHandsTheReleaseToTheMainQueue() {
  ResetCounts();
  FakeWindow* fake = [[FakeWindow alloc] init];
  plume::CocoaWindow* window = new plume::CocoaWindow((__bridge void*)fake);
  [fake release];  // the window's owner lets go: only the CocoaWindow holds the window now
  Check(g_deallocs == 0, "the CocoaWindow keeps its window alive after the owner lets go");

  std::thread destroyer([&] { delete window; });
  destroyer.join();
  Check(g_deallocs == 0 && g_deallocsOffMainThread == 0,
        "the window is not released on the thread that destroyed the CocoaWindow");
  Check(DrainMainQueue(), "the main queue drains after the CocoaWindow is destroyed on another thread");
  Check(g_deallocs == 1 && g_deallocsOffMainThread == 0, "the main queue released the window, on the main thread");
}

// The window's owner closes and releases it while the CocoaWindow is alive and blocks are queued, as SDL does at exit
// when the renderer (and so the swap chain and its CocoaWindow) is kept. The blocks then reach a closed window that
// the CocoaWindow still holds, which must be a valid object.
void TestQueuedBlocksAfterTheOwnerReleasesTheWindow() {
  FakeWindow* fake = [[FakeWindow alloc] init];
  plume::CocoaWindow* window = new plume::CocoaWindow((__bridge void*)fake);
  ResetCounts();  // what the constructor read does not count

  CallFromRenderThread(window, 50);
  [fake release];  // the owner is done with the window; the CocoaWindow is still alive
  Check(g_deallocs == 0, "the window is not freed while a live CocoaWindow holds it");
  Check(DrainMainQueue(), "the main queue drains after the owner released the window");
  Check(g_contentViewCalls == 1 && g_screenCalls == 1 && g_toggleCalls == 1,
        "the queued blocks reached the window the owner had released");
  Check(g_deallocs == 0, "the window is still held after the blocks ran");

  delete window;  // the last owner, on the main thread: releases the window itself
  Check(g_deallocs == 1 && g_deallocsOffMainThread == 0, "destroying the CocoaWindow released the window once");
}

// The CocoaWindow is destroyed on another thread while the main queue runs its blocks.
void TestDestroyWhileTheMainQueueRuns() {
  for (int round = 0; round < 200; ++round) {
    FakeWindow* fake = [[FakeWindow alloc] init];
    plume::CocoaWindow* window = new plume::CocoaWindow((__bridge void*)fake);
    CallFromRenderThread(window, 20);

    std::thread destroyer([&] {
      delete window;
      [fake release];
    });
    DrainMainQueue();
    destroyer.join();

    // The owner has released its reference while queued blocks may still be running.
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
    TestLastOwnerOnAnotherThreadHandsTheReleaseToTheMainQueue();
    TestQueuedBlocksAfterTheOwnerReleasesTheWindow();
    TestDestroyWhileTheMainQueueRuns();
  }
  if (g_failures != 0) {
    std::printf("%d check(s) failed\n", g_failures);
    return 2;
  }
  std::printf("PASS\n");
  return 0;
}
