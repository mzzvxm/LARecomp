#pragma once

#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace larecomp::keyboard_menu {

struct RestartWatch {
    std::string cvar;
    std::string orig;
    std::string asked;
};

// The menu and the close/save threads can both record settings.
class RestartWatches {
public:
    template <typename F> decltype(auto) With(F&& f) {
        std::lock_guard lock(mutex_);
        return std::forward<F>(f)(watches_);
    }

    template <typename Get> void Note(const char* name, Get&& get) {
        With([&](auto& watches) {
            for (const auto& w : watches) if (w.cvar == name) return;
            const std::string now = get(name);
            watches.push_back({name, now, now});
        });
    }

private:
    std::mutex mutex_;
    std::vector<RestartWatch> watches_;
};

}  // namespace larecomp::keyboard_menu
