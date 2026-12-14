#pragma once

#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace lb {

inline constexpr uint64_t kLegacyLocalXuid = 0xB13EBABEBABEBABEull;

// The SDK still owns the local profile, including when scores belong to an xb.live account.
struct Viewer {
  uint64_t local;
  uint64_t me;
  bool linked;
};

struct Owners {
  std::unordered_map<uint64_t, uint64_t> community;
  // Relay IDs share the account prefix. Only trust IDs seen on a linked board.
  std::unordered_set<uint64_t> accounts;

  uint64_t XuidForOwner(uint64_t owner, Viewer viewer) {
    if (owner == viewer.me) return viewer.local;
    if (viewer.linked) {
      accounts.insert(owner);
      return owner;
    }
    const uint64_t xuid = 0x0009000000000000ull | (owner & 0x0000FFFFFFFFFFFFull);
    community[xuid] = owner;
    return xuid;
  }

  uint64_t OwnerForXuid(uint64_t xuid, Viewer viewer) const {
    if (!xuid) return 0;
    if (xuid == viewer.local || xuid == kLegacyLocalXuid) return viewer.me;
    if (viewer.linked) return xuid == viewer.me || accounts.contains(xuid) ? xuid : 0;
    const auto it = community.find(xuid);
    return it == community.end() ? 0 : it->second;
  }
};

}  // namespace lb
