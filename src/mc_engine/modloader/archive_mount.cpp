#include "archive_mount_internal.h"
#include "mod_paths.h"
#include "modloader.h"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <vector>

namespace mc::modloader {
namespace {

uint32_t LoadBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

void CheckModArchives(uint32_t manager) {
    // The guest keeps the archives in a contiguous array and the mount point's
    // device pointers in search order. Appended archives occupy the last slots.
    constexpr uint32_t kPackfileSize = 1144;
    constexpr uint32_t kMountTable = 0x82860844;
    constexpr uint32_t kMountCount = 0x82860848;
    constexpr uint32_t kMountSize = 276;
    constexpr uint32_t kMountNameRoom = 260;
    constexpr uint32_t kMountDevices = 268;
    constexpr uint32_t kMountDeviceCount = 272;
    constexpr std::string_view kArchiveMount = "a:/archive/";

    std::vector<std::vector<std::string>> origins;
    const uint32_t appended = mount::AppendedOrigins(origins);
    const uint8_t* object = mount::GuestPointer(manager);
    if (!appended || !object) return;
    const uint32_t count = LoadBE32(object + 4);
    const uint32_t packfiles = LoadBE32(object + 8);
    if (!packfiles || appended > count || count > 64) return;
    const uint32_t first = packfiles + (count - appended) * kPackfileSize;

    const uint8_t* count_bytes = mount::GuestPointer(kMountCount);
    const uint8_t* table_bytes = mount::GuestPointer(kMountTable);
    if (!count_bytes || !table_bytes) return;
    const uint32_t mounts = (static_cast<uint32_t>(count_bytes[0]) << 8) | count_bytes[1];
    const uint32_t table = LoadBE32(table_bytes);
    for (uint32_t i = 0; table && i < mounts && i < 256; ++i) {
        const uint8_t* entry = mount::GuestPointer(table + i * kMountSize);
        if (!entry) return;
        const char* name = reinterpret_cast<const char*>(entry);
        if (!EqualsNoCase(std::string_view(name, strnlen(name, kMountNameRoom)), kArchiveMount))
            continue;
        const uint32_t devices = (static_cast<uint32_t>(entry[kMountDeviceCount]) << 8) |
                                 entry[kMountDeviceCount + 1];
        uint8_t* array = mount::GuestPointer(LoadBE32(entry + kMountDevices));
        if (!array || devices > 64) return;
        std::vector<uint8_t> others, ours;
        for (uint32_t n = 0; n < devices; ++n) {
            const uint32_t device = LoadBE32(array + n * 4);
            const bool is_ours = device >= first && device < first + appended * kPackfileSize &&
                                 (device - first) % kPackfileSize == 0;
            if (is_ours) {
                const size_t index = (device - first) / kPackfileSize;
                if (index < origins.size())
                    for (const auto& origin : origins[index]) mount::AcceptOrigin(origin);
            }
            std::vector<uint8_t>& group = is_ours ? ours : others;
            group.insert(group.end(), array + n * 4, array + n * 4 + 4);
        }
        const size_t moved = ours.size() / 4;
        others.insert(others.end(), ours.begin(), ours.end());
        if (std::equal(others.begin(), others.end(), array)) return;
        std::memcpy(array, others.data(), others.size());
        mount::ReportMoved(moved, devices);
        return;
    }
}
}  // namespace

void PromoteModArchives(uint32_t manager) { CheckModArchives(manager); }

}  // namespace mc::modloader
