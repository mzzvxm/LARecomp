#pragma once
// Which online version this game speaks, chosen once for each connection from the server's range. Pure: the game
// side is online_speak_live.h.
#include <atomic>
#include <mutex>
#include <optional>
#include <string>

#include "online_version.h"

namespace larecomp::online_version {

// The network thread owns the lookup. A worker may only return the result of its own query.
struct VersionLookup {
    uint64_t ticket = 0, request = 0;
    std::string server;
    std::optional<Range> answer;

    uint64_t Begin(uint64_t id, const std::string& destination) {
        request = id;
        server = destination;
        answer.reset();
        return ++ticket;
    }
    void Complete(uint64_t query, Range range) {
        if (query == ticket) answer = range;
    }
};

class VersionChoice {
public:
    // The range of `server` ("host:port"); known=false when the server did not tell it. Returns true when a
    // choice was made or changed. Nothing changes while a session is up: the players in it were told already.
    bool Take(const std::string& server, const Range& range, bool session_up) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_up) return false;
        if (server == server_) {
            if (!range.known) return false;
            // A server may reopen to older games between sessions.
            if (told_ && version_.load() == Spoken(range)) return false;
        }
        const bool fresh = server != server_ || !told_;
        const uint32_t version = Spoken(range);
        server_ = server;
        told_ = range.known;
        const uint32_t before = version_.exchange(version);
        return fresh || before != version;
    }

    // The connection is over: the next one chooses again.
    void Forget() {
        std::lock_guard<std::mutex> lock(mutex_);
        server_.clear();
        told_ = false;
        version_.store(kShared);
    }

    // The shared version until a server says it takes nothing older.
    uint32_t Version() const { return version_.load(); }
    bool VotesEnabled() const { return Version() == kGame; }

private:
    std::mutex mutex_;
    std::string server_;
    bool told_ = false;
    std::atomic<uint32_t> version_{kShared};
};

}  // namespace larecomp::online_version
