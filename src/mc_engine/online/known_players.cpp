#include "known_players.h"

#include <cstddef>
#include <deque>
#include <mutex>
#include <unordered_map>

#include "settings/immortal.h"

namespace larecomp::online {
namespace {

// More than any screen lists; the oldest number goes first.
constexpr size_t kMostPlayers = 2048;

struct Store {
    std::mutex mtx;
    std::unordered_map<uint64_t, KnownPlayer> players;
    std::deque<uint64_t> order;
};
Store& g_store = larecomp::Leak<Store>();

// The entry of `number`, made when it is new. The lock is held.
KnownPlayer& Entry(uint64_t number) {
    const auto [it, added] = g_store.players.try_emplace(number);
    if (added) {
        g_store.order.push_back(number);
        if (g_store.order.size() > kMostPlayers) {
            g_store.players.erase(g_store.order.front());
            g_store.order.pop_front();
        }
    }
    return it->second;
}

}  // namespace

void RememberPlayer(uint64_t number, const std::string& name) {
    if (!number || name.empty()) return;
    std::lock_guard<std::mutex> lk(g_store.mtx);
    Entry(number).name = name;
}

void RememberRide(uint64_t number, const std::string& name, uint32_t ratings, float average) {
    if (!number || name.empty()) return;
    std::lock_guard<std::mutex> lk(g_store.mtx);
    Entry(number) = KnownPlayer{name, ratings, average};
}

bool FindKnownPlayer(uint64_t number, KnownPlayer& out) {
    std::lock_guard<std::mutex> lk(g_store.mtx);
    const auto it = g_store.players.find(number);
    if (it == g_store.players.end()) return false;
    out = it->second;
    return true;
}

}  // namespace larecomp::online
