// The server names the game is about to connect to. The online client gives up on a name that has not answered
// within a second and stays where it was, so the game holds its network reset until the name has, and afterwards
// asks which server the client was really given.
//
// Free of the SDK: the game's one instance is in name_resolver_game.cpp, and the tests make their own.
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>

#include "name_cache.h"

namespace larecomp::online {

class ServerNames {
public:
    using Clock = std::chrono::steady_clock;

    enum class Step {
        kGo,      // there is an address: connect
        kWait,    // the name has not answered yet: ask again later
        kGiveUp,  // it has no address, or took longer than anyone is made to wait
    };

    // limit: how long a switch or a change of server waits for a name. ask: how long the online client's own ask
    // waits for one.
    explicit ServerNames(NameCache::Lookup lookup, std::chrono::milliseconds limit = std::chrono::seconds(5),
                         std::chrono::milliseconds ask = std::chrono::milliseconds(1000))
        : cache_(std::move(lookup), ask), limit_(limit) {}

    // An address written as four numbers, which nothing has to look up.
    static bool IsNumber(const std::string& host) {
        unsigned a = 0, b = 0, c = 0, d = 0;
        char rest = 0;
        return std::sscanf(host.c_str(), "%3u.%3u.%3u.%3u%c", &a, &b, &c, &d, &rest) == 4 && a < 256 && b < 256 &&
               c < 256 && d < 256;
    }

    void Prepare(const std::string& host) {
        if (!host.empty() && !IsNumber(host)) cache_.Prepare(host);
    }

    // The online client's ask. An empty host is this machine, which the client does not ask about.
    bool Resolve(const std::string& host, std::string* number) {
        *number = IsNumber(host) ? host : cache_.Address(host);
        return !number->empty();
    }

    // The client was given this server's address, so it is connecting there.
    void Given(const std::string& host) {
        std::lock_guard<std::mutex> lock(mutex_);
        given_ = host;
    }

    bool ClientOn(const std::string& host) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return host.empty() || host == given_;
    }

    // Never waits. The wait for a name runs from the first ask about it; another name starts its own.
    Step Check(const std::string& host) {
        if (host.empty() || IsNumber(host)) return Step::kGo;
        std::lock_guard<std::mutex> lock(mutex_);
        if (waiting_ != host) {
            waiting_ = host;
            since_ = Clock::now();
        }
        const NameCache::Known known = cache_.Poll(host, since_);
        if (known == NameCache::Known::kAsking && Clock::now() - since_ < limit_) return Step::kWait;
        waiting_.clear();
        return known == NameCache::Known::kReady ? Step::kGo : Step::kGiveUp;
    }

    // Nothing is waiting any more.
    void EndWait() {
        std::lock_guard<std::mutex> lock(mutex_);
        waiting_.clear();
    }

    // The address of a server, waited for. Only for the start of the game, before there is a frame to hold.
    bool Await(const std::string& host, std::string* number) {
        *number = host.empty() || IsNumber(host) ? host : cache_.Await(host, limit_);
        return host.empty() || !number->empty();
    }

private:
    NameCache cache_;
    const std::chrono::milliseconds limit_;
    mutable std::mutex mutex_;
    std::string given_;
    std::string waiting_;
    Clock::time_point since_{};
};

}  // namespace larecomp::online
