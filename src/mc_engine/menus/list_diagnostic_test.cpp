#include "list_diagnostic.h"

#include <array>

int main() {
    std::array<uint8_t, 24> page{};
    unsigned calls = 0;
    auto read = [&](uint32_t address, uint32_t size) -> const uint8_t* {
        ++calls;
        return address == 0xB0000000 && size == page.size() ? page.data() : nullptr;
    };
    using mcla_menu::DiagnosticLabel;
    if (!DiagnosticLabel(0, read).empty() || !DiagnosticLabel(UINT32_MAX, read).empty() || calls) return 1;
    if (!DiagnosticLabel(0xFFFFFFFFu - 22, read).empty() || calls) return 2;
    if (!DiagnosticLabel(0xCDCDCDCD, read).empty() ||
        !DiagnosticLabel(0xB0000001, read).empty() || calls != 2) return 3;
    page.fill('A');
    if (DiagnosticLabel(0xB0000000, read) != std::string(24, 'A')) return 4;
    page[3] = 0;
    page[4] = 0xFF;
    if (DiagnosticLabel(0xB0000000, read) != "AAA") return 5;
    page[2] = 0x1F;
    if (!DiagnosticLabel(0xB0000000, read).empty()) return 6;
    page[2] = 0x80;
    if (!DiagnosticLabel(0xB0000000, read).empty()) return 7;
}
