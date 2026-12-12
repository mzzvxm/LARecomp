#pragma once

#include <cstdint>
#include <unordered_map>

namespace lb {

inline constexpr uint64_t kLegacyLocalXuid = 0xB13EBABEBABEBABEull;

// The SDK still owns the local profile, including when scores belong to an xb.live account.
struct Owners {
  std::unordered_map<uint64_t, uint64_t> community;

  uint64_t XuidForOwner(uint64_t owner, uint64_t local, uint64_t me, bool linked) {
    if (owner == me) return local;
    if (linked) return owner;
    const uint64_t xuid = 0x0009000000000000ull | (owner & 0x0000FFFFFFFFFFFFull);
    community[xuid] = owner;
    return xuid;
  }

  uint64_t OwnerForXuid(uint64_t xuid, uint64_t local, uint64_t me, bool linked) const {
    if (!xuid) return 0;
    if (xuid == local || xuid == kLegacyLocalXuid) return me;
    if (linked) return xuid;
    const auto it = community.find(xuid);
    return it == community.end() ? 0 : it->second;
  }
};

}  // namespace lb
