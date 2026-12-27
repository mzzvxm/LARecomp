#pragma once
// Decals of cars that came from other players, and the player's own on their way out.
// No SDK, no game: the server is reached through the function it is given.
//
// A car arrives with wire numbers. Each (car, wire) pair gets a shape number of the
// online range, kept while a car wearing it is around; the picture follows when the
// server has answered. What was downloaded lives in a folder of its own and never
// becomes one of the player's decals by itself.

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "decal_format.h"
#include "decal_library.h"
#include "decal_protocol.h"

namespace larecomp::decals {

struct Outgoing {
    uint16_t wire = 0;
    Hash hash{};
    bool known = false;  // false: the picture itself never arrived here
};

class Online {
 public:
    enum class Show { kEveryone, kFriends, kNobody };
    struct Options {
        std::string server;        // who is asked; empty: nobody
        Show show = Show::kEveryone;
        bool keep = true;          // false: what was downloaded goes when the room is left
        uint64_t max_bytes = 250ull << 20;
        bool allow_saving = true;  // said along with the player's own car
        int blocked_every_ms = 30000;  // how often the pictures in sight are asked about
        bool operator==(const Options&) const = default;
    };
    // Sends one request; empty when there was no answer.
    using Send = std::function<std::optional<net::Reply>(const net::Request&)>;
    using Changed = std::function<void(uint32_t index)>;
    using Log = std::function<void(bool warning, const std::string&)>;

    Online(std::filesystem::path cache, PictureStore& own, Send send, Changed changed, Log log);
    ~Online();

    void SetOptions(const Options& options);

    // ---- the game's thread; nothing here waits for the network
    uint32_t Take(const Fingerprint& car, uint16_t wire, int64_t now_ms);
    void Alive(uint32_t index, int64_t now_ms);
    void Friend(uint32_t index);  // worn by a friend's car
    bool Source(uint32_t index, Outgoing& out) const;
    void Publish(const Fingerprint& car, const std::vector<Outgoing>& pictures);
    void RoomLeft();
    void Report(uint32_t index);  // told to the server, and not shown again until the game is restarted

    SharedBytes Tex(uint32_t index);           // null: clear
    SharedBytes Packed(uint32_t index) const;  // null: not here (yet)
    bool SavingAllowed(uint32_t index) const;
    struct State {
        bool here = false;   // the picture is on this machine
        bool gone = false;   // the server will not give it
        bool shown = false;  // the options let it be seen, and it was not reported
        bool reported = false;
        bool blocked = false;  // taken out by whoever runs the server
        bool saving = true;
        Hash hash{};         // zero until its car's sheet was read
    };
    State StateOf(uint32_t index) const;

    uint64_t CacheSize() const { return cache_.Size(); }
    void ClearCache();  // the pictures on cars around now stay

    static constexpr int64_t kGoneMs = 30000;

 private:
    struct Slot {
        bool used = false;
        bool friendly = false;
        Fingerprint car{};
        uint16_t wire = 0;
        int64_t seen_ms = -kGoneMs * 2;
        bool known = false;  // the sheet was read
        bool ready = false;  // the picture is here
        bool dead = false;   // the server will not give it
        bool saving = true;
        Hash hash{};
    };
    struct Wait {
        int tries = 0;
        int64_t next_ms = 0;
    };
    struct Car {
        Sheet sheet;
        int64_t sent_ms = -1;  // when the server had it all
        Wait wait;
    };

    bool Shown(const Slot& s) const;
    PictureStore* StoreOf(const Hash& hash);
    const PictureStore* StoreOf(const Hash& hash) const;
    std::set<Hash> InUse() const;
    void Run();
    // Each does one thing over the network at most; false when there is nothing to do.
    bool StepPublish(std::unique_lock<std::mutex>& lock);
    bool StepSheet(std::unique_lock<std::mutex>& lock);
    bool StepPicture(std::unique_lock<std::mutex>& lock);
    bool StepBlocked(std::unique_lock<std::mutex>& lock);
    bool StepReport(std::unique_lock<std::mutex>& lock);
    void Later(Wait& wait) const;
    void Tidy(std::unique_lock<std::mutex>& lock);

    PictureStore cache_;
    PictureStore& own_;
    const Send send_;
    const Changed changed_;
    const Log log_;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    bool tidy_ = true;
    Options options_;
    std::vector<Slot> slots_;
    std::map<Fingerprint, Wait> sheets_;
    std::map<Hash, Wait> pictures_;
    std::map<Fingerprint, Car> out_;
    std::vector<Hash> reports_;  // to send
    std::set<Hash> reported_;
    std::set<Hash> blocked_;
    int64_t blocked_at_ = 0;  // when to ask again
    std::thread worker_;
};

}  // namespace larecomp::decals
