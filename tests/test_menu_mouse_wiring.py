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
    args = parser.parse_args(argv)
    source = args.source.read_text(encoding='utf-8')
    keyboard = (args.source.parent.parent / 'keyboard_native.cpp').read_text(encoding='utf-8')
    feed = between(keyboard, 'void Hook_KeyboardFeed() {', '\n}\n')
    overlay = next(line for line in feed.splitlines() if line.strip().startswith('const bool overlay ='))
    context = between(source, 'uint64_t MenuGestureContext() {', '\n}\n') + '\n}\n'
    reader = between(source, 'void ReadMenuRaw(const uint8_t* b, MenuView& view) {', '    struct Cand {')
    reader = reader.replace('void ReadMenuRaw(', 'mm::MenuCandidates TestReadMenuRaw(', 1).replace('return;', 'return {};')
    reader += '    return choices;\n}\n'
    tick = between(source, 'void Tick(uint8_t* b) {', '    mm::ButtonGestures::Clicks clicks;')
    tick += '    captured_context = click_context;\n}\n'
    harness = r'''
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "mc_engine/input/menu_mouse_core.h"
#include "mc_engine/input/mouse_look_core.h"
namespace mm = larecomp::menumouse;
bool browser_open = false, overlay_open = false;
namespace larecomp { bool ServerBrowserCapturesInput() { return browser_open; } }
namespace mcla::ui { bool OverlayWantsKeyboard() { return overlay_open; } }
static const char* movie = "PAUSEMOVIE";
static uint32_t top = 0, list = 300, ui_menu = 400, list_seq = 1, ui_seq = 2;
static uint64_t captured_context = 0;
namespace larecomp::keyboard {
bool GameEntered() { return true; }
bool MenuScreenUp() { return true; }
bool PhoneScreenUp() { return false; }
void CurrentMovieName(char* out, size_t n) { std::snprintf(out, n, "%s", movie); }
}
bool MapMouseWantsPointer() { return false; }
uint32_t PauseMenuTopOurList() { return top; }
uint32_t PauseMenuLastList() { return list; }
uint32_t PauseMenuLastUiMenu() { return ui_menu; }
uint32_t PauseMenuLastListSeq() { return list_seq; }
uint32_t PauseMenuLastUiMenuSeq() { return ui_seq; }
mm::MenuSelector g_menu_selector;
std::atomic<uint64_t> g_move_seq{0}, g_press_seq{0};
std::atomic<bool> g_holding{false}, g_wants_pointer{false};
std::atomic<uint32_t> g_back_downs{0};
struct MenuView { char movie[48]{}; };
struct Dummy { void Step() {} void Reset() {} void Leave() {} };
struct State {
    int tick = 0, walk_target = -1;
    Dummy pacer, walk, garage;
    struct { bool active = false; } pending;
    uint64_t last_press_seq = 0, last_move_seq = 0;
    uint32_t gave_up_obj = 0;
} g_state;
void Note(MenuView&, const char*, ...) {}
namespace rex {
struct PointerState { uint32_t window_width = 1280, window_height = 720; };
namespace ui { struct IUISystem { bool HasWindow() { return true; } }; }
namespace hid { struct IInputSystem { PointerState GetPointer() { return {}; } }; }
}
namespace larecomp::sdk {
rex::ui::IUISystem* UI() { static rex::ui::IUISystem s; return &s; }
rex::hid::IInputSystem* Input() { static rex::hid::IInputSystem s; return &s; }
}
void EnsureListener(rex::ui::IUISystem&) {}
'''
    feed_test = '\nint FeedAxis() {\n' + overlay + '''
    larecomp::mouselook::SteerGate gate;
    return gate.Advance(1, .1f, {}, true, false, overlay).axis;
}
'''
    checks = r'''
int main() {
    int failed = 0;
    auto check = [&](bool ok, const char* name) { if (!ok) { std::printf("FAIL %s\n", name); ++failed; } };
    MenuView view;
    top = 101; Tick(nullptr);
    auto first = TestReadMenuRaw(nullptr, view);
    uint64_t first_context = captured_context;
    check(first.count == 1 && first.items[0].object == 101, "first form read");
    top = 102; Tick(nullptr);
    auto second = TestReadMenuRaw(nullptr, view);
    check(second.count == 1 && second.items[0].object == 102, "second form read");
    check(first_context != captured_context, "form context changes");
    movie = "GARAGEMOVIE"; g_state.gave_up_obj = 400; Tick(nullptr);
    auto garage = TestReadMenuRaw(nullptr, view);
    check(garage.count == 1 && garage.items[0].object == 300 && garage.items[0].list, "gave-up UI excluded");
    movie = "PAUSEMOVIE"; top = 0; Tick(nullptr);
    check(TestReadMenuRaw(nullptr, view).items[0].object == 300, "game form fallback");
    check(FeedAxis() != 0, "feed steers with no overlay");
    browser_open = true; check(FeedAxis() == 0, "browser gates feed steering");
    browser_open = false; overlay_open = true; check(FeedAxis() == 0, "overlay gates feed steering");
    std::printf("menu_mouse_wiring_test: %d failed\n", failed);
    return failed ? 1 : 0;
}
'''
    args.out.mkdir(parents=True, exist_ok=True)
    test = args.out / 'menu_mouse_wiring.cpp'
    exe = args.out / 'menu_mouse_wiring.exe'
    test.write_text(harness + context + reader + tick + feed_test + checks, encoding='utf-8', newline='\n')
    subprocess.run([str(args.compiler), '-std=c++20', '-O0', *(['-static'] if os.name == 'nt' else []), '-I', str(args.include), str(test), '-o', str(exe)], check=True)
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
