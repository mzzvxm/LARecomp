"""Exercise menu selection using the production event and tick functions with fake inputs."""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


def between(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]

class ExtractTest(unittest.TestCase):
    def test_extracts_only_the_selected_body(self):
        self.assertEqual(between('a{first}b{second}', 'a{', '}'), 'a{first')
        with self.assertRaises(ValueError):
            between('a{first}', 'missing', '}')

def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--include', type=Path, required=True)
    parser.add_argument('--compiler', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--msvc', action='store_true')
    args = parser.parse_args(argv)
    source = args.source.read_text(encoding='utf-8')
    photo_source = (args.source.parent.parent / 'hooks' / 'photo_album.cpp').read_text(encoding='utf-8')
    spin_state = between(photo_source, 'bool GarageSpinInFront(', '\n}\n') + '\n}\n'
    keyboard = (args.source.parent.parent / 'keyboard_native.cpp').read_text(encoding='utf-8')
    feed = between(keyboard, 'void Hook_KeyboardFeed() {', '\n}\n')
    overlay = next(line for line in feed.splitlines() if line.strip().startswith('const bool overlay ='))
    camera_feed = between(feed, '    const bool camera_buttons =', '    lat::OnPoll(keys);')
    context = between(source, 'uint64_t MenuGestureContext() {', '\n}\n') + '\n}\n'
    transition_gate = between(source, 'bool GarageTransitionActive() {', '\n}\n') + '\n}\n'
    continue_garage = between(source, 'void ContinueGarageDrag(', '\n}\n') + '\n}\n'
    photo_wheel = between(source, 'void ProcessPhotoWheel(', '\n}\n') + '\n}\n'
    photo_gate = between(source, 'bool PhotoZoomEnabled(', '\n}\n') + '\n}\n'
    capture_focus = between(source, 'bool MenuMouseCaptureFocus(bool focused) {', '\n}\n') + '\n}\n'
    wheel_owns = 'namespace larecomp {\n' + between(source, 'bool MenuMousePhotoWheelOwns(const uint8_t* base) {', '\n}\n') + '\n}\n}\n'
    garage_camera = 'namespace larecomp {\n' + between(source, 'bool MenuMouseGarageCamera() {', '\n}\n') + '\n}\n}\n'
    dragging = 'namespace larecomp {\n' + between(source, 'bool MenuMouseDragging() {', '\n}\n') + '\n}\n}\n'
    photo_output = between(source, 'int MenuMousePhotoZoom(const uint8_t* base) {', '\n}\n') + '\n}\n'
    hint = between(source, 'uint64_t MenuSelectionHint() {', '\n}\n') + '\n}\n'
    button_of = between(source, 'mm::Button ButtonOfEvent(', '\n}\n') + '\n}\n'
    on_input = between(source, 'void OnInput(rex::InputEvent& e) {', '\n}\n') + '\n}\n'
    on_input = on_input.replace('std::lock_guard<std::mutex>', 'std::lock_guard<TrackingMutex>')
    publish = between(source, 'void PublishResolvedMenu(', '\n}\n') + '\n}\n'
    read_menu = source[source.index('void ReadMenu(const uint8_t* b, MenuView& view) {'):]
    publish_line = between(read_menu, '    ReadMenuRaw(b, view);\n', '    if (!view.rows_known').split('\n', 1)[1]
    reader = between(source, 'void ReadMenuRaw(const uint8_t* b, MenuView& view) {', '    larecomp::swf::Movie mv;')
    reader = reader.replace('void ReadMenuRaw(', 'mm::MenuCandidates TestReadMenuRaw(', 1).replace('return;', 'return {};')
    reader += '    return choices;\n}\n'
    tick = between(source, 'void Tick(uint8_t* b) {', '    mm::ButtonGestures::Clicks clicks;')
    tick += '    captured_context = click_context; captured_changed = menu_changed;\n}\n'
    menu_tick = between(source, 'void MenuMouseTick(uint8_t* base) {', '\n}\n') + '\n}\n'
    reset = between(source, 'void ResetWork() {', '\n}\n') + '\n}\n'
    add = between(source, 'void AddMenuInput(', '\n}\n') + '\n}\n'
    take = between(source, 'bool TakeMenuInput(', '\n}\n') + '\n}\n'
    tick_body = source[source.index('void Tick(uint8_t* b) {'):]
    tick_full = between(source, 'void Tick(uint8_t* b) {', '\n}\n') + '\n}\n'
    tick_full = tick_full.replace('void Tick(', 'void RealTick(', 1).replace('std::lock_guard<std::mutex>', 'std::lock_guard<TrackingMutex>')
    direct_clicks = between(tick_body, '    if ((camera_view || !setting)', '    g_wants_pointer.store')
    photo_gate_line = next(line for line in tick_body.splitlines() if 'const bool photo_zoom = PhotoZoomEnabled(' in line)
    photo_owned_line = next(line for line in tick_body.splitlines() if 'g_photo_wheel_owned.store(PhotoZoomEnabled(' in line)
    photo_process_line = next(line for line in tick_body.splitlines() if 'ProcessPhotoWheel(clicks, NowMs(), photo_zoom)' in line)
    ingest_line = next(line for line in tick_body.splitlines() if 'AddMenuInput(s, click_context, clicks);' in line)
    dequeue_line = next(line for line in tick_body.splitlines() if 'TakeMenuInput(s,' in line)
    dispatch_line = next(line for line in tick_body.splitlines() if 'mm::DispatchMenuEvent(' in line)
    wheel_step_line = next(line for line in tick_body.splitlines() if 'mm::DispatchWheelStep(' in line)
    pending_line = next(line for line in tick_body.splitlines() if 's.pending = mm::StartPending(' in line)
    work_line = next(line for line in tick_body.splitlines() if 'const bool work =' in line)
    clear_line = between(tick_body, '    if (!setting || !menu_up || over_overlay || !focused) {\n', '        s.reported_obj = 0;').split('\n', 1)[1]
    resolved_guard = between(tick_body, '    ReadMenu(b, view);\n', '    const mm::HudRect hud =').split('\n', 1)[1]
    harness = r'''
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string_view>
#include "mc_engine/input/menu_mouse_core.h"
#include "mc_engine/input/mouse_look_core.h"
#include "mc_engine/input/kbm_input.h"
namespace mm = larecomp::menumouse;
bool browser_open = false, overlay_open = false, window_focused = true;
namespace larecomp { bool ServerBrowserCapturesInput() { return browser_open; } }
namespace mcla::ui {
bool OverlayWantsKeyboard() { return overlay_open; }
bool OverlayWantsMouse() { return overlay_open; }
bool SettingsOpen() { return false; }
bool PointerHeldByPanel() { return false; }
}
static const char* movie = "PAUSEMOVIE";
namespace mcla::gpu::gbuffer { enum class MenuState { kNone, kPause, kPhoto, kMap }; }
static mcla::gpu::gbuffer::MenuState screen = mcla::gpu::gbuffer::MenuState::kNone;
std::atomic<mcla::gpu::gbuffer::MenuState> g_menu_state{mcla::gpu::gbuffer::MenuState::kNone};
std::atomic<bool> g_screen_menu{false};
std::string g_ui_movie_name;
namespace larecomp::settings { struct BoolSetting { bool value = true; bool Get() { return value; } } mouse_menu_drag, input_test_camera_focus{false}, menu_mouse, menu_mouse_dump{false}, menu_mouse_dump_new{false}; }
static bool menu_up = true;
static bool phone_up = false, map_up = false, snapshot_up = true;
static bool garage_spin = false;
static bool spin_nav = true, spin_modal = false, spin_found = true;
constexpr uint32_t kNavLayerCount = 8, kStateFlags = 16, kStateActive = 0x80;
uint32_t Navigator(const uint8_t*) { return spin_nav ? 100 : 0; }
uint32_t R32(const uint8_t*, uint32_t addr) {
    if (addr == 100 + kNavLayerCount) return spin_modal ? 1 : 0;
    if (addr == 200 + kStateFlags) return garage_spin ? kStateActive : 0;
    return 0;
}
uint32_t FindState(const uint8_t*, uint32_t machine, std::string_view name) {
    return spin_found && machine == 104 && name == "GarageSpinMode" ? 200 : 0;
}
static uint32_t top = 0, list = 300, ui_menu = 400, list_seq = 1, ui_seq = 2;
static uint64_t captured_context = 0;
static bool captured_changed = false;
static bool bound_mouse[3] = {};
static uint64_t injected_mouse = 0;
namespace larecomp::keyboard {
bool GameEntered() { return true; }
bool MenuScreenUp() { return menu_up; }
bool PhoneScreenUp() { return phone_up; }
mcla::gpu::gbuffer::MenuState CurrentMenuState() { return screen; }
void CurrentMovieName(char* out, size_t n) { std::snprintf(out, n, "%s", movie); }
bool MouseMenuBound(int id) { return bound_mouse[id]; }
void PressCameraMouseBinding(int id) { injected_mouse |= uint64_t(1) << id; }
}
namespace larecomp::triggers { bool IsDriving() { return false; } }
bool MapMouseWantsPointer() { return map_up; }
bool PhotoSnapShotInFront(const uint8_t*) { return snapshot_up; }
uint32_t PauseMenuTopOurList() { return top; }
uint32_t PauseMenuLastList() { return list; }
uint32_t PauseMenuLastUiMenu() { return ui_menu; }
uint32_t PauseMenuLastListSeq() { return list_seq; }
uint32_t PauseMenuLastUiMenuSeq() { return ui_seq; }
mm::MenuSelector g_menu_selector;
std::atomic<uint64_t> g_resolved_menu{0};
std::atomic<uint64_t> g_move_seq{0}, g_press_seq{0};
std::atomic<uint64_t> g_pos{0}, g_motion_pos{0};
std::atomic<bool> g_holding{false}, g_wants_pointer{false}, g_dragging{false};
struct TrackingMutex {
    std::mutex mutex;
    int acquisitions = 0;
    void lock() { mutex.lock(); ++acquisitions; }
    void unlock() { mutex.unlock(); }
};
TrackingMutex g_places_mutex, g_gesture_mutex;
mm::ClickPlaces g_places;
mm::ButtonGestures g_gestures;
mm::PhotoWheelZoom g_photo_wheel;
std::atomic<int> g_photo_zoom{0};
std::atomic<bool> g_photo_wheel_owned{false};
std::atomic<bool> g_photo_context{false};
std::atomic<bool> g_garage_camera{false};
std::atomic<uint64_t> g_garage_menu_context{0};
std::atomic<uint64_t> g_garage_seen_ms{0};
unsigned g_garage_gap_ticks = 0;
uint64_t Pack(int32_t x, int32_t y) { return (uint64_t(uint32_t(x)) << 32) | uint32_t(y); }
uint64_t NowMs() { return 1; }
using mm::kScrollPerDetent;
enum class Kind { None, List, UiMenu };
struct MenuView { char movie[48]{}; Kind kind = Kind::None; uint32_t obj = 0; Kind candidate_kind = Kind::None; bool rows_known = false; int selected = -1, count = 0; mm::Layout layout; };
struct Dummy { void Step() {} void Reset() {} void Leave() {} bool Ready() { return false; } void Pressed(int) {} bool Stalled() { return false; } };
struct State {
    int tick = 0, walk_target = -1;
    Dummy pacer, walk, garage;
    mm::PendingClick pending;
    mm::ClickPositionQueue click_positions;
    mm::WheelAccum wheel{kScrollPerDetent, mm::kMenuWheelCap};
    int queued = 0;
    uint64_t input_context = 0;
    uint64_t menu_hint = 0;
    bool dump_armed = true;
    uint64_t last_press_seq = 0, last_move_seq = 0;
    uint32_t gave_up_obj = 0;
    uint32_t reported_obj = 0, walk_obj = 0; int reported_kind = -1, reported_state = -1, reports_of_obj = 0, dumps = 0; char reported_movie[48]{};
} g_state;
void Note(MenuView&, const char*, ...) {}
namespace rex {
enum class MouseButton { kLeft, kRight, kX1, kOther };
struct InputEvent {
    enum class Type { kMotion, kButtonDown, kButtonUp, kFocusLost, kWheel } type;
    float x = 0, y = 0, scroll_y = 0;
    MouseButton button = MouseButton::kOther;
};
struct PointerState { uint32_t window_width = 1280, window_height = 720; };
namespace ui { struct IUISystem { bool HasWindow() { return true; } bool IsFocused() { return window_focused; } }; }
namespace hid { struct IInputSystem { PointerState GetPointer() { return {}; } }; }
}
namespace larecomp::sdk {
rex::ui::IUISystem* UI() { static rex::ui::IUISystem s; return &s; }
rex::hid::IInputSystem* Input() { static rex::hid::IInputSystem s; return &s; }
}
namespace larecomp::input {
enum class InputDevice { KeyboardMouse, Pad };
InputDevice device = InputDevice::KeyboardMouse;
InputDevice ActiveInput() { return device; }
}
void EnsureListener(rex::ui::IUISystem&) {}
mm::Act last_action = mm::Act::None;
void Queue(mm::Act act) { last_action = act; ++g_state.queued; }
'''
    tick_seams = '\nvoid TestIngest(uint64_t click_context, const mm::ButtonGestures::Clicks& clicks) { auto& s = g_state;\n' + ingest_line + '''
}
bool TestTake(uint64_t click_context, mm::ButtonGestures::Event* output) {
    auto& s = g_state; mm::ButtonGestures::Event click_event{};
''' + dequeue_line + '''
        *output = click_event; return true;
    }
    return false;
}
bool TestWork(bool menu_changed = false) {
    auto& s = g_state; bool moved = false, dump = false, dump_new = false; int left_clicks = 0;
''' + work_line + '''
    return work;
}
void TestMenuGone() { auto& s = g_state;
''' + clear_line + '\n}\n'
    dispatch_seam = '\nbool TestDispatch(uint64_t click_context, mm::ButtonGestures::Event* output, bool right_bound = false) {\n    auto& s = g_state; mm::ButtonGestures::Event click_event{};\n' + dequeue_line + '\n' + dispatch_line + '''
        *output = click_event; return true;
    }
    return false;
}
void TestWheelStep() { auto& s = g_state;
''' + wheel_step_line + '\n}\n' + '\nvoid TestStartPending(const mm::ClickPlan& plan, uint64_t click_context) { auto& s = g_state;\n' + pending_line + '\n}\n'
    publish_seam = '\nvoid TestResolvedRead(MenuView& view) {\n' + publish_line + '\n}\n'
    guard_seam = '\nbool guard_passed = false;\nvoid TestResolvedGuard(uint64_t click_context) {\n' + resolved_guard + '    guard_passed = true;\n}\n'
    feed_test = '\nint FeedAxis() {\n' + overlay + '''
    larecomp::mouselook::SteerGate gate;
    return gate.Advance(1, .1f, {}, true, false, overlay).axis;
}
'''
    photo_tick = '''
void TestPhotoTick(uint8_t* b, mm::ButtonGestures::Clicks& clicks, bool focused, bool over_overlay, bool kbm_active) {
    struct UI { bool focused; bool IsFocused() const { return focused; } } value{focused};
    auto* ui = &value;
''' + photo_gate_line + '\n' + photo_owned_line + '\n' + photo_process_line + '\n}\n'
    camera_feed_test = '\nlarecomp::kbm::KeySnapshot TestCameraFeed(larecomp::kbm::KeySnapshot keys, uint64_t camera_clicks = 0) {\n    uint8_t dummy = 0; uint8_t* b = &dummy; bool overlay = false;\n' + camera_feed + '    return keys;\n}\n'
    direct_test = '\nvoid TestDirectClicks(mm::ButtonGestures::Clicks& clicks, bool camera_view, bool setting, bool menu_up) {\n    bool focused = true, over_overlay = false;\n' + direct_clicks + '\n}\n'
    full_tick_stubs = r'''
void Unpack(uint64_t p, int32_t* x, int32_t* y) { *x = int32_t(p >> 32); *y = int32_t(p); }
void ReadMenu(const uint8_t*, MenuView& view) { std::snprintf(view.movie, sizeof(view.movie), "%s", movie); }
mm::HudRect HudNow(uint32_t, uint32_t) { return {}; }
bool ReportMenu(const MenuView&, const mm::HudRect&) { return false; }
void DumpMenu(const uint8_t*, const MenuView&) {}
bool IsValueRow(const uint8_t*, uint32_t, int, int) { return false; }
bool SelectListRow(const uint8_t*, uint32_t, int) { return false; }
void PlayScrollSound(const uint8_t*, bool) {}
void DrainQueue() {}
#define MM_LOG(...) ((void)0)
'''
    checks = r'''
int main() {
    int failed = 0;
    auto check = [&](bool ok, const char* name) { if (!ok) { std::printf("FAIL %s\n", name); ++failed; } };
    movie = ""; menu_up = false; screen = mcla::gpu::gbuffer::MenuState::kPhoto;
    uint8_t dummy = 0;
    check(PhotoZoomEnabled(&dummy, true, false, true), "photo wheel is enabled at the camera");
    screen = mcla::gpu::gbuffer::MenuState::kPause;
    check(PhotoZoomEnabled(&dummy, true, false, true), "photo wheel follows snapshot when the photo byte remains zero");
    screen = mcla::gpu::gbuffer::MenuState::kPhoto;
    check(!PhotoZoomEnabled(&dummy, false, false, true), "photo wheel requires focus");
    check(!PhotoZoomEnabled(&dummy, true, true, true), "photo wheel stops for an overlay");
    check(!PhotoZoomEnabled(&dummy, true, false, false), "photo wheel stops when a pad owns input");
    snapshot_up = false; check(!PhotoZoomEnabled(&dummy, true, false, true), "photo dialogs keep the wheel"); snapshot_up = true;
    phone_up = true; check(!PhotoZoomEnabled(&dummy, true, false, true), "phone keeps the wheel"); phone_up = false;
    map_up = true; check(!PhotoZoomEnabled(&dummy, true, false, true), "map keeps the wheel"); map_up = false;
    mm::ButtonGestures::Clicks wheel_events;
    wheel_events.events.push_back({mm::Button::Wheel, 0, 0, 120});
    ProcessPhotoWheel(wheel_events, 1000, true);
    check(g_photo_zoom == 1 && wheel_events.events.empty(), "photo wheel publishes zoom and does not scroll");
    check(MenuMousePhotoZoom(&dummy) == 1, "photo zoom reaches the pad path");
    check(MenuMousePhotoZoom(nullptr) == 0, "photo zoom requires guest memory");
    screen = mcla::gpu::gbuffer::MenuState::kPause;
    check(MenuMousePhotoZoom(&dummy) == 1, "photo output follows snapshot when the photo byte remains zero");
    screen = mcla::gpu::gbuffer::MenuState::kPhoto;
    window_focused = false; check(MenuMousePhotoZoom(&dummy) == 0, "focus loss cancels output immediately"); window_focused = true;
    window_focused = false; larecomp::settings::input_test_camera_focus.value = true;
    check(MenuMousePhotoZoom(&dummy) == 0, "capture focus does not apply on the road");
    g_photo_context = true;
    check(MenuMousePhotoZoom(&dummy) == 1, "capture focus lets a photo wheel reach the pad");
    phone_up = true; check(!MenuMouseCaptureFocus(false), "capture focus excludes phone over photo"); phone_up = false;
    map_up = true; check(!MenuMouseCaptureFocus(false), "capture focus excludes map over photo"); map_up = false;
    g_photo_context = false; menu_up = true; movie = "PAUSEMOVIE";
    check(!MenuMouseCaptureFocus(false), "capture focus excludes the pause menu");
    movie = "GARAGEMOVIE";
    check(MenuMouseCaptureFocus(false), "capture focus applies in the garage");
    phone_up = true; check(!MenuMouseCaptureFocus(false), "capture focus excludes phone"); phone_up = false;
    map_up = true; check(!MenuMouseCaptureFocus(false), "capture focus excludes map"); map_up = false;
    larecomp::settings::input_test_camera_focus.value = false;
    check(!MenuMouseCaptureFocus(false), "capture focus defaults off");
    movie = ""; menu_up = false; window_focused = true;
    overlay_open = true; check(MenuMousePhotoZoom(&dummy) == 0, "overlay cancels output immediately"); overlay_open = false;
    snapshot_up = false; check(MenuMousePhotoZoom(&dummy) == 0, "photo dialog cancels output immediately"); snapshot_up = true;
    ProcessPhotoWheel(wheel_events, 1001, false);
    check(g_photo_zoom == 0, "photo zoom stops on focus or context loss");
    wheel_events.events.push_back({mm::Button::Wheel, 0, 0, -120});
    TestPhotoTick(&dummy, wheel_events, true, false, true);
    check(g_photo_zoom == -1 && wheel_events.events.empty(), "tick routes photo wheel to zoom");
    TestPhotoTick(&dummy, wheel_events, false, false, true);
    check(g_photo_zoom == 0, "tick cancels photo zoom on focus loss");
    TestPhotoTick(&dummy, wheel_events, true, false, false);
    check(g_photo_wheel_owned && g_photo_zoom == 0, "first wheel after pad ownership is reserved for the camera");
    TestPhotoTick(&dummy, wheel_events, false, false, false);
    check(!g_photo_wheel_owned, "wheel binding is released on focus loss");
    MenuMouseTick(&dummy);
    auto photo_context = MenuGestureContext();
    check(photo_context != 0, "photo camera accepts a drag without a menu movie");
    g_gestures.Down(mm::Button::Left, 100, 100, photo_context);
    g_gestures.Move(110, 100, photo_context);
    check(g_gestures.Dragging(), "photo drag crosses the gesture threshold");
    check(g_gestures.Up(mm::Button::Left, photo_context) == mm::GestureEnd::Drag &&
          g_gestures.Consume(photo_context).events.empty(), "photo drag does not click");
    screen = mcla::gpu::gbuffer::MenuState::kPause;
    check(MenuGestureContext() != 0, "snapshot camera retains drag context when the photo byte is zero");
    screen = mcla::gpu::gbuffer::MenuState::kNone;
    snapshot_up = false; MenuMouseTick(&dummy);
    check(MenuGestureContext() == 0, "road does not retain photo gesture context");
    snapshot_up = false;
    check(!PhotoZoomEnabled(&dummy, true, false, true), "road does not zoom the photo camera");
    garage_spin = false;
    movie = "GARAGEMOVIE"; menu_up = true;
    MenuMouseTick(&dummy);
    check(!g_garage_camera, "garage menus retain the menu wheel");
    auto menu_context = MenuGestureContext();
    g_gestures.Down(mm::Button::Left, 10, 10, menu_context);
    g_gestures.Move(20, 10, menu_context);
    g_dragging.store(true);
    movie = ""; menu_up = false;
    MenuMouseTick(&dummy);
    larecomp::settings::input_test_camera_focus.value = true;
    check(MenuGestureContext() != 0 && MenuMouseCaptureFocus(false), "capture focus stays active across the first garage transition update");
    check(!larecomp::MenuMouseGarageCamera(), "a transition without a spin state does not claim the road camera");
    check(larecomp::MenuMouseDragging(), "first transition update keeps the active drag");
    rex::InputEvent gap{rex::InputEvent::Type::kMotion}; gap.x = 25; gap.y = 10;
    OnInput(gap);
    check(g_gestures.Dragging(), "garage drag survives the frame between movie and spin state");
    MenuMouseTick(&dummy);
    check(MenuGestureContext() != 0 && larecomp::MenuMouseDragging() && MenuMouseCaptureFocus(false), "second transition update keeps drag and capture focus");
    larecomp::settings::input_test_camera_focus.value = false;
    garage_spin = true;
    check(GarageSpinInFront(&dummy), "active spin state identifies the garage car view");
    spin_modal = true; check(!GarageSpinInFront(&dummy), "a modal covers the garage camera"); spin_modal = false;
    spin_nav = false; check(!GarageSpinInFront(&dummy), "missing navigator has no garage camera"); spin_nav = true;
    spin_found = false; check(!GarageSpinInFront(&dummy), "missing spin state has no garage camera"); spin_found = true;
    MenuMouseTick(&dummy);
    check(g_garage_camera, "garage car view is published from the game state");
    rex::InputEvent transition{rex::InputEvent::Type::kMotion}; transition.x = 30; transition.y = 10;
    OnInput(transition);
    check(g_gestures.Dragging(), "the garage drag survives the car view transition");
    transition.type = rex::InputEvent::Type::kButtonUp; transition.button = rex::MouseButton::kLeft;
    OnInput(transition);
    check(g_gestures.Consume(MenuGestureContext()).events.empty(), "the carried drag does not click");
    movie = "GARAGEMOVIE"; menu_up = true; garage_spin = false; MenuMouseTick(&dummy);
    auto road_origin = MenuGestureContext();
    g_gestures.Down(mm::Button::Left, 10, 10, road_origin);
    g_gestures.Move(20, 10, road_origin); g_dragging = true;
    movie = ""; menu_up = false; MenuMouseTick(&dummy);
    check(!larecomp::MenuMouseGarageCamera() && larecomp::MenuMouseDragging(), "garage exit parks the gesture without claiming the road camera");
    MenuMouseTick(&dummy);
    check(MenuGestureContext() != 0, "garage bridge allows a second gap update");
    MenuMouseTick(&dummy);
    check(MenuGestureContext() == 0, "garage bridge expires if spin does not follow");
    g_gestures.Cancel(); g_dragging = false;
    garage_spin = true; MenuMouseTick(&dummy);
    check(MenuGestureContext() != 0, "garage car view retains a drag context without a movie");
    check(PhotoZoomEnabled(&dummy, true, false, true), "garage car view routes wheel to camera zoom");
    wheel_events.events.push_back({mm::Button::Wheel, 0, 0, 120});
    ProcessPhotoWheel(wheel_events, 1100, true);
    check(MenuMousePhotoZoom(&dummy) != 0, "garage car view sends trigger zoom to the pad");
    larecomp::settings::input_test_camera_focus.value = true;
    check(MenuMouseCaptureFocus(false), "garage car view is available to an unfocused capture");
    larecomp::settings::input_test_camera_focus.value = false;
    larecomp::kbm::KeyLatch buttons; buttons.Down(1, false); buttons.Down(2, false);
    buttons.Pulse(larecomp::kbm::kKeyWheelUp);
    auto physical = buttons.Poll();
    check(!TestCameraFeed(physical).Test(1) && !TestCameraFeed(physical).Test(2), "garage car view reserves camera buttons");
    check(!TestCameraFeed(physical).Test(larecomp::kbm::kKeyWheelUp), "camera zoom consumes wheel bindings");
    garage_spin = false;
    MenuMouseTick(&dummy);
    check(!g_garage_camera, "leaving the garage clears the car view");
    snapshot_up = false;
    check(!TestCameraFeed(physical).Test(1) && !TestCameraFeed(physical).Test(2), "held camera buttons remain suppressed on the road");
    buttons.Up(1); buttons.Up(2); TestCameraFeed(buttons.Poll());
    buttons.Down(1, false); buttons.Down(2, false); physical = buttons.Poll();
    check(TestCameraFeed(physical).Test(1) && TestCameraFeed(physical).Test(2), "new road presses keep mouse bindings");
    g_menu_state = mcla::gpu::gbuffer::MenuState::kPhoto;
    snapshot_up = false;
    check(TestCameraFeed(physical).Test(1) && TestCameraFeed(physical).Test(2), "photo modal keeps remapped buttons when clicks are not delivered by the camera");
    snapshot_up = true;
    check(!TestCameraFeed(physical).Test(1) && !TestCameraFeed(physical).Test(2), "photo drag does not fire remapped buttons");
    g_photo_context = true; movie = ""; menu_up = false;
    const auto photo_click_context = MenuGestureContext();
    rex::InputEvent photo_button{rex::InputEvent::Type::kButtonDown};
    photo_button.button = rex::MouseButton::kRight; photo_button.x = 10; photo_button.y = 10;
    OnInput(photo_button); photo_button.type = rex::InputEvent::Type::kButtonUp; OnInput(photo_button);
    auto photo_click = g_gestures.Consume(photo_click_context);
    bound_mouse[2] = true; injected_mouse = 0;
    TestDirectClicks(photo_click, true, true, false);
    check(injected_mouse == (uint64_t(1) << 2) && photo_click.events.empty(), "photo click delivers its binding instead of Back");
    check(TestCameraFeed({}, injected_mouse).Test(2), "released photo click reaches the game key table");
    bound_mouse[2] = false;
    for (const char* camera : {"photo", "garage"}) {
        (void)camera;
        mm::ButtonGestures::Clicks plain;
        plain.left = 1; plain.right = 1;
        plain.left_positions.push_back({12, 13});
        plain.events.push_back({mm::Button::Left, 12, 13, 0});
        plain.events.push_back({mm::Button::Right, 14, 15, 0});
        injected_mouse = 0;
        TestDirectClicks(plain, true, true, true);
        check(!injected_mouse && plain.events.size() == 2 && plain.left == 1 && plain.right == 1 &&
              plain.left_positions.size() == 1, "unbound camera clicks reach normal menu dispatch");
    }
    photo_button.type = rex::InputEvent::Type::kButtonDown; OnInput(photo_button);
    rex::InputEvent photo_motion{rex::InputEvent::Type::kMotion}; photo_motion.x = 20; photo_motion.y = 10;
    OnInput(photo_motion); photo_button.type = rex::InputEvent::Type::kButtonUp; OnInput(photo_button);
    auto photo_drag = g_gestures.Consume(photo_click_context); injected_mouse = 0;
    TestDirectClicks(photo_drag, true, true, false);
    check(injected_mouse == 0, "a photo drag never sends the bound click");
    bound_mouse[2] = false;
    snapshot_up = true; g_menu_state = mcla::gpu::gbuffer::MenuState::kPause;
    g_screen_menu = true; g_ui_movie_name = "PHOTOALBUMMOVIE";
    check(!TestCameraFeed(physical).Test(1) && !TestCameraFeed(physical).Test(2), "active snapshot reserves mouse buttons when the photo byte is zero");
    snapshot_up = false;
    g_menu_state = mcla::gpu::gbuffer::MenuState::kNone; g_screen_menu = true; g_ui_movie_name = "GARAGEMOVIE";
    check(!TestCameraFeed(physical).Test(1) && !TestCameraFeed(physical).Test(2), "garage drag does not fire remapped buttons");
    larecomp::settings::mouse_menu_drag.value = false;
    check(!TestCameraFeed(physical).Test(1), "turning off drag does not resurrect a held camera press");
    buttons.Up(1); buttons.Up(2); TestCameraFeed(buttons.Poll());
    buttons.Down(1, false); physical = buttons.Poll();
    check(TestCameraFeed(physical).Test(1), "a new press with drag disabled keeps its binding");
    larecomp::settings::mouse_menu_drag.value = true; g_screen_menu = false; g_ui_movie_name.clear();
    movie = "PAUSEMOVIE"; menu_up = true;
    MenuView view;
    top = 101; view.kind = Kind::List; view.obj = 101; TestResolvedRead(view); Tick(nullptr);
    auto first = TestReadMenuRaw(nullptr, view);
    uint64_t first_context = captured_context;
    check(first.count == 1 && first.items[0].object == 101, "first form read");
    top = 102; view.obj = 102; TestResolvedRead(view); Tick(nullptr);
    auto second = TestReadMenuRaw(nullptr, view);
    check(second.count == 1 && second.items[0].object == 102, "second form read");
    check(first_context != captured_context, "form context changes");
    movie = "GARAGEMOVIE"; g_state.gave_up_obj = 400; view.obj = 300; TestResolvedRead(view); Tick(nullptr);
    auto garage = TestReadMenuRaw(nullptr, view);
    check(garage.count == 1 && garage.items[0].object == 300 && garage.items[0].list, "gave-up UI excluded");
    g_state.gave_up_obj = 0; list_seq = 1; ui_seq = 2; Tick(nullptr);
    check(TestReadMenuRaw(nullptr, view).items[0].object == 400, "unreadable first candidate considered first");
    const uint64_t fallback_context = MenuGestureContext();
    const uint64_t hint_before = MenuSelectionHint();
    ui_menu = 401; Tick(nullptr);
    check(MenuGestureContext() == fallback_context, "unreadable first candidate does not own context");
    check(MenuSelectionHint() != hint_before, "changed candidates wake reader");
    const uint64_t second_before = MenuSelectionHint();
    list = 301; check(MenuSelectionHint() != second_before, "second candidate changes wake reader"); list = 300;
    list = 777; ui_menu = 0; const uint64_t list_hint = MenuSelectionHint();
    list = 0; ui_menu = 777; check(MenuSelectionHint() != list_hint, "candidate kind changes wake reader");
    list = 300; ui_menu = 401;
    view.kind = Kind::List; view.obj = 301; TestResolvedRead(view);
    check(MenuGestureContext() != fallback_context, "resolved fallback form owns context");
    view.kind = Kind::None; view.obj = 301; view.candidate_kind = Kind::List; TestResolvedRead(view);
    const uint64_t unresolved_list = MenuGestureContext();
    view.obj = 302; TestResolvedRead(view);
    check(MenuGestureContext() != unresolved_list, "unresolved candidate object owns context");
    view.obj = 301; view.candidate_kind = Kind::UiMenu; TestResolvedRead(view);
    check(MenuGestureContext() != unresolved_list, "unresolved candidate kind owns context");
    view.candidate_kind = Kind::List; view.kind = Kind::List; TestResolvedRead(view);
    check(MenuGestureContext() != unresolved_list, "resolved and unresolved identities differ");
    view = {}; TestReadMenuRaw(nullptr, view);
    check(view.obj == 401 && view.candidate_kind == Kind::UiMenu, "reader preserves the first unresolved candidate");
    g_state.pending.active = true; g_state.pending.context = fallback_context;
    TestResolvedGuard(fallback_context);
    check(!guard_passed && !g_state.pending.active, "resolved change cancels stale work");
    movie = "PAUSEMOVIE"; top = 0; Tick(nullptr);
    check(TestReadMenuRaw(nullptr, view).items[0].object == 300, "game form fallback");
    check(FeedAxis() != 0, "feed steers with no overlay");
    browser_open = true; check(FeedAxis() == 0, "browser gates feed steering");
    browser_open = false; overlay_open = true; check(FeedAxis() == 0, "overlay gates feed steering");
    ResetWork();
    mm::ButtonGestures gestures;
    gestures.Down(mm::Button::Left, 10, 20, 12); gestures.Up(mm::Button::Left, 12);
    gestures.Back(12);
    gestures.Down(mm::Button::Left, 70, 80, 12); gestures.Up(mm::Button::Left, 12);
    gestures.Scroll(12, 120);
    TestIngest(12, gestures.Consume(12));
    check(TestWork(), "queued input wakes tick");
    mm::ButtonGestures::Event event{};
    check(TestTake(12, &event) && event.button == mm::Button::Left && event.x == 10, "first click enters tick");
    g_state.pending.active = true; g_state.pending.context = 12;
    check(!TestTake(12, &event), "pending click blocks back");
    g_state.pending.active = false;
    check(TestTake(12, &event) && event.button == mm::Button::Back, "back follows first click");
    g_state.queued = 1;
    check(!TestTake(12, &event), "queued action blocks second click");
    g_state.queued = 0;
    check(TestTake(12, &event) && event.button == mm::Button::Left && event.x == 70, "second click keeps position");
    check(TestTake(12, &event) && event.button == mm::Button::Wheel, "wheel follows second click");
    gestures.Down(mm::Button::Left, 3, 4, 12); gestures.Up(mm::Button::Left, 12);
    TestIngest(12, gestures.Consume(12));
    g_state.pending.active = true; g_state.pending.context = 12;
    TestIngest(13, {});
    check(!g_state.pending.active && !g_state.click_positions.Pending(), "menu change cancels pending and queued clicks");
    gestures.Down(mm::Button::Left, 3, 4, 13); gestures.Up(mm::Button::Left, 13);
    TestIngest(13, gestures.Consume(13));
    TestMenuGone();
    check(!g_state.click_positions.Pending() && !TestWork(), "leaving menu resets queued clicks");

    ResetWork(); g_gestures.Cancel(); movie = "PAUSEMOVIE"; top = 101;
    view.kind = Kind::List; view.obj = 101; TestResolvedRead(view);
    g_state.menu_hint = 0; Tick(nullptr);
    check(captured_changed && TestWork(captured_changed), "idle menu change wakes tick");
    Tick(nullptr); check(!captured_changed, "stable menu does not wake reader");
    top = 102; Tick(nullptr); check(captured_changed && TestWork(captured_changed), "new pause form wakes idle reader");
    const uint64_t ctx = captured_context;
    rex::InputEvent input{};
    input.type = rex::InputEvent::Type::kButtonDown; input.button = rex::MouseButton::kX1; OnInput(input);
    input.button = rex::MouseButton::kRight; OnInput(input);
    input.type = rex::InputEvent::Type::kButtonUp; OnInput(input);
    input.type = rex::InputEvent::Type::kWheel; input.scroll_y = 1;
    const int locks_before_wheel = g_gesture_mutex.acquisitions; OnInput(input);
    check(g_gesture_mutex.acquisitions == locks_before_wheel + 1, "wheel recorder holds gesture mutex");
    TestIngest(ctx, g_gestures.Consume(ctx));
    last_action = mm::Act::None; TestDispatch(ctx, &event);
    check(last_action == mm::Act::Back, "recorded back dispatches Back");
    g_state.queued = 0; last_action = mm::Act::None; TestDispatch(ctx, &event);
    check(last_action == mm::Act::Back, "recorded right click dispatches Back");
    g_state.queued = 0; TestDispatch(ctx, &event);
    check(g_state.wheel.Pending() == 120, "recorded wheel adds scaled positive units");
    last_action = mm::Act::None; TestWheelStep();
    check(last_action == mm::Act::Up, "positive wheel queues Up");
    g_state.queued = 0; input.scroll_y = -1; OnInput(input); TestIngest(ctx, g_gestures.Consume(ctx));
    TestDispatch(ctx, &event); last_action = mm::Act::None; TestWheelStep();
    check(last_action == mm::Act::Down, "negative wheel queues Down");

    ResetWork(); TestIngest(ctx, {});
    mm::ClickPlan pending_plan; pending_plan.row = 5; pending_plan.act = mm::Act::Accept;
    TestStartPending(pending_plan, ctx); TestIngest(ctx, {});
    check(g_state.pending.active && g_state.pending.context == ctx, "new pending click survives same-context tick");
    g_state.wheel.Add(120); last_action = mm::Act::None; TestWheelStep();
    check(last_action == mm::Act::None && g_state.wheel.Pending() == 120, "pending click blocks wheel step");
    g_state.pending.active = false; g_state.queued = 1;
    TestWheelStep();
    check(last_action == mm::Act::None && g_state.wheel.Pending() == 120, "queued action blocks wheel step");
    g_state.pending.active = true;
    g_state.queued = 1; g_state.walk_target = 7;
    TestIngest(ctx, {});
    check(g_state.pending.active && g_state.queued == 1 && g_state.wheel.Pending() == 120 && g_state.walk_target == 7,
          "same context preserves click and other work");
    TestIngest(ctx + 1, {});
    check(!g_state.pending.active && !g_state.queued && !g_state.wheel.Pending() && g_state.walk_target < 0,
          "context change clears all pending work");
    g_state.queued = 1; g_state.wheel.Add(120); g_state.walk_target = 7;
    TestIngest(ctx + 2, {});
    check(!g_state.queued && !g_state.wheel.Pending() && g_state.walk_target < 0,
          "context change clears work without a pending click");
    TestStartPending(pending_plan, ctx + 3); TestIngest(ctx + 2, {});
    check(!g_state.pending.active, "pending click with stale context is cleared");
    g_gestures.Down(mm::Button::Left, 4, 5, ctx + 2); g_gestures.Up(mm::Button::Left, ctx + 2);
    TestIngest(ctx + 2, g_gestures.Consume(ctx + 2));
    g_state.wheel.Add(120); check(!TestTake(ctx + 2, &event), "waiting wheel step blocks later events");
    ResetWork(); g_gestures.Cancel();
    input.type = rex::InputEvent::Type::kWheel; input.scroll_y = 1;
    for (int i = 0; i < 30; ++i) OnInput(input);
    TestIngest(ctx, g_gestures.Consume(ctx)); TestDispatch(ctx, &event);
    check(g_state.wheel.Pending() == 720 && !g_state.click_positions.Pending(), "wheel burst is capped in one dispatch");
    ResetWork();
    input.scroll_y = 0.125f;
    for (int i = 0; i < 240; ++i) OnInput(input);
    TestIngest(ctx, g_gestures.Consume(ctx)); TestDispatch(ctx, &event);
    check(g_state.wheel.Pending() == 720 && !g_state.click_positions.Pending(), "smooth burst reaches cap in one dispatch");

    ResetWork(); g_gestures.Cancel(); movie = "PAUSEMOVIE"; menu_up = true;
    snapshot_up = true; g_photo_context = true; g_garage_camera = false; window_focused = true; overlay_open = false;
    const auto photo_tick_context = MenuGestureContext();
    g_gestures.Scroll(photo_tick_context, 120);
    last_action = mm::Act::None; RealTick(&dummy);
    check(g_photo_zoom == 1 && g_state.wheel.Pending() == 0 && last_action == mm::Act::None,
          "real tick consumes photo wheel before menu input");

    for (const auto button : {mm::Button::Left, mm::Button::Right}) {
        ResetWork(); g_gestures.Cancel(); bound_mouse[1] = bound_mouse[2] = false;
        const auto context = MenuGestureContext();
        g_gestures.Down(button, 4, 5, context); g_gestures.Up(button, context);
        last_action = mm::Act::None; RealTick(&dummy);
        check(last_action == (button == mm::Button::Left ? mm::Act::Accept : mm::Act::Back),
              "real photo tick dispatches an unbound click");
    }

    ResetWork(); g_gestures.Cancel(); snapshot_up = false; g_photo_context = false;
    movie = "GARAGEMOVIE"; menu_up = true; bound_mouse[1] = true; bound_mouse[2] = true;
    auto garage_tick_context = MenuGestureContext();
    g_gestures.Down(mm::Button::Right, 4, 5, garage_tick_context);
    g_gestures.Up(mm::Button::Right, garage_tick_context);
    last_action = mm::Act::None; RealTick(&dummy);
    check(last_action == mm::Act::BoundRight, "real garage tick dispatches bound right click");
    ResetWork(); g_gestures.Cancel(); garage_tick_context = MenuGestureContext();
    g_gestures.Down(mm::Button::Left, 4, 5, garage_tick_context);
    g_gestures.Up(mm::Button::Left, garage_tick_context);
    last_action = mm::Act::None; RealTick(&dummy);
    check(last_action == mm::Act::BoundLeft, "real garage tick plans bound left click");
    std::printf("menu_mouse_wiring_test: %d failed\n", failed);
    return failed ? 1 : 0;
}
'''
    args.out.mkdir(parents=True, exist_ok=True)
    test = args.out / 'menu_mouse_wiring.cpp'
    exe = args.out / 'menu_mouse_wiring.exe'
    test.write_text(harness + spin_state + photo_wheel + photo_gate + transition_gate + garage_camera + dragging + capture_focus + wheel_owns + photo_output + context + continue_garage + hint + button_of + on_input + publish + publish_seam + reader + reset + guard_seam + add + take + tick + menu_tick + tick_seams + dispatch_seam + feed_test + photo_tick + camera_feed_test + direct_test + full_tick_stubs + tick_full + checks, encoding='utf-8', newline='\n')
    if args.compiler.name.lower() in ('cl.exe', 'clang-cl.exe'):
        command = [str(args.compiler), '/nologo', '/std:c++20', '/EHsc', '/I' + str(args.include), str(test), '/Fe:' + str(exe)]
    else:
        command = [str(args.compiler), '-std=c++20', '-O0', *(['-static'] if os.name == 'nt' and not args.msvc else []), '-I', str(args.include), str(test), '-o', str(exe)]
    subprocess.run(command, check=True)
    return subprocess.run([str(exe)], check=False).returncode
class CompiledWiringTest(unittest.TestCase):
    def test_production_wiring(self):
        root = Path(__file__).resolve().parents[1]
        compiler = os.environ.get('CXX') or shutil.which('c++')
        self.assertIsNotNone(compiler, 'set CXX to a C++20 compiler')
        with tempfile.TemporaryDirectory() as out:
            self.assertEqual(main(['--source', str(root / 'src/mc_engine/input/menu_mouse.cpp'),
                                   '--include', str(root / 'src'), '--compiler', compiler, '--out', out]), 0)


if __name__ == '__main__':
    if len(sys.argv) > 1:
        raise SystemExit(main())
    unittest.main()
