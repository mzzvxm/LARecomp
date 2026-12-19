"""Compile the steering hooks with fake game state and exercise their live inputs."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
NATIVE = 'src/mc_engine/keyboard_native.cpp'
WHEEL = 'src/mc_engine/wheel/wheel_fake.cpp'
DEVICE = 'src/mc_engine/wheel/wheel_input.cpp'


def section(source, start, end):
    at = source.index(start)
    return source[at:source.index(end, at)]


def main():
    native, wheel, device = [(ROOT / name).read_text(encoding='utf-8') for name in (NATIVE, WHEEL, DEVICE)]
    release = section(native, 'void NoteSteerRelease(int id) {', '\n}\n') + '\n}\n'
    keyup = section(native, 'case Type::kKeyUp: {', '        case Type::kButtonDown:')
    snapshot = section(native, 'static larecomp::keyboard_steering::SteeringSnapshot SteeringRateSnapshot(', '\nbool GameEntered()')
    replay_reader = section(native, 'bool ReplayPlayback(uint8_t* base) {', '\n}\n') + '\n}\n'
    merge = section(native, 'bool MergeStateAxis(', '\n}  // namespace')
    axis = section(native, 'KeySteerScope::~KeySteerScope() {', '\n}  // namespace larecomp::keyboard')
    owner = section(wheel, 'struct KeyboardSteerOwnerScope {', '\nstruct PadDiagnosticsScope')
    getters = section(device, 'bool SteeringWheelPresent() {', '\nvoid NoteInputFrame()')
    code = section(native, 'thread_local bool g_keyboard_local_control', '\n// sub_822A4B80')
    harness = r'''
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include "mc_engine/input/kbm_input.h"
#include "mc_engine/input/mouse_look_core.h"
#include "mc_engine/input/keyboard_steering_policy.h"
using Clock = std::chrono::steady_clock;
using namespace larecomp::keyboard_steering;
bool focused=true, browser=false, overlay=false, readable=true;
uint32_t manager=1000; int warnings=0;
uint32_t car_index=0, car_physics=42, player_physics=42;
uint8_t memory[4096]{};
larecomp::kbm::KeyLatch g_keys;
struct Gate { bool Focused() { return focused; } int Axis(bool captured) { return focused && !captured ? 12000 : 0; } } g_steer_gate;
struct Pressed { mutable int reads=0; bool release_during_hook=false; std::atomic<bool> value{true};
    bool load(std::memory_order order) const { return release_during_hook ? reads++ < 2 : value.load(order); }
    Pressed& operator=(bool v) { value=v; return *this; }
} g_steer_pressed;
std::atomic<bool> g_screen_menu{false};
std::atomic<uint64_t> g_steer_release_seq{0}, g_steer_poll_seq{0};
std::array<std::atomic<uint64_t>, 4> g_steer_binding_bits{};
std::atomic<bool> g_steer_wheel_allowed{false}, g_steer_fake_wheel{false};
struct Shared { std::atomic<int64_t> steer_sample_ns{0}; } shared;
Shared& S() { return shared; }
uint8_t* GuestBase() { return memory; }
#define MC_WARN(...) (++warnings)
bool HeapPtr(uint32_t address) { return address >= 0x40000000u && address < 0xe0000000u; }
namespace larecomp { bool ServerBrowserCapturesInput() { return browser; }
namespace settings { struct Setting { bool value=true; bool Get() { return value; } } keyboard_native, kb_steer_ramp; }
}
namespace mcla::ui { bool OverlayWantsKeyboard() { return overlay; } }
namespace mcla::native_gfx { bool IsGuestRangeReadable(uint32_t address, int) { return address != 3620 || readable; } }
uint32_t ReadGuestU32(uint8_t*, uint32_t address) {
    if (address == 0x8286EC70) return manager;
    if (address == 0x8288DCF8) return 200;
    if (address == 220) return 300;
    if (address == 308) return player_physics;
    if (address == 196) return car_index;
    if (address == 152) return car_physics;
    return 0;
}
struct PPCRegister { double f64=1.6; uint32_t u32=0; };
struct Context { PPCRegister r3, f1; };
#define REX_FUNC(name) void name(Context& ctx, uint8_t* base)
void KeyboardSteerApproach(PPCRegister&); void KeyboardSteerRise(PPCRegister&); void KeyboardSteerFall(PPCRegister&);
int chosen=0; double result=0; bool local_seen=false;
namespace { extern thread_local bool g_keyboard_local_control; }
void __imp__rex_sub_822A1520(Context&, uint8_t*);
namespace mc::steering_trace {
struct Gate { bool Enabled() { return false; } } gate;
void RampBegin(uint8_t*, uint32_t, double) {} void RampEnd(double) {} void Branch(int, double) {}
}
namespace larecomp::mouselook { bool MenuDragAxes(int16_t&, int16_t&) { return false; } }
namespace larecomp::wheel { bool SteeringWheelPresent(); }
namespace larecomp::keyboard {
struct KeySteerOutcome { bool won=false; int16_t axis=0; };
struct KeySteerScope {
    uint8_t* base_; uint32_t user_, state_; uint64_t& result_; KeySteerOutcome* outcome_;
    ~KeySteerScope();
};
}
uint16_t RdU16(uint8_t* base, uint32_t at) { return uint16_t(base[at] << 8 | base[at+1]); }
constexpr uint32_t kStLx=8;
'''
    keyup_wrapper = '''
void KeyUp(int key) {
    struct Event { int key; } e{key};
    enum class Type { kKeyUp }; Type type=Type::kKeyUp;
    switch (type) {
''' + keyup + '    }\n}\n'
    tail = r'''
void __imp__rex_sub_822A1520(Context&, uint8_t*) {
    local_seen=g_keyboard_local_control;
    PPCRegister r;
    if (chosen==0) KeyboardSteerApproach(r);
    if (chosen==1) KeyboardSteerRise(r);
    if (chosen==2) KeyboardSteerFall(r);
    result=r.f64;
}
void Poll(bool won=true, bool synthetic=false, int16_t final=12000, uint32_t user=0) {
    memory[9]=uint8_t(uint16_t(final)>>8); memory[10]=uint8_t(final);
    uint64_t status=0; larecomp::keyboard::KeySteerOutcome key{won,12000};
    { KeyboardSteerOwnerScope scope{memory,user,1,status,key,synthetic}; }
}
double Run(int branch) { chosen=branch; Context ctx; ctx.r3.u32=100; rex_sub_822A1520(ctx,memory); return result; }
bool Axis() {
    memory[9]=memory[10]=0; uint64_t status=0; larecomp::keyboard::KeySteerOutcome outcome{};
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    return outcome.won;
}
int main() {
    int fails=0;
    auto check=[&](bool ok,const char* name) { if (!ok) { std::printf("FAIL %s\n",name); ++fails; } };
    g_steer_binding_bits[1]=2; g_keys.Down(65,false); frame_source.Begin(); Poll();
    for (int i=0;i<3;++i) check(Run(i)==4096,"each hook applies keyboard rate");
    g_steer_pressed.release_during_hook=true; check(Run(0)==1.6,"release between hook and snapshot"); g_steer_pressed.release_during_hook=false;
    Poll(false); check(Run(0)==1.6 && !local_seen,"pad winner");
    Poll(true,true); check(Run(0)==1.6,"synthetic poll");
    Poll(true,false,11999); check(Run(0)==1.6,"final axis replaced");
    Poll(); car_index=1; check(Run(0)==1.6,"remote index"); car_index=0;
    player_physics=43; check(Run(0)==1.6,"other vehicle"); player_physics=42;
    focused=false; check(Run(0)==1.6,"focus"); focused=true;
    browser=true; check(Run(0)==1.6,"browser"); browser=false;
    overlay=true; check(Run(0)==1.6,"overlay"); overlay=false;
    g_screen_menu=true; check(Run(0)==1.6,"menu"); g_screen_menu=false;
    larecomp::settings::kb_steer_ramp.value=false; check(Run(0)==1.6,"ramp setting");
    larecomp::settings::kb_steer_ramp.value=true;
    larecomp::settings::keyboard_native.value=false; check(Run(0)==1.6,"keyboard setting");
    larecomp::settings::keyboard_native.value=true;
    g_steer_fake_wheel=true; check(Run(0)==1.6,"fake wheel"); g_steer_fake_wheel=false;
    g_steer_wheel_allowed=true;
    shared.steer_sample_ns=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    check(Run(0)==1.6,"physical wheel"); g_steer_wheel_allowed=false;
    for (int flags : {0, 0x08, 0x05, 0x0c, 0x10}) {
        memory[3620]=uint8_t(flags); const bool playing=(flags & 8)!=0;
        check(Axis()!=playing && (Run(0)==1.6)==playing,"replay flags gate both paths");
    }
    manager=0; check(Axis() && Run(0)==4096,"missing replay manager permits keyboard"); manager=1000;
    check(!ReplayPlayback(nullptr),"missing guest memory permits keyboard");
    readable=false; check(Axis() && Run(0)==4096 && warnings==1,"unreadable manager warns once and permits keyboard"); readable=true;
    manager=0xfffffff0u; check(Axis() && Run(0)==4096 && warnings==1,"overflowing manager is unreadable"); manager=1000;
    overlay=true; check(!Axis(),"overlay gates axis"); overlay=false;
    browser=true; check(!Axis(),"browser gates axis"); browser=false;
    g_keys.Up(65); check(Run(0)==1.6,"held key"); g_keys.Down(65,false);
    g_steer_pressed=false; check(Run(0)==1.6 && !local_seen,"pressed key"); g_steer_pressed=true;
    KeyUp(65); g_keys.Down(65,false); check(Run(0)==1.6,"release followed by repress before poll");
    g_steer_poll_seq=g_steer_release_seq.load(); check(Run(0)==4096,"fresh poll after release");
    frame_source.End(); check(Run(0)==1.6,"outside update");
    std::printf("keyboard_steering_wiring_test: %d failed\n",fails); return fails != 0;
}
'''
    parts = [harness, replay_reader, release, keyup_wrapper, 'namespace larecomp::wheel {\n', getters, '}\n',
             'namespace larecomp::keyboard {\n', snapshot, merge, axis, '}\n', owner, 'namespace {\n', code, tail]
    with tempfile.TemporaryDirectory() as temp:
        source, exe = Path(temp) / 'wiring.cpp', Path(temp) / 'wiring.exe'
        source.write_text(''.join(parts), encoding='utf-8', newline='\n')
        compiler = os.environ.get('CXX', 'c++')
        subprocess.run([compiler, '-std=c++20', '-O0', *(['-static'] if os.name == 'nt' else []), '-I', str(ROOT / 'src'), str(source), '-o', str(exe)], check=True)
        return subprocess.run([str(exe)], check=False).returncode


class SteeringWiringTest(unittest.TestCase):
    def test_hooks(self):
        self.assertEqual(main(), 0)


if __name__ == '__main__':
    unittest.main()
