"""Exercise the capture-only mouse path with the production event and gate expressions."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class CaptureMouseTest(unittest.TestCase):
    def test_real_tick_registration_and_delivery(self):
        root = Path(__file__).resolve().parents[1]
        compiler = os.environ.get('CXX') or shutil.which('c++')
        self.assertIsNotNone(compiler, 'set CXX to a C++20 compiler')
        assert compiler is not None
        source = Path(os.environ.get('MOUSE_LOOK_SOURCE', root / 'src/mc_engine/input/mouse_look.cpp')).read_text(encoding='utf-8')

        def function(marker):
            start = source.index(marker)
            opening = source.index('{', start)
            depth = 0
            for index in range(opening, len(source)):
                if source[index] == '{':
                    depth += 1
                elif source[index] == '}':
                    depth -= 1
                    if not depth:
                        return source[start:index + 1]
            raise ValueError(marker)

        handler = function('void OnCaptureMotion(rex::InputEvent& event)')
        tick = function('void Tick()')
        program = r'''
#include <atomic>
#include <cstdint>
#include "mc_engine/input/mouse_look_core.h"
using namespace larecomp::mouselook;
namespace rex {
enum class PointerMode { kFree, kLocked };
struct PointerDelta { float dx = 0, dy = 0; };
struct InputEvent { enum class Type { kMotion, kWheel } type; float dx, dy; };
namespace ui { struct IUISystem { bool focused = false; bool HasWindow() { return true; } bool IsFocused() { return focused; } }; }
namespace hid { struct IInputSystem { PointerDelta TakeMotion() { return {}; } }; }
}
rex::ui::IUISystem ui;
rex::hid::IInputSystem input;
bool menu = true, dragging = true, button_held = true, driving = false;
int wants = 0; rex::PointerMode mode = rex::PointerMode::kFree;
void (*registered)(rex::InputEvent&) = nullptr;
namespace larecomp {
namespace sdk { rex::ui::IUISystem* UI() { return &ui; } rex::hid::IInputSystem* Input() { return &input; } }
namespace settings { struct Bool { bool value = true; bool Get() { return value; } } input_test_camera_focus, mouse_menu_drag; }
namespace uievents { bool AddInputHandler(void (*fn)(rex::InputEvent&)) { registered = fn; return true; } }
namespace input { enum class InputDevice { KeyboardMouse, Pad }; InputDevice ActiveInput() { return InputDevice::KeyboardMouse; } }
namespace triggers { bool IsDriving() { return driving; } }
namespace keyboard { bool MenuScreenUp() { return menu; } bool PhoneScreenUp() { return false; } bool MouseDragButtonHeld() { return button_held; } }
bool MenuMouseDragging() { return dragging; }
bool MenuMouseGarageCamera() { return false; }
bool MenuMouseCaptureFocus(bool focused) { return focused || (settings::input_test_camera_focus.value && menu); }
namespace pointer { enum class Owner { kMouseLook }; void Want(Owner, rex::PointerMode value) { ++wants; mode = value; } }
}
bool cutscene = false;
bool CutscenePlaying() { return cutscene; }
bool MapMouseWantsPointer() { return false; }
bool OverlayWantsMouse() { return false; }
bool Engaged() { return true; }
void MenuDragDiagTick() {}
enum class Client { Look, DebugCam };
bool Fresh(Client, int64_t) { return false; }
int64_t NowMs() { static int64_t now = 1000; return now += 16; }
DeltaSum g_capture_motion;
DeltaSum g_virtual_look_motion;
DeltaSum g_turn_motion;
std::atomic<bool> g_virtual_look{false};
std::atomic<bool> g_keep_view{false};
std::atomic<bool> g_device_alone{false};
int64_t g_device_alone_ms = 0;
bool g_capture_listening = false, g_logged_want = false, g_logged_cutscene = false;
Why g_logged_why = Why::Off;
int g_mode_lines = 0; constexpr int kMaxModeLines = 400;
std::atomic<bool> g_drag_on{false}, g_locked{false};
std::atomic<int32_t> g_drag_axes{0};
DragStick g_drag_stick;
int64_t g_drag_last_ms = 0;
Gate g_gate;
#define MC_INFO(...) ((void)0)
''' + handler + '\n' + tick + r'''
int main() {
    Tick();
    if (!registered || !g_capture_listening) return 1;
    rex::InputEvent move{rex::InputEvent::Type::kMotion, 30, 0};
    registered(move);
    Tick();
    if (!g_drag_on || !g_drag_axes || g_locked || wants) return 2;
    float turn_x = 0, turn_y = 0;
    g_turn_motion.Take(turn_x, turn_y);  // the drag's counts, for the cameras that turn by distance
    if (turn_x != 30 || turn_y != 0) return 6;
    if (!g_keep_view) return 7;  // a parked view stays for the keyboard and mouse
    ui.focused = true;
    Tick();
    if (!g_locked || mode != rex::PointerMode::kLocked || wants != 1) return 3;
    dragging = false;
    Tick();
    if (g_locked || mode != rex::PointerMode::kFree || wants != 2) return 4;
    menu = false; dragging = true; driving = true;
    Tick();
    if (g_drag_on || g_locked) return 5;
    cutscene = true;
    Tick();
    if (g_keep_view) return 8;  // and not through a cutscene
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            src = temp / 'capture_tick.cpp'
            src.write_text(program, encoding='utf-8', newline='\n')
            exe = temp / ('capture_tick.exe' if os.name == 'nt' else 'capture_tick')
            if Path(compiler).name.lower() in ('cl.exe', 'clang-cl.exe'):
                command = [compiler, '/nologo', '/std:c++20', '/EHsc', '/I' + str(root / 'src'), str(src), '/Fe:' + str(exe)]
            else:
                command = [compiler, '-std=c++20', *(['-static'] if os.name == 'nt' else []),
                           '-I', str(root / 'src'), str(src), '-o', str(exe)]
            subprocess.run(command, cwd=temp, check=True)
            subprocess.run([str(exe)], check=True)

    def test_capture_mouse(self):
        root = Path(__file__).resolve().parents[1]
        compiler = os.environ.get('CXX') or shutil.which('c++')
        self.assertIsNotNone(compiler, 'set CXX to a C++20 compiler')
        assert compiler is not None
        source = (root / 'src/mc_engine/input/mouse_look.cpp').read_text(encoding='utf-8')
        start = source.index('void OnCaptureMotion(rex::InputEvent& event) {')
        end = source.index('\n}\n', start) + len('\n}\n')
        handler = source[start:end]
        virtual = next(line for line in source.splitlines() if 'const bool virtual_focus =' in line)
        live = next(line for line in source.splitlines() if 'const bool live = drag &&' in line)
        lock = next(line for line in source.splitlines() if 'const bool lock_pointer =' in line)
        menu = next(line for line in source.splitlines() if 'f.menu = larecomp::keyboard::MenuScreenUp()' in line)
        program = r'''
#include "mc_engine/input/mouse_look_core.h"
using larecomp::mouselook::DeltaSum;
struct UI { bool focused = false; bool IsFocused() { return focused; } } window;
bool has_window = true, test_focus = false, camera_menu = false, engaged = false;
namespace rex { struct InputEvent { enum class Type { kMotion, kWheel } type; float dx, dy; }; }
namespace larecomp {
namespace sdk { ::UI* UI() { return has_window ? &window : nullptr; } }
bool MenuMouseCaptureFocus(bool focus) { return focus || (test_focus && camera_menu); }
bool garage_view = false;
bool MenuMouseGarageCamera() { return garage_view; }
namespace keyboard { bool MenuScreenUp() { return false; } }
}
bool Engaged() { return engaged; }
DeltaSum g_capture_motion;
''' + handler + r'''
struct Result { bool capture, live, lock; };
bool GarageCountsAsMenu() {
    larecomp::mouselook::Facts f;
''' + menu + r'''
    return f.menu;
}
Result Frame(bool drag, bool want) {
    auto* ui = &window;
''' + virtual + '\n' + live + '\n' + lock + r'''
    return {virtual_focus, live, lock_pointer};
}
int main() {
    float x = 0, y = 0;
    rex::InputEvent motion{rex::InputEvent::Type::kMotion, 5, -3};
    auto taken = [&] { g_capture_motion.Take(x, y); };
    OnCaptureMotion(motion); taken(); if (x != 0 || y != 0) return 1;
    test_focus = true; OnCaptureMotion(motion); taken(); if (x != 0 || y != 0) return 2;
    camera_menu = true; has_window = false; OnCaptureMotion(motion); taken(); if (x != 0 || y != 0) return 3;
    has_window = true; OnCaptureMotion(motion); taken(); if (x != 5 || y != -3) return 4;
    motion.type = rex::InputEvent::Type::kWheel; OnCaptureMotion(motion); taken(); if (x != 0 || y != 0) return 5;
    window.focused = true; motion.type = rex::InputEvent::Type::kMotion;
    OnCaptureMotion(motion); taken(); if (x != 0 || y != 0) return 6;
    window.focused = false; auto a = Frame(true, true);
    if (!a.capture || !a.live || a.lock) return 7;
    auto b = Frame(false, false); if (!b.capture || b.live || b.lock) return 8;
    test_focus = false; auto c = Frame(true, true); if (c.capture || c.live || !c.lock) return 9;
    window.focused = true; engaged = true; auto d = Frame(true, true);
    if (d.capture || !d.live || !d.lock) return 10;
    if (GarageCountsAsMenu()) return 11;
    larecomp::garage_view = true;
    if (!GarageCountsAsMenu()) return 12;
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            src = temp / 'capture_test.cpp'
            src.write_text(program, encoding='utf-8', newline='\n')
            exe = temp / ('capture_test.exe' if os.name == 'nt' else 'capture_test')
            if Path(compiler).name.lower() in ('cl.exe', 'clang-cl.exe'):
                command = [compiler, '/nologo', '/std:c++20', '/EHsc', '/I' + str(root / 'src'), str(src), '/Fe:' + str(exe)]
            else:
                command = [compiler, '-std=c++20', *(['-static'] if os.name == 'nt' else []),
                           '-I', str(root / 'src'), str(src), '-o', str(exe)]
            subprocess.run(command, cwd=temp, check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    unittest.main()
