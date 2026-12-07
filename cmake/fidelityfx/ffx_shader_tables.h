#pragma once

#include <filesystem>
#include <span>
#include <string_view>

void WriteHeader(const std::filesystem::path& output, std::string_view name,
                 const std::filesystem::path& directory, std::span<char*> flags);
