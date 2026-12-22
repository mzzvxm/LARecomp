#include "session_address.h"

int main() {
    using larecomp::online::KeepSessionAddress;
    constexpr uint32_t loopback = 0x7F000001u;
    constexpr uint32_t relay = 0x0A000702u;
    if (!KeepSessionAddress(relay, loopback)) return 1;
    if (KeepSessionAddress(relay, relay)) return 2;
    if (KeepSessionAddress(loopback, loopback)) return 3;
    if (KeepSessionAddress(0, loopback)) return 4;
    if (KeepSessionAddress(relay, 0x0A000001u)) return 5;
    if (KeepSessionAddress(0xC0A80002u, loopback)) return 6;
    return 0;
}
