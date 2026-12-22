#include "session_address.h"

#include <array>

int main() {
    using namespace larecomp::online;
    using Record = std::array<uint8_t, 96>;
    Record gamer{}, presence{};
    gamer[92] = presence[92] = 0x80;
    gamer[36] = 7;
    gamer[75] = presence[75] = 2;
    auto refresh = [&] { return RefreshGamerAddress(gamer.data(), presence.data(), 2); };

    // Offline, relay A, relay B, offline again and back online. Each byte
    // of the address matters even if two relays assigned the same IP.
    for (uint8_t first : {127, 10, 10, 127, 10}) {
        presence[0] = first;
        presence[3] = first == 127 ? 1 : (gamer[3] == 2 ? 3 : 2);
        presence[35]++;
        if (SameAddress(gamer.data(), presence.data()) || !refresh()) return 1;
        if (gamer[36] != 7 || !SameAddress(gamer.data(), presence.data()) || refresh()) return 2;
    }
    for (unsigned i = 0; i < kAddressBytes; ++i) {
        presence[i] ^= 1;
        if (!refresh() || gamer[i] != presence[i]) return 3;
    }
    presence[0] = 127;
    for (unsigned i : {72u, 73u, 74u, 75u, 92u}) {
        presence[i] ^= i == 92 ? 0x80 : 1;
        if (refresh()) return 4;
        presence[i] = gamer[i];
    }
    gamer[92] = 0;
    if (refresh()) return 5;
    gamer[92] = 0x80;
    if (RefreshGamerAddress(gamer.data(), presence.data(), 4)) return 6;
    return 0;
}
