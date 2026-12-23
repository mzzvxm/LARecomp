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
        publish = function(source, 'void PublishPhotoKeys(')
        map_letters = function(source, 'std::array<bool, 4> MapPanKeysNow()')
        map_nav = function(source, 'void PublishMapNavKeys(')
        map_nav_held = function(source, 'bool MapNavigationKeyHeld()')
        program = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "mc_engine/input/camera_prompt_core.h"
#include "mc_engine/input/kbm_input.h"
#include "mc_engine/input/map_mouse_core.h"
namespace rex {
enum class VirtualKey : int { kNone = 0, PageUp = 0x21, PageDown = 0x22, Z = 0x5A, X = 0x58, Q = 0x51,
    W = 0x57, S = 0x53, A = 0x41, D = 0x44, Up = 0x26, Down = 0x28, Left = 0x25, Right = 0x27,
    Return = 0x0D, Escape = 0x1B };
VirtualKey ParseVirtualKey(const std::string& name) {
    if (name == "PageUp") return VirtualKey::PageUp;
    if (name == "PageDown") return VirtualKey::PageDown;
    if (name == "Z") return VirtualKey::Z;
    if (name == "X") return VirtualKey::X;
    if (name == "Q") return VirtualKey::Q;
    if (name == "W") return VirtualKey::W;
    if (name == "S") return VirtualKey::S;
    if (name == "A") return VirtualKey::A;
    if (name == "D") return VirtualKey::D;
    if (name == "Up") return VirtualKey::Up;
    if (name == "Down") return VirtualKey::Down;
    if (name == "Left") return VirtualKey::Left;
    if (name == "Right") return VirtualKey::Right;
    if (name == "Return") return VirtualKey::Return;
    if (name == "Escape") return VirtualKey::Escape;
    return VirtualKey::kNone;
}
}
std::unordered_map<std::string, std::string> values;
namespace larecomp::settings {
struct UiSetting {
    const char* name;
    std::string Get() const { return values[name]; }
};
UiSetting kb_ui_up{"kb_ui_up"}, kb_ui_down{"kb_ui_down"}, kb_ui_left{"kb_ui_left"},
    kb_ui_right{"kb_ui_right"}, kb_ui_lt{"kb_ui_lt"}, kb_ui_rt{"kb_ui_rt"},
    kb_ui_accept{"kb_ui_accept"}, kb_ui_back{"kb_ui_back"};
UiSetting kb_ui_x{"kb_ui_x"}, kb_ui_y{"kb_ui_y"}, kb_ui_lb{"kb_ui_lb"}, kb_ui_rb{"kb_ui_rb"}, kb_ui_select{"kb_ui_select"},
    kb_ui_start{"kb_ui_start"}, kb_drive_map{"kb_drive_map"};
}
#define KB_SETTING(name) []() -> std::string { return values[#name]; }
''' + enum + '\n' + function(source, 'std::string Trim(std::string s)') + '\n' + parse + '\n' + bindings + r'''
struct NavKey { uint32_t idx; uint8_t sc; bool start; uint32_t value; uint8_t photo_action; bool photo_latch; bool map_pan; };
std::vector<NavKey> g_nav_keys;
std::vector<uint8_t> g_disarmed;
uint32_t g_nav_mapper = 100;
bool g_menu_was_open = true, g_game_entered = true, menu_open = true;
bool g_pause_page = false;
bool photo_front = false, key_down = false;
larecomp::prompts::PhotoKeyRouting g_photo_routing;
uint32_t bindings_gen = 0;
uint32_t BindingsGen() { return bindings_gen; }
std::atomic<int16_t> g_photo_pan_x{0}, g_photo_pan_y{0};
std::atomic<int> g_photo_key_zoom{0};
std::atomic<bool> g_map_nav_held{false};
std::atomic<int16_t> g_map_pan_x{0}, g_map_pan_y{0};
bool map_listens = false;
bool MapScreenTakesInput() { return map_listens; }
bool MenuOpen(const uint8_t*) { return menu_open; }
bool KeyDown(const uint8_t*, uint8_t) { return key_down; }
bool PhotoSnapShotInFront(const uint8_t*) { return photo_front; }
uint32_t last_value = 0;
void WriteGuestU32(uint8_t*, uint32_t, uint32_t value) { last_value = value; }
#define MC_INFO(...) ((void)0)
''' + map_letters + '\n' + nav + '\n' + bound + r'''
std::atomic<uint64_t> g_camera_clicks{0};
''' + press + '\n' + publish + '\n' + map_nav + '\n' + map_nav_held + r'''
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
    // The pause page counts as an open menu even while MenuOpen says none is: its key is not Start.
    menu_open = false;
    UpdateNavEntries(&dummy, 0);
    if (last_value != (0xFF000000u | sc)) return 25;
    g_pause_page = true;
    UpdateNavEntries(&dummy, 0);
    if (last_value != 0xFF000000u) return 26;
    g_pause_page = false; menu_open = true;
    UpdateNavEntries(&dummy, 0);
    // Photo pan key: suppressed in photo, and still suppressed after leaving until released.
    g_nav_keys.push_back({1, 0x12, false, 0x12, 1, false});
    g_photo_routing = larecomp::prompts::PhotoKeyRoutingForLists({0x21}, {0x22});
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
    g_photo_routing = larecomp::prompts::PhotoKeyRoutingForLists({0x5A}, {0x58});
    g_nav_keys.back().value = 0; g_nav_keys.back().photo_latch = false;
    photo_front = true; last_value = 0;
    UpdateNavEntries(&dummy, 0);
    if (last_value != (0xFF000000u | 0x13)) return 13;
    // PublishPhotoKeys zoom gate: injected only for the parsed old-default pair.
    larecomp::kbm::KeySnapshot photo_keys;
    auto down = [&](int vk) { photo_keys.bits[size_t(vk) >> 6] |= uint64_t(1) << (vk & 63); };
    auto up = [&] { photo_keys.bits.fill(0); };
    values["kb_ui_lt"] = "PageUp"; values["kb_ui_rt"] = "PageDown";
    bindings_gen = 1; down(0x21); PublishPhotoKeys(photo_keys, true);
    if (g_photo_key_zoom.load() != 1 || !g_photo_routing.swap_default_zoom) return 14;
    up(); down(0x22); PublishPhotoKeys(photo_keys, true);
    if (g_photo_key_zoom.load() != -1) return 15;
    up(); PublishPhotoKeys(photo_keys, true);
    if (g_photo_key_zoom.load() != 0) return 16;
    values["kb_ui_lt"] = "Control+ PageUp"; values["kb_ui_rt"] = "PageDown"; bindings_gen = 2;
    up(); down(0x21); PublishPhotoKeys(photo_keys, true);
    if (g_photo_key_zoom.load() != 1 || !g_photo_routing.swap_default_zoom) return 17;
    values["kb_ui_lt"] = "PageUp"; values["kb_ui_rt"] = "pagedown,PageDown"; bindings_gen = 3;
    up(); down(0x22); PublishPhotoKeys(photo_keys, true);
    if (g_photo_key_zoom.load() != -1 || !g_photo_routing.swap_default_zoom) return 18;
    values["kb_ui_lt"] = "Z"; values["kb_ui_rt"] = "X"; bindings_gen = 4;
    up(); down(0x5A); PublishPhotoKeys(photo_keys, true);
    if (g_photo_key_zoom.load() != 0 || g_photo_routing.swap_default_zoom || g_photo_routing.suppress_zoom_nav) return 19;
    values["kb_ui_lt"] = "PageUp"; values["kb_ui_rt"] = "X"; bindings_gen = 5;
    up(); down(0x5A); down(0x58); PublishPhotoKeys(photo_keys, true);
    if (g_photo_key_zoom.load() != 0 || g_photo_routing.swap_default_zoom) return 20;
    // Map navigation keys only: the four directions; Accept, Back and the triggers do not count.
    values["kb_ui_up"] = "W,Up"; values["kb_ui_down"] = "S,Down";
    values["kb_ui_left"] = "A,Left"; values["kb_ui_right"] = "D,Right";
    values["kb_ui_accept"] = "Return"; values["kb_ui_back"] = "Escape";
    bindings_gen = 6;
    up(); down(0x57); PublishMapNavKeys(photo_keys, true);
    if (!MapNavigationKeyHeld()) return 21;
    up(); down(0x0D); down(0x1B); down(0x21); down(0x22); down(0x58); PublishMapNavKeys(photo_keys, true);
    if (MapNavigationKeyHeld()) return 22;
    up(); down(0x57); PublishMapNavKeys(photo_keys, false);
    if (MapNavigationKeyHeld()) return 23;
    up(); down(0x27); PublishMapNavKeys(photo_keys, true);
    if (!MapNavigationKeyHeld()) return 24;
    // With the full map listening, W pans and no longer changes the target; the arrows still do.
    photo_front = false; map_listens = true; up(); PublishMapNavKeys(photo_keys, true);
    down(0x57); down(0x44); PublishMapNavKeys(photo_keys, true);
    if (MapNavigationKeyHeld() || g_map_pan_x.load() != 23170 || g_map_pan_y.load() != 23170) return 25;
    up(); down(0x27); PublishMapNavKeys(photo_keys, true);
    if (!MapNavigationKeyHeld() || g_map_pan_x.load() != 0 || g_map_pan_y.load() != 0) return 26;
    // The letter's menu entry is off while the map listens, and until released after it closes.
    g_nav_keys.assign({{0, 0x11, false, 0x11, 1, false, true}});
    key_down = true; last_value = 0;
    UpdateNavEntries(&dummy, 0);
    if (last_value != 0xFF000000u) return 27;
    map_listens = false; last_value = 0;
    UpdateNavEntries(&dummy, 0);
    if (last_value == (0xFF000000u | 0x11)) return 28;
    key_down = false;
    UpdateNavEntries(&dummy, 0);
    if (last_value != (0xFF000000u | 0x11)) return 29;
    // A letter the player gave another job does not pan.
    values["kb_ui_y"] = "W"; bindings_gen = 7; map_listens = true;
    up(); PublishMapNavKeys(photo_keys, true);
    down(0x57); PublishMapNavKeys(photo_keys, true);
    if (g_map_pan_y.load() != 0 || !MapNavigationKeyHeld()) return 30;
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
