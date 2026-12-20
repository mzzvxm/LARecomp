#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mc::modloader::mount {

// The host supplies guest memory and the sources attached to the appended list.
uint8_t* GuestPointer(uint32_t address);
uint32_t AppendedOrigins(std::vector<std::vector<std::string>>& origins);
void AcceptOrigin(std::string_view origin);
void ReportMoved(size_t moved, size_t total);

}  // namespace mc::modloader::mount
