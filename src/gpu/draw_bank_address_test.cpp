#include "gpu/draw_bank_address.h"
#include "gpu/draw_constant_copy.h"
#include <array>
#include <cstdint>

using namespace mcla::gpu;
int main() {
  std::array<uint8_t, 128> bank{};
  for (unsigned i=0; i<bank.size(); ++i) bank[i] = uint8_t(i * 13 + 1);
  const uint8_t indices[] = {1, 0};
  for (unsigned count = 0; count <= 2; ++count) for (bool check : {false, true}) {
    std::array<uint8_t, 128> old_shadow{}, new_shadow{}, old_record{}, new_record{};
    old_record.fill(0xa5); new_record = old_record;
    CopyChangedConstantBlocks(bank.data(), old_shadow.data(), indices, count, old_record.data());
    unsigned calls = 0;
    const auto* ptr = DrawBankAddress(count, check, [&] { ++calls; return bank.data(); });
    if (calls != unsigned(count != 0 || check)) return 1;
    CopyChangedConstantBlocks(ptr, new_shadow.data(), indices, count, new_record.data());
    unsigned old_hash = 0, new_hash = 0;
    if (check) for (unsigned i=0; i<bank.size(); ++i) { old_hash += bank[i]; new_hash += ptr[i]; }
    if (old_record != new_record || old_shadow != new_shadow || old_hash != new_hash) return 2;
    // A wrong skip when only the diagnostic needs the bank must be detected.
    if (!count && check && (ptr == nullptr || old_hash == 0)) return 3;
  }
}
