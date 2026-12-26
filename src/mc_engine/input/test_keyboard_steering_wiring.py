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
FRAME = 'src/mc_engine/hooks/frame_pacing.cpp'


def section(source, start, end):
    at = source.index(start)
    return source[at:source.index(end, at)]


def input_poll():
    # The input poll's steering step from keyboard_native.cpp, with the real key latch and gate, in the order a player presses keys.
    native = (ROOT / NATIVE).read_text(encoding='utf-8')
    step = section(native, 'std::vector<uint8_t>& g_steer_left_ids', '\n}  // namespace')
    harness = r'''
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "mc_engine/input/kbm_input.h"
#include "mc_engine/input/mouse_look_core.h"
namespace larecomp {
template <typename T> T& Leak() { return *new T(); }
namespace settings {
struct Bool { bool value; bool Get() { return value; } } kb_steer_ramp{false}, kb_steer_log{false};
struct Text { std::string value; std::string Get() { return value; } } kb_drive_steer_left{"A"}, kb_drive_steer_right{"D"};
struct Number { double value; double Get() { return value; } } kb_steer_rise{0.20}, kb_steer_return{0.25};
}
}
struct KeyRef { uint8_t vk; };
std::vector<KeyRef> ParseKeyList(const std::string& s) { return {{uint8_t(s[0])}}; }
uint32_t BindingsGen() { return 1; }
larecomp::mouselook::SteerGate g_steer_gate;
std::atomic<bool> g_steer_pressed{false}, g_steer_stopped{false};
std::atomic<uint64_t> g_steer_poll_seq{0};
std::array<std::atomic<uint64_t>, 4> g_steer_binding_bits{};
#define MC_INFO(...) ((void)0)
'''
    tail = r'''
int main() {
    int fails = 0;
    auto check = [&](bool ok, const char* name) { if (!ok) { std::printf("FAIL %s\n", name); ++fails; } };
    larecomp::kbm::KeyLatch keys;
    auto poll = [&](bool overlay = false) {
        UpdateSteerRamp(keys.Poll(), overlay, 0);
        return int(g_steer_gate.Axis(false));
    };
    check(poll() == 0, "no key, no axis");
    keys.Down('A', false);
    check(poll() == -32767, "a held key asks for full lock on its first poll");
    keys.Down('D', false);
    check(poll() == 0 && !g_steer_pressed.load(), "both sides cancel");
    keys.Up('A');
    check(poll() == 32767, "the other key steers again");
    keys.Up('D');
    keys.Down('A', false);
    check(poll() == -32767, "the opposite key is full lock the other way at once");
    keys.Up('A');
    check(poll() == 0, "letting go asks for the centre at once");
    keys.Down('D', false); keys.Up('D');
    check(poll() == 32767, "a tap between two polls is full lock for one poll");
    check(poll() == 0, "and then the centre");
    keys.Down('A', false);
    g_steer_stopped = true;
    check(poll() == 0, "a screen that stops the steering");
    g_steer_stopped = false;
    check(poll(true) == 0, "an overlay with the keyboard");
    g_steer_gate.Focus(false);
    check(poll() == 0, "focus loss");
    g_steer_gate.Focus(true);
    check(poll() == -32767, "and back");
    keys.ReleaseAll();
    poll();
    larecomp::settings::kb_steer_ramp.value = true;
    keys.Down('A', false);
    const int first = poll();
    check(first <= 0 && first > -32767, "quick steering still ramps");
    keys.Down('D', false);
    check(poll() > 0, "quick steering still lets the later key win");
    std::printf("keyboard_steering_wiring_test input poll: %d failed\n", fails);
    return fails != 0;
}
'''
    return build_and_run(harness + 'namespace {\n' + step + '\n}\n' + tail)


def main():
    native, wheel, device, frame = [(ROOT / name).read_text(encoding='utf-8') for name in (NATIVE, WHEEL, DEVICE, FRAME)]
    release = section(native, 'void NoteSteerRelease(int id) {', '\n}\n') + '\n}\n'
    keyup = section(native, 'case Type::kKeyUp: {', '        case Type::kButtonDown:')
    snapshot = section(native, 'static larecomp::keyboard_steering::SteeringSnapshot SteeringRateSnapshot(', '\nbool GameEntered()')
    replay_reader = section(native, 'bool ReplayPlayback(uint8_t* base) {', '\n}\n') + '\n}\n'
    merge = section(native, 'bool MergeStateAxis(', '\n}  // namespace')
    axis = section(native, 'KeySteerScope::~KeySteerScope() {', '\n}  // namespace larecomp::keyboard')
    scopes = section(wheel, 'larecomp::keyboard::KeySteerOutcome key_outcome;',
                     'larecomp::input::InputActivityScope input_activity(base, user, state, ctx.r3.u64);')
    scopes += '    larecomp::input::InputActivityScope input_activity(base, user, state, ctx.r3.u64);\n'
    owner = section(wheel, 'struct KeyboardSteerOwnerScope {', '\nstruct PadDiagnosticsScope')
    getters = section(device, 'bool SteeringWheelPresent() {', '\nvoid NoteInputFrame()')
    code = section(native, 'thread_local bool g_keyboard_local_control', '\n// sub_822A4B80')
    update = section(frame, 'extern "C" REX_FUNC(rex_sub_822C1FA8) {', '\n}\n') + '\n}\n'
    harness = r'''
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>
#include "mc_engine/input/camera_prompt_core.h"
#include "mc_engine/input/kbm_input.h"
#include "mc_engine/input/mouse_look_core.h"
#include "mc_engine/input/keyboard_steering_policy.h"
using Clock = std::chrono::steady_clock;
using namespace larecomp::keyboard_steering;
bool focused=true, browser=false, overlay=false, readable=true, singleton_readable=true;
uint32_t manager=1000; int warnings=0;
uint32_t car_index=0, car_physics=42, player_physics=42;
uint8_t memory[4096]{};
void NoteSteerRelease(int id);
struct Keys {
    larecomp::kbm::KeyLatch latch;
    mutable bool release_after_held=false;
    void Down(int id, bool repeat) { latch.Down(id, repeat); }
    void Up(int id) { latch.Up(id); }
    bool Held(int id) const {
        const bool held = latch.Held(id);
        if (release_after_held && id == 65) {
            release_after_held = false;
            auto& self = const_cast<Keys&>(*this);
            self.Up(id);
            NoteSteerRelease(id);
        }
        return held;
    }
} g_keys;
struct Gate { bool Focused() { return focused; } int Axis(bool captured) { return focused && !captured ? 12000 : 0; } } g_steer_gate;
std::atomic<bool> g_steer_pressed{true};
std::atomic<bool> g_steer_stopped{false};
std::atomic<uint64_t> g_steer_release_seq{0}, g_steer_poll_seq{0};
std::array<std::atomic<uint64_t>, 4> g_steer_binding_bits{};
std::atomic<bool> g_steer_wheel_allowed{false}, g_steer_fake_wheel{false};
struct Shared { std::atomic<int64_t> steer_sample_ns{0}; std::atomic<int> transmission{0}; } shared;
Shared& S() { return shared; }
uint8_t* GuestBase() { return memory; }
bool replayed_quick=false; int noted_quick=0;
namespace mc::replay_check { void NoteQuickSteer() { ++noted_quick; } bool ReplayedQuickSteer() { return replayed_quick; } }
#define MC_WARN(...) (++warnings)
#define MC_INFO(...) ((void)0)
int64_t SteadyMs() { return 1000; }
bool HeapPtr(uint32_t address) { return address >= 0x40000000u && address < 0xe0000000u; }
namespace larecomp { bool ServerBrowserCapturesInput() { return browser; }
namespace settings { struct Setting { bool value=true; bool Get() { return value; } } keyboard_native, kb_steer_ramp; }
}
namespace mcla::ui { bool OverlayWantsKeyboard() { return overlay; } }
namespace mcla::native_gfx { bool IsGuestRangeReadable(uint32_t address, int) {
    if (address == 0x8286EC70) return singleton_readable;
    if (address == 2620) return false;
    return address != 3620 || readable;
} }
int guest_reads=0, replay_reads=0;
bool lose_focus_on_replay=false, capture_overlay_on_replay=false, release_during_control=false;
uint32_t ReadGuestU32(uint8_t*, uint32_t address) {
    ++guest_reads;
    if (address == 0x8286EC70) {
        ++replay_reads;
        if (lose_focus_on_replay) focused=false;
        if (capture_overlay_on_replay) overlay=true;
        return manager;
    }
    if (address == 0x8288DCF8) return 200;
    if (address == 220) return 300;
    if (address == 308) {
        if (release_during_control) { g_steer_pressed=false; guest_reads=0; }
        return player_physics;
    }
    if (address == 196) return car_index;
    if (address == 152) return car_physics;
    return 0;
}
struct PPCRegister { double f64=1.6; uint32_t u32=0; };
struct Context { PPCRegister r3, f1; uint32_t last_indirect_target=0; };
bool CrashTestGuestAbortDue() { return false; }
namespace rex::ppc {
using GuestFunction = void (*)(Context&, uint8_t*);
GuestFunction ResolveFunction(uint32_t) { return +[](Context&, uint8_t*) {}; }
}
#define REX_FUNC(name) void name(Context& ctx, uint8_t* base)
void KeyboardSteerApproach(PPCRegister&); void KeyboardSteerRise(PPCRegister&); void KeyboardSteerFall(PPCRegister&);
int chosen=0; double result=0; bool local_seen=false;
namespace { extern thread_local bool g_keyboard_local_control; }
void __imp__rex_sub_822A1520(Context&, uint8_t*);
void __imp__rex_sub_822C1FA8(Context&, uint8_t*);
namespace mc::steering_trace {
struct Gate { bool Enabled() { return false; } } gate;
void RampBegin(uint8_t*, uint32_t, double) {} void RampEnd(double) {} void Branch(int, double) {}
void Begin() {} void End(uint8_t*) {}
}
namespace mc::guest_timing { void EnterUpdate() {} void EndUpdate() {} }
namespace larecomp::mouselook { bool MenuDragAxes(int16_t&, int16_t&) { return false; } }
namespace larecomp { int photo_zoom = 0; int MenuMousePhotoZoom(const uint8_t*) { return photo_zoom; } }
std::atomic<int16_t> g_photo_pan_x{0}, g_photo_pan_y{0};
std::atomic<int> g_photo_key_zoom{0};
std::atomic<bool> g_vinyl_edit{false};
std::atomic<int16_t> g_vinyl_x{0}, g_vinyl_y{0};
std::atomic<int> g_air_pitch{0};
std::atomic<int> g_vinyl_height{0};
std::mutex g_vinyl_ls_mutex;
larecomp::prompts::StickPressHold g_vinyl_ls;
std::atomic<int16_t> g_replay_x{0};
std::atomic<int16_t> g_map_pan_x{0}, g_map_pan_y{0};
bool map_listens = false;
bool MapScreenTakesInput() { return map_listens; }
bool g_zoom_trigger_noted = false;
void MenuCam_NoteZoomTrigger(bool held) { g_zoom_trigger_noted = held; }
bool photo_front = false;
bool PhotoSnapShotInFront(const uint8_t*) { return photo_front; }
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
int activity_destroyed=0; uint16_t activity_seen_ry=0xAAAA;
struct PadDiagnosticsScope { PadDiagnosticsScope(uint8_t*,uint32_t,uint32_t,uint64_t&) {} };
namespace mc::cinematic { struct FreecamPadScope { FreecamPadScope(uint8_t*,uint32_t,uint32_t,uint64_t&) {} }; }
namespace larecomp::input {
struct SyntheticPadScope { SyntheticPadScope(uint8_t*,uint32_t,uint32_t,uint64_t&,bool*) {} };
struct InputActivityScope {
    uint8_t* base; uint32_t state;
    InputActivityScope(uint8_t* b,uint32_t,uint32_t s,uint64_t&):base(b),state(s) {}
    ~InputActivityScope() { activity_seen_ry=RdU16(base,state+14); ++activity_destroyed; }
};
}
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
double update_rate=0;
void __imp__rex_sub_822C1FA8(Context&, uint8_t*) { Poll(); update_rate=Run(0); }
bool Axis() {
    memory[9]=memory[10]=0; uint64_t status=0; larecomp::keyboard::KeySteerOutcome outcome{};
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    return outcome.won;
}
int main() {
    int fails=0;
    auto check=[&](bool ok,const char* name) { if (!ok) { std::printf("FAIL %s\n",name); ++fails; } };
    uint64_t status=0; larecomp::keyboard::KeySteerOutcome outcome{};
    larecomp::photo_zoom=1; memory[7]=11; memory[8]=22;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(memory[7]==11 && memory[8]==255,"photo wheel up supplies only right trigger");
    larecomp::photo_zoom=-1; memory[7]=11; memory[8]=22;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(memory[7]==255 && memory[8]==22,"photo wheel down supplies only left trigger");
    memory[7]=11; memory[8]=22;
    { larecomp::keyboard::KeySteerScope scope{memory,1,1,status,&outcome}; }
    check(memory[7]==11 && memory[8]==22,"photo wheel leaves remote player alone");
    larecomp::photo_zoom=0;
    focused=false;
    photo_front=true; g_photo_pan_x=20000; g_photo_pan_y=-20000; g_photo_key_zoom=1;
    memory[7]=11; memory[8]=22; memory[9]=memory[10]=memory[11]=memory[12]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(memory[8]==255 && memory[7]==11 && RdU16(memory,9)==uint16_t(int16_t(20000)) &&
          RdU16(memory,11)==uint16_t(int16_t(-20000)),"photo pan and key zoom inject axes and right trigger");
    g_photo_key_zoom=-1; memory[7]=11; memory[8]=22;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(memory[7]==255 && memory[8]==22,"photo key zoom out injects left trigger only");
    memory[9]=0x75; memory[10]=0x30; g_photo_pan_x=-20000; g_photo_pan_y=32767; g_photo_key_zoom=0;
    memory[11]=0x27; memory[12]=0x10;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(RdU16(memory,9)==30000 && RdU16(memory,11)==32767,"larger pad stick value wins over photo pan");
    photo_front=false; memory[9]=memory[10]=memory[11]=memory[12]=0; memory[7]=11; memory[8]=22;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(RdU16(memory,9)==0 && RdU16(memory,11)==0 && memory[7]==11 && memory[8]==22,"photo pan is gated by photo mode");
    g_photo_pan_x=g_photo_pan_y=0;
    g_vinyl_edit=true; g_vinyl_x=19660; g_vinyl_y=-19660; memory[9]=memory[10]=memory[11]=memory[12]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(RdU16(memory,9)==uint16_t(int16_t(19660)) && RdU16(memory,11)==uint16_t(int16_t(-19660)),"vinyl keys push the left stick");
    g_vinyl_edit=false; memory[9]=memory[10]=memory[11]=memory[12]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(RdU16(memory,9)==0 && RdU16(memory,11)==0,"vinyl keys are gated by the editor");
    g_vinyl_x=g_vinyl_y=0;
    g_air_pitch=1;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(RdU16(memory,11)==32767 && RdU16(memory,9)==0,"the lean in the air pushes the left stick forward");
    g_air_pitch=-1; memory[11]=memory[12]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(RdU16(memory,11)==uint16_t(int16_t(-32767)),"and back");
    g_air_pitch=0; memory[11]=memory[12]=0;
    g_vinyl_height=1; memory[5]=memory[6]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(memory[5]==0 && memory[6]==1,"the camera's height holds d-pad up");
    g_vinyl_height=-1; memory[6]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(memory[6]==2,"and down");
    g_vinyl_height=0; memory[6]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(memory[6]==0,"and nothing without it");
    g_vinyl_ls.Key(true,1); memory[5]=memory[6]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(memory[5]==0 && memory[6]==0x40,"the layer list's key presses the left stick");
    g_vinyl_ls.Drop(); memory[6]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(memory[6]==0,"and lets go");
    g_replay_x=-32767; memory[9]=memory[10]=memory[11]=memory[12]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(RdU16(memory,9)==uint16_t(int16_t(-32767)) && RdU16(memory,11)==0,"the replay page's keys push the stick sideways");
    g_replay_x=0; memory[9]=memory[10]=0;
    map_listens=true; g_map_pan_x=23170; g_map_pan_y=-23170; memory[9]=memory[10]=memory[11]=memory[12]=memory[13]=memory[14]=memory[15]=memory[16]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(RdU16(memory,13)==uint16_t(int16_t(23170)) && RdU16(memory,15)==uint16_t(int16_t(-23170)) && RdU16(memory,9)==0 && RdU16(memory,11)==0,"map pan pushes the right stick only");
    map_listens=false; memory[13]=memory[14]=memory[15]=memory[16]=0;
    { larecomp::keyboard::KeySteerScope scope{memory,0,1,status,&outcome}; }
    check(RdU16(memory,13)==0 && RdU16(memory,15)==0,"map pan is gated by the map taking input");
    g_map_pan_x=g_map_pan_y=0;
    // What runs last on the pad state only notes the zoom triggers: it never writes the right stick.
    status=0; memory[7]=200; memory[8]=0; memory[15]=0x11; memory[16]=0x22; g_zoom_trigger_noted=false;
    larecomp::keyboard::ApplyRoadMouseLookStick(memory,0,1,status);
    check(g_zoom_trigger_noted && RdU16(memory,15)==0x1122,"a held trigger is noted and the right stick is left alone");
    memory[7]=0; larecomp::keyboard::ApplyRoadMouseLookStick(memory,0,1,status);
    check(!g_zoom_trigger_noted,"a released trigger is noted");
    g_zoom_trigger_noted=true; status=0x48F;
    larecomp::keyboard::ApplyRoadMouseLookStick(memory,0,1,status);
    check(!g_zoom_trigger_noted,"a failed pad poll clears the zoom trigger");
    // The real scope declaration block from wheel_fake.cpp: the input activity scope must be destroyed before the pad note runs.
    memory[7]=200; g_zoom_trigger_noted=false; memory[15]=0x11; memory[16]=0x22; status=0; activity_destroyed=0; activity_seen_ry=0xAAAA;
    {
        uint8_t* base=memory; uint32_t user=0, state=1;
        struct Ctx { struct { uint64_t u64; } r3; } ctx; ctx.r3.u64=0;
<SCOPES_TEST>
    }
    check(activity_destroyed==1 && activity_seen_ry==0x1122,"device activity runs before the pad note");
    check(g_zoom_trigger_noted && RdU16(memory,15)==0x1122,"the pad note runs from the wrapper's scope");
    focused=true;
    g_steer_binding_bits[1]=2; g_keys.Down(65,false); frame_source.Begin(); Poll();
    for (int i=0;i<3;++i) check(Run(i)==4096,"each hook applies keyboard rate");
    noted_quick=0; check(Run(0)==4096 && noted_quick==1,"the quick rate is noted for the replay");
    g_steer_pressed=false; noted_quick=0; check(Run(0)==1.6 && noted_quick==0,"the game rate is not noted");
    replayed_quick=true; for (int i=0;i<3;++i) check(Run(i)==4096,"a replay takes the quick rate its race took, no key held");
    car_index=1; check(Run(0)==1.6,"only the player car takes it"); car_index=0; replayed_quick=false;
    g_steer_pressed=true;
    g_keys.release_after_held=true;
    check(Run(0)==1.6 && g_steer_pressed.load(),"key-up after held read cancels ownership by release sequence");
    g_keys.Down(65,false); g_steer_poll_seq=g_steer_release_seq.load();
    Poll(false); check(Run(0)==1.6 && !local_seen,"pad winner");
    Poll(true,true); check(Run(0)==1.6,"synthetic poll");
    Poll(true,false,11999); check(Run(0)==1.6 && !local_seen,"final axis replaced");
    Poll(); Poll(false,false,0,1); check(Run(0)==4096 && local_seen,"remote poll preserves local ownership");
    Poll(); car_index=1; replay_reads=0; check(Run(0)==1.6 && replay_reads==0,"remote index skips replay lookup"); car_index=0;
    player_physics=43; replay_reads=0; check(Run(0)==1.6 && replay_reads==0,"other vehicle skips replay lookup"); player_physics=42;
    focused=false; check(Run(0)==1.6,"focus"); focused=true;
    browser=true; check(Run(0)==1.6,"browser"); browser=false;
    overlay=true; check(Run(0)==1.6,"overlay"); overlay=false;
    g_steer_stopped=true; check(Run(0)==1.6,"menu"); g_steer_stopped=false;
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
    memory[3620]=0x08;
    singleton_readable=false; check(Axis() && Run(0)==4096 && warnings==1,"unreadable singleton warns and permits keyboard"); singleton_readable=true;
    manager=0; check(Axis() && Run(0)==4096 && warnings==1,"missing replay manager permits keyboard without warning");
    memory[2604]=0x08;
    manager=0xfffffff0u; check(Axis() && Run(0)==4096 && warnings==1,"overflowing manager warns before any wrapped read"); manager=1000;
    memory[2604]=0;
    check(!ReplayPlayback(nullptr),"missing guest memory permits keyboard");
    readable=false; check(Axis() && Run(0)==4096 && warnings==1,"unreadable manager warns once and permits keyboard"); readable=true;
    memory[3620]=0;
    overlay=true; check(!Axis(),"overlay gates axis"); overlay=false;
    browser=true; check(!Axis(),"browser gates axis"); browser=false;
    focused=false; guest_reads=0; check(!Axis() && guest_reads==0,"idle steering avoids replay memory reads"); focused=true;
    lose_focus_on_replay=true; check(!Axis(),"focus loss during replay read suppresses stale axis"); lose_focus_on_replay=false; focused=true;
    capture_overlay_on_replay=true; check(!Axis(),"overlay during replay read suppresses stale axis"); capture_overlay_on_replay=false; overlay=false;
    g_keys.Up(65); check(Run(0)==1.6,"held key"); g_keys.Down(65,false);
    release_during_control=true; replay_reads=0;
    check(Run(0)==1.6 && local_seen && guest_reads==0 && replay_reads==0,"release during control read exits before replay read");
    release_during_control=false; g_steer_pressed=true;
    KeyUp(65); g_keys.Down(65,false); check(Run(0)==1.6,"release followed by repress before poll");
    g_steer_poll_seq=g_steer_release_seq.load(); check(Run(0)==4096,"fresh poll after release");
    frame_source.End(); check(Run(0)==1.6,"outside update");
    Context frame_ctx; rex_sub_822C1FA8(frame_ctx,memory);
    check(update_rate==4096,"game update begins frame ownership before polling");
    check(Run(0)==1.6 && !frame_source.MaybeKeyboard(),"game update ends frame ownership");
    std::printf("keyboard_steering_wiring_test: %d failed\n",fails); return fails != 0;
}
'''
    tail = tail.replace('<SCOPES_TEST>', scopes)
    parts = [harness, replay_reader, release, keyup_wrapper, 'namespace larecomp::wheel {\n', getters, '}\n',
             'namespace larecomp::keyboard {\n', snapshot, merge, axis, '}\n', owner, 'namespace {\n', code, update, tail]
    return build_and_run(''.join(parts))


def build_and_run(text):
    with tempfile.TemporaryDirectory() as temp:
        source, exe = Path(temp) / 'wiring.cpp', Path(temp) / 'wiring.exe'
        source.write_text(text, encoding='utf-8', newline='\n')
        compiler = os.environ.get('CXX', 'c++')
        if Path(compiler).name.lower() in ('cl', 'cl.exe', 'clang-cl', 'clang-cl.exe'):
            command = [compiler, '/nologo', '/std:c++20', '/EHsc', '/I' + str(ROOT / 'src'), str(source), '/Fe:' + str(exe)]
        else:
            static = os.name == 'nt' and os.environ.get('LARECOMP_WIRING_MSVC') != '1'
            command = [compiler, '-std=c++20', '-O0', *(['-static'] if static else []), '-I', str(ROOT / 'src'), str(source), '-o', str(exe)]
        subprocess.run(command, check=True)
        return subprocess.run([str(exe)], check=False).returncode


class SteeringWiringTest(unittest.TestCase):
    def test_hooks(self):
        self.assertEqual(main(), 0)

    def test_input_poll(self):
        self.assertEqual(input_poll(), 0)


if __name__ == '__main__':
    unittest.main()
