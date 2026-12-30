#pragma once
// ===========================================================================
// The name of a car model must still be the one it was built with (car_model_name_guard.cpp).
// Pure: no guest, no SDK; car_model_name_guard_test.cpp checks it.
// ===========================================================================
// A car model (mcCarGfxType) keeps a copy of its name, made once when it is built (sub_822E6C18) and freed by its
// destructor (sub_822E6BC0). A crash report showed 0x006AF609 in that pointer as a car was retired, hours into an online
// session: the game gave it to its heap, which owns no such address, and closed. What wrote it is not known.
//
// The pointer each model was built with is remembered and compared, now and then and before the destructor reads it. A
// pointer that changed is reported with the memory around the model, then put back. It is put back only while the old
// block still reads as the name did (a freed block does not: its first word is the free list's); otherwise the model is
// left with no name, which the game's free accepts, so nothing is freed twice.
// ===========================================================================

#include <cstdint>
#include <map>
#include <string>

namespace mcla::hooks::car_model {

inline constexpr uint32_t kVtable = 0x82047EE0;  // mcCarGfxType
inline constexpr uint32_t kName = 8;
inline constexpr uint32_t kBytes = 44;
inline constexpr uint32_t kNameMax = 64;

struct Damage {
  uint32_t model;
  uint32_t built_with;  // the name's address when the model was built
  uint32_t found;       // what the model holds now
  std::string name;
  bool put_back;  // false: the old block no longer holds the name, the model is left without one
};

// `Mem` answers Read8(address), Read32(address) (big-endian) and Write32(address, value). `report(damage)` runs before the
// repair, so that it can still read what was there.
class Names {
 public:
  template <typename Mem>
  void Built(const Mem& mem, uint32_t model) {
    const uint32_t name = mem.Read32(model + kName);
    models_[model] = {name, Text(mem, name)};
  }

  // Before the model's destructor. Returns whether the model had to be repaired.
  template <typename Mem, typename Report>
  bool Destroying(Mem& mem, uint32_t model, Report&& report) {
    const auto it = models_.find(model);
    if (it == models_.end()) return false;
    const bool damaged = Check(mem, it->first, it->second, report);
    models_.erase(it);
    return damaged;
  }

  // Every model still alive. Returns how many had to be repaired.
  template <typename Mem, typename Report>
  int CheckAll(Mem& mem, Report&& report) {
    int damaged = 0;
    for (auto& [model, record] : models_) damaged += Check(mem, model, record, report) ? 1 : 0;
    return damaged;
  }

 private:
  struct Record {
    uint32_t name;
    std::string text;
  };

  template <typename Mem>
  static std::string Text(const Mem& mem, uint32_t address) {
    std::string text;
    if (address == 0) return text;
    for (uint32_t i = 0; i < kNameMax; ++i) {
      const char c = static_cast<char>(mem.Read8(address + i));
      if (c == '\0') break;
      text += c;
    }
    return text;
  }

  template <typename Mem, typename Report>
  static bool Check(Mem& mem, uint32_t model, Record& record, Report&& report) {
    // Not a car model any more: its memory went another way, and what it holds now is somebody else's.
    if (mem.Read32(model) != kVtable) return false;
    const uint32_t found = mem.Read32(model + kName);
    if (found == record.name) return false;
    const bool whole = record.name != 0 && Text(mem, record.name) == record.text;
    report(Damage{model, record.name, found, record.text, whole});
    if (!whole) record.name = 0;
    mem.Write32(model + kName, record.name);
    return true;
  }

  std::map<uint32_t, Record> models_;
};

}  // namespace mcla::hooks::car_model

namespace mcla::hooks {

// Once a frame: looks over the live car models about once a second.
void TickCarModelNameGuard();

}  // namespace mcla::hooks
