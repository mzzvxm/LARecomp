"""Exercise the camera click path against the production menu bindings."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


def function(source, marker):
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


class CameraMouseBindingsTest(unittest.TestCase):
    def test_bindings_and_start(self):
        root = Path(__file__).resolve().parents[1]
        compiler = os.environ.get('CXX') or shutil.which('c++')
        self.assertIsNotNone(compiler, 'set CXX to a C++20 compiler')
        assert compiler is not None
        path = Path(os.environ.get('KEYBOARD_CAMERA_SOURCE', root / 'src/mc_engine/keyboard_native.cpp'))
        source = path.read_text(encoding='utf-8')
        enum = source[source.index('enum UiButton :'):source.index('// ── small helpers')]
        binding_start = source.index('struct UiBind {')
        binding_end = source.index('#undef UI_BIND', binding_start) + len('#undef UI_BIND')
        bindings = source[binding_start:binding_end]
        parse_start = source.index('struct KeyRef {')
        parse_end = source.index('// The pending-key and VK tables', parse_start)
        parse = source[parse_start:parse_end]
        nav = function(source, 'void UpdateNavEntries(uint8_t* b, uint64_t camera_clicks)')
        bound = function(source, 'bool MouseMenuBound(int id)')
        press = function(source, 'void PressCameraMouseBinding(int id)')
        program = r'''
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "mc_engine/input/camera_prompt_core.h"
#include "mc_engine/input/kbm_input.h"
namespace rex {
enum class VirtualKey { kNone = 0 };
VirtualKey ParseVirtualKey(const std::string&) { return VirtualKey::kNone; }
}
std::unordered_map<std::string, std::string> values;
#define KB_SETTING(name) []() -> std::string { return values[#name]; }
''' + enum + '\n' + function(source, 'std::string Trim(std::string s)') + '\n' + parse + '\n' + bindings + r'''
struct NavKey { uint32_t idx; uint8_t sc; bool start; uint32_t value; uint8_t photo_action; bool photo_latch; };
std::vector<NavKey> g_nav_keys;
std::vector<uint8_t> g_disarmed;
uint32_t g_nav_mapper = 100;
bool g_menu_was_open = true, g_game_entered = true, menu_open = true;
bool photo_front = false, key_down = false;
larecomp::prompts::PhotoKeyRouting g_photo_routing;
bool MenuOpen(const uint8_t*) { return menu_open; }
bool KeyDown(const uint8_t*, uint8_t) { return key_down; }
bool PhotoSnapShotInFront(const uint8_t*) { return photo_front; }
uint32_t last_value = 0;
void WriteGuestU32(uint8_t*, uint32_t, uint32_t value) { last_value = value; }
#define MC_INFO(...) ((void)0)
''' + nav + '\n' + bound + r'''
std::atomic<uint64_t> g_camera_clicks{0};
''' + press + r'''
int main() {
    const char* names[] = {"kb_ui_accept", "kb_ui_back", "kb_ui_x", "kb_ui_y", "kb_ui_lb", "kb_ui_rb", "kb_ui_start"};
    for (const char* name : names) {
        values[name] = "Q, RMB";
        if (!MouseMenuBound(2) || MouseMenuBound(1)) return 1;
        values[name].clear();
    }
    values["kb_ui_accept"] = "Mouse1";
    if (!MouseMenuBound(1) || MouseMenuBound(2)) return 2;
    PressCameraMouseBinding(1); PressCameraMouseBinding(2); PressCameraMouseBinding(3);
    const auto clicks = g_camera_clicks.exchange(0);
    if (clicks != 6) return 3;
    auto keys = larecomp::kbm::CameraClickKeys({}, clicks, true, false);
    if (!keys.Test(1) || !keys.Test(2)) return 4;
    if (larecomp::kbm::CameraClickKeys({}, clicks, false, false).Any() ||
        larecomp::kbm::CameraClickKeys({}, clicks, true, true).Any()) return 5;
    const uint8_t sc = larecomp::kbm::FindMouseKeyById(2)->scancode;
    g_nav_keys.push_back({0, sc, true, 0, 0, false});
    uint8_t dummy = 0;
    UpdateNavEntries(&dummy, uint64_t(1) << 2);
    if (last_value != (0xFF000000u | sc)) return 6;
    UpdateNavEntries(&dummy, 0);
    if (last_value != 0xFF000000u) return 7;
    // Photo pan key: suppressed in photo, and still suppressed after leaving until released.
    g_nav_keys.push_back({1, 0x12, false, 0x12, 1, false});
    g_photo_routing = larecomp::prompts::PhotoKeyRoutingForLists("PageUp", "PageDown");
    photo_front = true; key_down = true; last_value = 0;
    UpdateNavEntries(&dummy, 0);
    if (last_value != 0xFF000000u) return 8;
    photo_front = false; last_value = 0;
    UpdateNavEntries(&dummy, 0);
    if (last_value == (0xFF000000u | 0x12)) return 9;
    key_down = false; last_value = 0;
    UpdateNavEntries(&dummy, 0);
    if (last_value != (0xFF000000u | 0x12)) return 10;
    // Trigger key: suppressed for old defaults, passed through for rebound keys.
    g_nav_keys.push_back({2, 0x13, false, 0x13, 5, false});
    photo_front = true; last_value = 0;
    UpdateNavEntries(&dummy, 0);
    if (last_value != 0xFF000000u) return 11;
    photo_front = false; last_value = 0;
    UpdateNavEntries(&dummy, 0);
    if (last_value != (0xFF000000u | 0x13)) return 12;
    g_photo_routing = larecomp::prompts::PhotoKeyRoutingForLists("Z", "X");
    g_nav_keys.back().value = 0; g_nav_keys.back().photo_latch = false;
    photo_front = true; last_value = 0;
    UpdateNavEntries(&dummy, 0);
    if (last_value != (0xFF000000u | 0x13)) return 13;
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            src = temp / 'camera_bindings.cpp'
            src.write_text(program, encoding='utf-8', newline='\n')
            exe = temp / ('camera_bindings.exe' if os.name == 'nt' else 'camera_bindings')
            if Path(compiler).name.lower() in ('cl.exe', 'clang-cl.exe'):
                command = [compiler, '/nologo', '/std:c++20', '/EHsc', '/I' + str(root / 'src'), str(src), '/Fe:' + str(exe)]
            else:
                command = [compiler, '-std=c++20', *(['-static'] if os.name == 'nt' else []),
                           '-I', str(root / 'src'), str(src), '-o', str(exe)]
            subprocess.run(command, cwd=temp, check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    unittest.main()
