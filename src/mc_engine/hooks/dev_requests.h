#pragma once

#include <map>
#include <string>

namespace mc {
class DevRequests {
 public:
    void Queue(const std::string& name, const std::string& value) {
        pending_[name] = value.empty() ? "1" : value;
    }

    std::string Take(const char* name) {
        const auto it = pending_.find(name);
        if (it == pending_.end()) return {};
        return pending_.extract(it).mapped();
    }

    bool Empty() const { return pending_.empty(); }
    const auto& Pending() const { return pending_; }

 private:
    std::map<std::string, std::string, std::less<>> pending_;
};
}  // namespace mc
