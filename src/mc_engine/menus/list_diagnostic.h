#pragma once

#include <cstdint>
#include <string>

namespace mcla_menu {
// A row contains both pointers and arbitrary numbers. Only log printable
// text from a readable window, and never pass a guest pointer to the logger.
template <typename ReadWindow>
std::string DiagnosticLabel(uint32_t address, ReadWindow read) {
    constexpr uint32_t limit = 24;
    if (!address || address > UINT32_MAX - (limit - 1)) return {};
    const auto* bytes = read(address, limit);
    if (!bytes) return {};
    std::string text;
    for (uint32_t i = 0; i < limit && bytes[i]; ++i) {
        if (bytes[i] < 0x20 || bytes[i] > 0x7E) return {};
        text += static_cast<char>(bytes[i]);
    }
    return text;
}
}  // namespace mcla_menu
