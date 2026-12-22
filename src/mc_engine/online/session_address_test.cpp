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
    gamer[75] = 1;
    if (refresh()) return 6;
    gamer[75] = presence[75] = 4;
    if (RefreshGamerAddress(gamer.data(), presence.data(), 4)) return 7;

    using Address = std::array<uint8_t, kAddressBytes>;
    const Address relay{10, 0, 0, 2, 10, 0, 0, 2, 0x03, 0xe8};
    const Address offline{127, 0, 0, 1, 127, 0, 0, 1, 0x03, 0xe8};
    auto keep = [](const Address& session, const Address& player) {
        return KeepSessionAddress(session.data(), player.data());
    };
    if (!keep(relay, offline)) return 8;
    Address player = relay;
    player[3] = player[7] = 3;
    if (!keep(relay, player)) return 9;
    player = relay;
    player[9]++;
    if (!keep(relay, player)) return 10;
    player = relay;
    player[10]++;
    if (!keep(relay, player)) return 11;
    if (keep(relay, relay)) return 12;
    if (keep(offline, offline)) return 13;
    player = offline;
    player[8] = 0x2a;
    player[9] = 0xf8;  // 11000
    if (keep(offline, player)) return 14;
    if (keep(offline, relay)) return 15;
    return 0;
}
