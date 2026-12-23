"""Exercise photo prompt selection and the real table update with fake textures."""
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


def compiler_command(compiler, include, source, executable):
    if Path(compiler).name.lower() in ('cl.exe', 'clang-cl.exe'):
        return [compiler, '/nologo', '/std:c++20', '/EHsc', '/I' + str(include), str(source), '/Fe:' + str(executable)]
    return [compiler, '-std=c++20', *(['-static'] if os.name == 'nt' else []),
            '-I', str(include), str(source), '-o', str(executable)]


class PhotoPromptTest(unittest.TestCase):
    def test_msvc_command(self):
        command = compiler_command('cl.exe', Path('include'), Path('source.cpp'), Path('test.exe'))
        self.assertIn('/std:c++20', command)
        self.assertIn('/Fe:test.exe', command)
        self.assertNotIn('-static', command)

    def test_wiring(self):
        root = Path(__file__).resolve().parents[1]
        compiler = os.environ.get('CXX') or shutil.which('c++')
        self.assertIsNotNone(compiler, 'set CXX to a C++20 compiler')
        assert compiler is not None
        keyboard_path = Path(os.environ.get('PHOTO_PROMPT_KEYBOARD', root / 'src/mc_engine/keyboard_native.cpp'))
        photo_path = Path(os.environ.get('PHOTO_PROMPT_PHOTO', root / 'src/mc_engine/hooks/photo_still.cpp'))
        keyboard = keyboard_path.read_text(encoding='utf-8')
        photo = photo_path.read_text(encoding='utf-8')
        icon = function(keyboard, 'uint32_t PhotoCameraIcon(uint8_t* b, bool photo)')
        zoom = function(keyboard, 'uint32_t PhotoZoomIcon()')
        pan = function(keyboard, 'uint32_t PhotoPanIcon()')
        update = function(photo, 'bool UpdateCameraPrompt(uint8_t* base, bool photo)')
        prompts = function(photo, 'void PhotoStillPrompts(PPCContext& ctx, uint8_t* base)')
        tick = function(photo, 'void PhotoStillTick(PPCContext& ctx, uint8_t* base)')
        program = r'''
#include <chrono>
#include <cstring>
#include <string>
#include <unordered_map>
#include "mc_engine/input/camera_prompt_core.h"
#include "mc_engine/input/prompt_glyphs.h"
using larecomp::prompts::Art;
using larecomp::prompts::ArtKind;
struct Texture { Art art; };
std::unordered_map<std::string, Texture> g_glyph_tex;
std::string g_slot_key[4];
larecomp::prompts::PhotoMouseSlot g_photo_mouse_slot;
uint32_t g_photo_zoom_icon = 0;
uint32_t g_photo_pan_icon = 0;
bool paint_ok = true;
void PaintGlyph(uint8_t*, const char* name, const Art& art) {
  if (paint_ok) g_glyph_tex[name].art = art;
}
namespace larecomp::input {
InputDevice device = InputDevice::Pad;
InputDevice ActiveInput() { return device; }
}
namespace larecomp::settings {
struct Setting { bool value = true; bool Get() const { return value; } } mouse_menu_drag;
struct NativeSetting { bool value = true; bool Get() const { return value; } } keyboard_native;
}
void RepaintPrompts(uint8_t*) {
  g_glyph_tex["shared_10.dds"].art = {ArtKind::KeyCap, "E"};
  g_glyph_tex["shared_41.dds"].art = {ArtKind::KeyCap, "E"};
  g_glyph_tex["shared_1.dds"].art = {ArtKind::KeyCap, "Q"};
  g_glyph_tex["shared_12.dds"].art = {ArtKind::KeyCap, "Q"};
  g_glyph_tex["shared_43.dds"].art = {ArtKind::KeyCap, "PageUp"};
  g_glyph_tex["shared_48.dds"].art = {ArtKind::KeyCap, "PageUp"};
}
namespace larecomp::keyboard {
''' + icon + '\n' + zoom + '\n' + pan + r'''
}
uint32_t g_guest = 100;
uint32_t g_photo_widget = 0;
bool g_has_export = false;
constexpr uint32_t kPhotoPrompts = 32, kPhotoPromptCount = 6, kIconX = 3;
uint32_t last_address = 0, last_icon = 0;
void WriteGuestU32(uint8_t* b, uint32_t address, uint32_t value) {
  last_address = address; last_icon = value;
  b[address] = uint8_t(value >> 24); b[address + 1] = uint8_t(value >> 16);
  b[address + 2] = uint8_t(value >> 8); b[address + 3] = uint8_t(value);
}
uint32_t ReadGuestU32(const uint8_t* b, uint32_t address) {
  return (uint32_t(b[address]) << 24) | (uint32_t(b[address + 1]) << 16) |
         (uint32_t(b[address + 2]) << 8) | b[address + 3];
}
''' + update + r'''
union Register { uint64_t u64 = 0; uint32_t u32; };
struct PPCContext { Register r3, r4, r5; };
int refresh_count = 0;
uint32_t refresh_widget = 0, refresh_pairs = 0, refresh_entries = 0;
void __imp__rex_sub_8262FFE0(PPCContext& ctx, uint8_t*) {
  ++refresh_count; refresh_widget = ctx.r3.u32; refresh_pairs = ctx.r4.u32; refresh_entries = ctx.r5.u32;
}
bool available = true;
bool Available() { return available; }
namespace larecomp::guest {
struct Memory { uint32_t SystemHeapAlloc(int, int) { return 100; } };
Memory* AddressSpace() { static Memory memory; return &memory; }
}
namespace mcla_menu { void SetGameText(const char*, const char*) {} }
struct Text { const char* button = "export"; };
Text TextFor(uint8_t*) { return {}; }
''' + prompts + r'''
bool snapshot = true, snapshot_exists = true;
bool PhotoSnapShotInFront(uint8_t*) { return snapshot; }
bool PhotoSnapShotActive(uint8_t*) { return snapshot_exists; }
enum class Phase { kIdle, kSettling, kCapturing };
Phase g_phase = Phase::kIdle;
std::string g_notice;
int g_settle = 0;
uint64_t g_still_id = 0;
std::chrono::steady_clock::time_point g_since;
constexpr auto kCaptureTimeout = std::chrono::seconds(10);
void ShowNotice(uint8_t*, const std::string&) {}
std::string NewPhotoPath() { return {}; }
void Finish(uint8_t*, const std::string&) {}
#define LARECOMP_APP_WARN(...) ((void)0)
#define LARECOMP_APP_INFO(...) ((void)0)
namespace mc::cinematic {
struct StillRequest { uint64_t id; std::string path; };
struct StillResult { bool ok; int width, height; std::string path, error; };
bool CaptureStillRequest(const StillRequest&, std::string*) { return false; }
bool CaptureStillPoll(uint64_t, StillResult*) { return false; }
}
''' + tick + r'''
int main() {
  using namespace larecomp::input;
  uint8_t bytes[512] = {};
  uint8_t* b = bytes;
  g_slot_key[3] = "E"; RepaintPrompts(b);
  WriteGuestU32(b, kPhotoPrompts + 32, 27);
  WriteGuestU32(b, kPhotoPrompts + 40, 40);
  UpdateCameraPrompt(b, true);
  if (ReadGuestU32(b, 140) != 15 || ReadGuestU32(b, 148) != 27 || ReadGuestU32(b, 156) != 40) return 1;
  device = InputDevice::KeyboardMouse;
  UpdateCameraPrompt(b, true);
  if (ReadGuestU32(b, 148) != 6 || g_glyph_tex["shared_1.dds"].art.id != "mouse_wheel") return 20;
  if (ReadGuestU32(b, 140) != 5 || g_glyph_tex["shared_10.dds"].art.id != "mouse_drag" ||
      g_glyph_tex["shared_41.dds"].art.id != "mouse_drag" || g_glyph_tex["shared_12.dds"].art.id != "mouse_wheel") return 2;
  if (ReadGuestU32(b, 156) != 7 || g_glyph_tex["shared_43.dds"].art.id != "arrow_keys:w,a,s,d" ||
      g_glyph_tex["shared_48.dds"].art.id != "arrow_keys:w,a,s,d") return 27;
  larecomp::settings::keyboard_native.value = false;
  UpdateCameraPrompt(b, true);
  if (ReadGuestU32(b, 156) != 40) return 28;
  larecomp::settings::keyboard_native.value = true;
  UpdateCameraPrompt(b, true);
  g_has_export = true;
  UpdateCameraPrompt(b, true);
  if (ReadGuestU32(b, 148) != 5 || ReadGuestU32(b, 156) != 6 || ReadGuestU32(b, 164) != 7) return 3;
  device = InputDevice::Pad;
  UpdateCameraPrompt(b, true);
  if (ReadGuestU32(b, 148) != 15 || ReadGuestU32(b, 156) != 27 ||
      g_glyph_tex["shared_10.dds"].art.id != "E" || g_glyph_tex["shared_1.dds"].art.id != "Q" ||
      g_glyph_tex["shared_43.dds"].art.id != "PageUp") return 4;
  device = InputDevice::KeyboardMouse;
  g_glyph_tex.erase("shared_12.dds"); UpdateCameraPrompt(b, true);
  if (ReadGuestU32(b, 148) != 15 || ReadGuestU32(b, 156) != 27 || ReadGuestU32(b, 164) != 40) return 5;
  RepaintPrompts(b); UpdateCameraPrompt(b, true);
  larecomp::settings::mouse_menu_drag.value = false;
  UpdateCameraPrompt(b, true);
  if (ReadGuestU32(b, 148) != 15 || ReadGuestU32(b, 156) != 6 || g_glyph_tex["shared_10.dds"].art.id != "E") return 6;
  larecomp::settings::mouse_menu_drag.value = true;
  UpdateCameraPrompt(b, true);
  last_address = 0; UpdateCameraPrompt(b, false);
  if (last_address != 0 || g_glyph_tex["shared_10.dds"].art.id != "E" ||
      g_glyph_tex["shared_1.dds"].art.id != "Q") return 7;
  paint_ok = false; UpdateCameraPrompt(b, true);
  if (ReadGuestU32(b, 148) != 15 || ReadGuestU32(b, 156) != 27) return 21;
  paint_ok = true;
  for (uint32_t i = 0; i < 48; ++i) b[kPhotoPrompts + i] = uint8_t(i + 1);
  PPCContext ctx;
  ctx.r3.u64 = 200;
  ctx.r4.u64 = kPhotoPrompts; ctx.r5.u64 = kPhotoPromptCount;
  PhotoStillPrompts(ctx, b);
  if (ctx.r4.u32 != 116 || ctx.r5.u32 != 7 || ReadGuestU32(b, 148) != 5 || ReadGuestU32(b, 156) != 6 ||
      std::memcmp(b + 116, b + kPhotoPrompts, 8) ||
      std::memcmp(b + 132, b + kPhotoPrompts + 8, 16)) return 8;
  available = false;
  ctx.r4.u64 = kPhotoPrompts; ctx.r5.u64 = kPhotoPromptCount;
  PhotoStillPrompts(ctx, b);
  if (ctx.r4.u32 != 116 || ctx.r5.u32 != 6 || ReadGuestU32(b, 140) != 5 || ReadGuestU32(b, 148) != 6 ||
      ReadGuestU32(b, 156) != 7 || std::memcmp(b + 116, b + kPhotoPrompts, 24)) return 9;
  last_address = 0; ctx.r4.u64 = 999; ctx.r5.u64 = 6;
  PhotoStillPrompts(ctx, b);
  if (last_address || ctx.r4.u32 != 999 || ctx.r5.u32 != 6) return 10;
  device = InputDevice::Pad;
  PhotoStillTick(ctx, b);
  if (ReadGuestU32(b, 140) != 15 || ReadGuestU32(b, 148) != ReadGuestU32(b, kPhotoPrompts + 32) || refresh_count != 1 ||
      ReadGuestU32(b, 156) != ReadGuestU32(b, kPhotoPrompts + 40) || refresh_widget != 200 || refresh_pairs != 116 || refresh_entries != 6 ||
      ctx.r3.u32 != 200 || ctx.r4.u32 != 999 || ctx.r5.u32 != 6) return 11;
  PhotoStillTick(ctx, b);
  if (refresh_count != 1) return 14;
  device = InputDevice::KeyboardMouse;
  PhotoStillTick(ctx, b);
  if (ReadGuestU32(b, 140) != 5 || ReadGuestU32(b, 148) != 6 || ReadGuestU32(b, 156) != 7 || refresh_count != 2) return 12;
  snapshot = false; last_address = 0;
  PhotoStillTick(ctx, b);
  if (g_photo_widget != 200) return 25;
  snapshot = true; device = InputDevice::Pad;
  PhotoStillTick(ctx, b);
  if (refresh_count != 3 || refresh_widget != 200) return 26;
  snapshot = false; snapshot_exists = false; last_address = 0;
  PhotoStillTick(ctx, b);
  if (last_address || g_glyph_tex["shared_10.dds"].art.id != "E") return 13;
  if (g_photo_widget != 0) return 22;
  snapshot = true; snapshot_exists = true; device = InputDevice::Pad;
  PhotoStillTick(ctx, b);
  if (refresh_count != 3) return 23;
  ctx.r3.u64 = 300; ctx.r4.u64 = kPhotoPrompts; ctx.r5.u64 = kPhotoPromptCount;
  PhotoStillPrompts(ctx, b);
  device = InputDevice::KeyboardMouse;
  PhotoStillTick(ctx, b);
  if (refresh_count != 4 || refresh_widget != 300) return 24;
  return 0;
}
'''
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            src = temp / 'photo_prompt.cpp'
            src.write_text(program, encoding='utf-8', newline='\n')
            exe = temp / ('photo_prompt.exe' if os.name == 'nt' else 'photo_prompt')
            command = compiler_command(compiler, root / 'src', src, exe)
            subprocess.run(command, cwd=temp, check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    unittest.main()
