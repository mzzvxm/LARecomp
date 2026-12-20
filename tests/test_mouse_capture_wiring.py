"""Exercise the capture-only mouse path with the production event and gate expressions."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class CaptureMouseTest(unittest.TestCase):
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
