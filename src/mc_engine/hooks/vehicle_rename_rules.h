#pragma once
// What an owned car's name may be. The record keeps it as char[34].

#include <cstring>
#include <string>
#include <string_view>

namespace vehicle_rename {

constexpr size_t kNameBytes = 34;  // with the NUL

inline bool Allowed(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           (c != '\0' && std::strchr(" -_.,'\"!?()#&+/:", c) != nullptr);
}

// Only the allowed characters, no spaces at the ends, cut to the field. Empty
// when nothing is left: the car keeps its name.
inline std::string Clean(std::string_view typed) {
    std::string name;
    for (char c : typed) {
        if (!Allowed(c)) continue;
        if (c == ' ' && name.empty()) continue;
        if (name.size() == kNameBytes - 1) break;
        name.push_back(c);
    }
    while (!name.empty() && name.back() == ' ') name.pop_back();
    return name;
}

}  // namespace vehicle_rename
