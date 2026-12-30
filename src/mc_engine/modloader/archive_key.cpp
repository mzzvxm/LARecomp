// Reads the key of the game's archives from default.xex in the player's own copy (aes256.h). Linked into the
// programs that open the game's archives: the game itself and the city and shader pack tools.

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>

#include "aes256.h"
#include "shaderpack/hash.h"
#include "shaderpack/log.h"
#include "shaderpack/xex_image.h"

namespace mc::modloader {
namespace {

namespace sp = larecomp::shaderpack;

constexpr uint32_t kKeyAddress = 0x827D8AC4;  // where the Complete Edition's executable has it
constexpr uint64_t kKeyHash = 0x37E63F214F9262A9ull;  // XXH3-64 of the 32 bytes, to know them again

bool IsTheKey(const uint8_t* bytes) { return sp::Xxh3(bytes, 32) == kKeyHash; }

}  // namespace

bool ReadArchiveKey(const std::filesystem::path& folder, uint8_t key[32]) {
    const std::filesystem::path file = folder / "default.xex";
    std::string why;
    if (sp::ReadXexBytes(file, kKeyAddress, 32, key, &why) && IsTheKey(key)) return true;

    // Another build of the executable may keep it somewhere else.
    sp::XexImage image;
    if (sp::LoadXexImage(file, &image, &why)) {
        for (size_t at = 0; at + 32 <= image.data.size(); at += 4) {
            if (!IsTheKey(image.data.data() + at)) continue;
            std::memcpy(key, image.data.data() + at, 32);
            return true;
        }
        why = file.string() + " doesn't have the key of the game's archives.";
    }
    static std::string last;  // ArchiveKey holds its lock around this function
    if (why != last) SHADERPACK_LOG_ERROR("The game's archives can't be opened: {}", why);
    last = why;
    return false;
}

[[maybe_unused]] const bool g_registered = (SetArchiveKeyReader(&ReadArchiveKey), true);

}  // namespace mc::modloader
