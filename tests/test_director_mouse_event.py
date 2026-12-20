"""Check the Director's game-window mouse event construction without a game."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class MouseEventTest(unittest.TestCase):
    def test_mouse_events(self):
        root = Path(__file__).resolve().parents[1]
        compiler = os.environ.get('CXX') or shutil.which('c++')
        self.assertIsNotNone(compiler, 'set CXX to a C++20 compiler')
        assert compiler is not None
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            (temp / 'SDL3').mkdir()
            (temp / 'SDL3/SDL.h').write_text('''
#pragma once
#include <cstdint>
enum { SDL_EVENT_MOUSE_MOTION = 1, SDL_EVENT_MOUSE_BUTTON_DOWN = 2, SDL_EVENT_MOUSE_BUTTON_UP = 3, SDL_EVENT_MOUSE_WHEEL = 4 };
struct Motion { int type; uint32_t windowID; uint32_t state; float x, y, xrel, yrel; };
struct Button { int type; uint32_t windowID; uint8_t button; bool down; uint8_t clicks; float x, y; };
struct Wheel { int type; uint32_t windowID; float x, y, mouse_x, mouse_y; };
union SDL_Event { int type; Motion motion; Button button; Wheel wheel; };
''', encoding='utf-8', newline='\n')
            source = temp / 'mouse_test.cpp'
            production = Path(os.environ.get('DIRECTOR_INPUT_SOURCE', root / 'src/mc_engine/cinematic/director/handlers_input.cpp')).read_text(encoding='utf-8')
            start = production.index('    static const bool mouse = RegisterCommand(')
            end = production.index('    (void)mouse;', start)
            registration = production[start:end]
            source.write_text(r'''
#include "mc_engine/cinematic/director/mouse_event.h"
#include <atomic>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
using mc::cinematic::director::internal::MakeMouseEvent;
struct SDL_Window {};
SDL_Window window;
int window_count = 1, pushed = 0;
bool accepts_event = true;
SDL_Event last{};
SDL_Window** SDL_GetWindows(int* count) { static SDL_Window* one[] = {&window}; *count = window_count; return one; }
uint32_t SDL_GetWindowID(SDL_Window*) { return 42; }
void SDL_free(SDL_Window**) {}
bool SDL_PushEvent(SDL_Event* event) { if (!accepts_event) return false; last = *event; ++pushed; return true; }
struct UI { bool HasWindow() { return true; } template<class F> void PostTask(F task) { task(); } } value;
namespace larecomp::sdk { ::UI* UI() { return &value; } }
enum class ErrorCode { kBadArgs, kFailed };
enum class ArgType { kString, kInt };
struct SchemaArg {};
SchemaArg Arg(const char*, ArgType, bool, const char*) { return {}; }
int MakeSchema(const char*, const char*, std::initializer_list<SchemaArg>, const char*) { return 0; }
struct Args {
    std::string action; int64_t button, x, y, dx, dy, buttons;
    std::string StringOr(const char*, const char*) const { return action; }
    int64_t IntOr(const char* name, int64_t) const {
        if (std::string(name) == "button") return button;
        if (std::string(name) == "x") return x;
        if (std::string(name) == "y") return y;
        if (std::string(name) == "dx") return dx;
        if (std::string(name) == "dy") return dy;
        return buttons;
    }
};
struct Request { Args args; };
struct ReplyState { int result = 0; std::function<void(const struct Responder&)> deferred; };
struct Responder {
    std::shared_ptr<ReplyState> state;
    void Fail(ErrorCode, const char*) const { state->result = -1; }
    void Done() const { state->result = 1; }
    template<class F> void Defer(F fn) const { state->deferred = fn; }
};
std::function<void(const Request&, const Responder&)> command;
template<class F> bool RegisterCommand(const char* name, F fn, int) {
    if (std::string(name) != "input.mouse_event") return false;
    command = fn; return true;
}
void RegisterMouse() {
''' + registration + r'''
}
int Dispatch(std::string action, int64_t button, int64_t x, int64_t y, int64_t dx, int64_t dy, int64_t buttons) {
    auto state = std::make_shared<ReplyState>();
    if (!command) return 0;
    Request req{{action, button, x, y, dx, dy, buttons}};
    Responder reply{state};
    command(req, reply);
    if (state->deferred) state->deferred(reply);
    return state->result;
}
int main() {
    RegisterMouse();
    if (!command) return 12;
    SDL_Event e{};
    if (!MakeMouseEvent(e, 42, "down", 1, 100, 200, 0, 0, 0)) return 1;
    if (e.type != SDL_EVENT_MOUSE_BUTTON_DOWN || e.button.windowID != 42 || e.button.button != 1 ||
        !e.button.down || e.button.x != 100 || e.button.y != 200) return 2;
    if (!MakeMouseEvent(e, 42, "move", 0, 120, 210, 20, 10, 1)) return 3;
    if (e.type != SDL_EVENT_MOUSE_MOTION || e.motion.windowID != 42 || e.motion.state != 1 ||
        e.motion.x != 120 || e.motion.y != 210 || e.motion.xrel != 20 || e.motion.yrel != 10) return 4;
    if (!MakeMouseEvent(e, 42, "up", 3, 120, 210, 0, 0, 0)) return 5;
    if (e.type != SDL_EVENT_MOUSE_BUTTON_UP || e.button.button != 3 || e.button.down) return 6;
    if (MakeMouseEvent(e, 42, "down", 2, 0, 0, 0, 0, 0) ||
        MakeMouseEvent(e, 42, "move", 0, 0, 0, 9000, 0, 0) ||
        MakeMouseEvent(e, 42, "bogus", 1, 0, 0, 0, 0, 0)) return 7;
    if (!MakeMouseEvent(e, 42, "wheel", 0, 120, 210, 0, -2, 0) ||
        e.type != SDL_EVENT_MOUSE_WHEEL || e.wheel.windowID != 42 || e.wheel.x != 0 || e.wheel.y != -2 ||
        e.wheel.mouse_x != 120 || e.wheel.mouse_y != 210) return 11;
    if (Dispatch("move", 0, 120, 210, 20, 10, 1) != 1 || pushed != 1 ||
        last.type != SDL_EVENT_MOUSE_MOTION || last.motion.windowID != 42 || last.motion.xrel != 20) return 8;
    window_count = 2;
    if (Dispatch("down", 1, 100, 200, 0, 0, 0) != -1 || pushed != 1) return 9;
    window_count = 1; accepts_event = false;
    if (Dispatch("down", 1, 100, 200, 0, 0, 0) != -1 || pushed != 1) return 10;
    return 0;
}
''', encoding='utf-8', newline='\n')
            executable = temp / ('mouse_test.exe' if os.name == 'nt' else 'mouse_test')
            if Path(compiler).name.lower() in ('cl.exe', 'clang-cl.exe'):
                command = [compiler, '/nologo', '/std:c++20', '/EHsc', '/I' + str(temp),
                           '/I' + str(root / 'src'), str(source), '/Fe:' + str(executable)]
            else:
                command = [compiler, '-std=c++20', *(['-static'] if os.name == 'nt' else []),
                           '-I', str(temp), '-I', str(root / 'src'), str(source), '-o', str(executable)]
            subprocess.run(command, cwd=temp, check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == '__main__':
    unittest.main()
