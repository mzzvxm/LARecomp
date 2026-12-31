// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Buying a copy of another player's car while in a room with them, the game's
// side (protocol/car_market_protocol.h has the exchange with the relay). The
// price, the reward and what the copy loses are Rate My Ride's own.
//
// The list of players of the pause map and the ROOM tab (F6) show it.
//

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace larecomp::car_market {

enum class Block : uint8_t {
    kNone,
    kReading,   // the car is not here yet
    kUnknown,   // a car this game does not have
    kDownload,  // of a downloadable pack that is not installed
    kLocked,    // not unlocked in the career
    kFull,      // no room in the garage
    kMoney,
};

struct Item {
    uint64_t car = 0;
    int32_t price = 0;  // 0 while kReading or kUnknown
    Block block = Block::kReading;
};

// What a screen that shows cars for sale calls every frame. Any thread.
void Shown();

// The car this player of the room sells to me; none when not for sale. Any thread.
std::optional<Item> ForSale(uint32_t vip);

// Buys that very car. What came of it shows in the online pop-up and in Said(). Any thread.
void Buy(uint32_t vip, uint64_t car);
bool Busy();
std::string Said();
void ClearSaid();

// "$145,000", and why a car cannot be bought.
std::string Money(int32_t amount);
const char* Why(Block block);

// A message of type vote::kFromRelay that is ours. The SDK's receive thread.
void OnTitleMessage(const uint8_t* body, size_t len);

// The car another player sent, before the game reads it, and the one it sends of its own. Net update.
void CarReceived(uint32_t description);
void CarSent(uint32_t description, uint32_t car);

// The game's thread, every frame.
void GuestTick();

}  // namespace larecomp::car_market
