// The rule of the police car sound guard (police_sound_guard.h), without the game.
#include "police_sound_guard.h"

#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  }
}

}  // namespace

int main() {
  using mcla::hooks::PoliceCarHasNoSoundSource;
  std::vector<uint8_t> memory(0x20000, 0);
  const uint8_t* base = memory.data();
  const uint32_t instance = 0x10100;

  Check(PoliceCarHasNoSoundSource(base, 0), "no instance: the crash's case");
  Check(PoliceCarHasNoSoundSource(base, 0xFFFF), "a value in the never-mapped first 64 KB is no instance");
  Check(PoliceCarHasNoSoundSource(base, 0xFFFFFFF0u), "an instance whose word would leave the address space is none");
  Check(PoliceCarHasNoSoundSource(nullptr, instance), "no guest memory: skip");
  Check(PoliceCarHasNoSoundSource(base, instance), "an instance whose word at +0x10 is 0");
  // Each byte of the big-endian word counts.
  for (uint32_t byte = 0; byte < 4; ++byte) {
    memory[instance + 16 + byte] = 1;
    Check(!PoliceCarHasNoSoundSource(base, instance), "an instance with something at +0x10 plays the sound");
    memory[instance + 16 + byte] = 0;
  }
  // Its neighbours do not.
  memory[instance + 15] = 1;
  memory[instance + 20] = 1;
  Check(PoliceCarHasNoSoundSource(base, instance), "only the word at +0x10 is read");

  if (g_failures == 0) std::printf("police_sound_guard_test: passed\n");
  return g_failures == 0 ? 0 : 1;
}
