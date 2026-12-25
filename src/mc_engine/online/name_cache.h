// Server names looked up on a thread of their own, for a caller that must not wait for a name server: the game's
// thread, which the online client connects on.
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace larecomp::online {

class NameCache {
public:
    // The IPv4 addresses of a name as dotted numbers, empty when it has none. It may take as long as it likes:
    // it only ever runs on the cache's own threads, and may outlive the cache.
    using Lookup = std::function<std::vector<std::string>(const std::string&)>;

    // limit: how long after a lookup started a caller still waits for it. age: how old an answer may get before
    // it is looked up again, which never makes a caller wait.
    explicit NameCache(Lookup lookup, std::chrono::milliseconds limit = std::chrono::milliseconds(1000),
                       std::chrono::milliseconds age = std::chrono::seconds(60))
        : state_(std::make_shared<State>()), limit_(limit), age_(age) {
        state_->lookup = std::move(lookup);
    }

    // The name's address, or nothing while it is not known: not looked up yet, or without an address.
    std::string Address(const std::string& name) {
        std::unique_lock<std::mutex> lock(state_->mutex);
        Entry& entry = state_->entries[name];
        if (!entry.address.empty()) {
            if (Clock::now() - entry.answered >= age_) Start(name, entry);
            return entry.address;
        }
        Start(name, entry);
        state_->changed.wait_until(lock, entry.started + limit_, [&] { return !entry.running; });
        return entry.address;
    }

    enum class Known { kReady, kAsking, kNone };

    // Never waits. kNone when a lookup made since `since` found nothing.
    Known Poll(const std::string& name, std::chrono::steady_clock::time_point since) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        Entry& entry = state_->entries[name];
        if (!entry.address.empty()) {
            if (Clock::now() - entry.answered >= age_) Start(name, entry);
            return Known::kReady;
        }
        if (!entry.running && (entry.started == Clock::time_point{} || entry.started < since)) Start(name, entry);
        return entry.running ? Known::kAsking : Known::kNone;
    }

    // The name's address, waiting up to `limit` from now for a lookup that has not answered.
    std::string Await(const std::string& name, std::chrono::milliseconds limit) {
        std::unique_lock<std::mutex> lock(state_->mutex);
        Entry& entry = state_->entries[name];
        if (entry.address.empty()) {
            Start(name, entry);
            state_->changed.wait_for(lock, limit, [&] { return !entry.running; });
        }
        return entry.address;
    }

    // Looks the name up ahead of the first caller.
    void Prepare(const std::string& name) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        Entry& entry = state_->entries[name];
        if (entry.address.empty() || Clock::now() - entry.answered >= age_) Start(name, entry);
    }

private:
    using Clock = std::chrono::steady_clock;

    struct Entry {
        std::string address;  // the last answer there was: a name server that stops answering does not take it away
        Clock::time_point started{};
        Clock::time_point answered{};
        bool running = false;
    };

    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        std::map<std::string, Entry> entries;  // entries are never removed, so a reference to one stays good
        Lookup lookup;
    };

    // With the lock held.
    void Start(const std::string& name, Entry& entry) {
        if (entry.running) return;
        entry.running = true;
        entry.started = Clock::now();
        std::thread([state = state_, name] {
            const std::vector<std::string> found = state->lookup(name);
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                Entry& done = state->entries[name];
                if (!found.empty()) done.address = found.front();
                done.answered = Clock::now();
                done.running = false;
            }
            state->changed.notify_all();
        }).detach();
    }

    std::shared_ptr<State> state_;
    std::chrono::milliseconds limit_;
    std::chrono::milliseconds age_;
};

}  // namespace larecomp::online
