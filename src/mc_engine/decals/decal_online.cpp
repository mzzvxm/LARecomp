#include "decal_online.h"

#include <algorithm>
#include <chrono>

namespace larecomp::decals {

namespace {

int64_t SteadyMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// A sheet is published as the car leaves, so the first miss is only a race.
constexpr int64_t kWaits[] = {2000, 4000, 8000, 15000, 30000, 60000};
// The server drops what nobody asked for in a long time: say it again now and then.
constexpr int64_t kPublishAgainMs = 10 * 60 * 1000;
// Between two pictures, so a full room does not use up the address's share at once.
constexpr auto kPutPause = std::chrono::milliseconds(700);
constexpr auto kGetPause = std::chrono::milliseconds(150);

}  // namespace

Online::Online(std::filesystem::path cache, PictureStore& own, Send send, Changed changed, Log log)
    : cache_(std::move(cache)),
      own_(own),
      send_(std::move(send)),
      changed_(std::move(changed)),
      log_(std::move(log)),
      slots_(kOnlineCount) {
    worker_ = std::thread([this] { Run(); });
}

Online::~Online() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void Online::SetOptions(const Options& options) {
    std::vector<uint32_t> changed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (options == options_) return;
        std::vector<bool> before;
        for (const Slot& s : slots_) before.push_back(Shown(s));
        if (options.server != options_.server) {
            // Another server: it has not heard of anything yet, and may know what the last did not.
            for (auto& [car, c] : out_) c.sent_ms = -1, c.wait = {};
            for (auto& [car, w] : sheets_) w = {};
            for (auto& [hash, w] : pictures_) w = {};
            for (Slot& s : slots_) {
                if (!s.dead) continue;
                s.dead = false;
                if (s.known) pictures_.try_emplace(s.hash);
                else sheets_.try_emplace(s.car);
            }
        }
        options_ = options;
        blocked_at_ = 0;
        for (uint32_t i = 0; i < kOnlineCount; ++i)
            if (before[i] != Shown(slots_[i])) changed.push_back(kOnlineFirst + i);
        tidy_ = true;
    }
    for (const uint32_t index : changed) changed_(index);
    wake_.notify_all();
}

bool Online::Shown(const Slot& s) const {
    if (s.known && (reported_.contains(s.hash) || blocked_.contains(s.hash))) return false;
    return s.used && (options_.show == Show::kEveryone || (options_.show == Show::kFriends && s.friendly));
}

PictureStore* Online::StoreOf(const Hash& hash) {
    return own_.Has(hash) ? &own_ : cache_.Has(hash) ? &cache_ : nullptr;
}
const PictureStore* Online::StoreOf(const Hash& hash) const {
    return own_.Has(hash) ? &own_ : cache_.Has(hash) ? &cache_ : nullptr;
}

uint32_t Online::Take(const Fingerprint& car, uint16_t wire, int64_t now_ms) {
    uint32_t index = kBlankIndex;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Slot* pick = nullptr;
        for (Slot& s : slots_) {
            if (s.used && s.wire == wire && s.car == car) {
                s.seen_ms = now_ms;
                return kOnlineFirst + uint32_t(&s - slots_.data());
            }
            // Unused ones too: a save may still name a number from another day.
            if (s.seen_ms + kGoneMs < now_ms && (!pick || s.seen_ms < pick->seen_ms)) pick = &s;
        }
        if (!pick) return kBlankIndex;
        *pick = Slot{};
        pick->used = true;
        pick->car = car;
        pick->wire = wire;
        pick->seen_ms = now_ms;
        // Another decal of this car may have brought the sheet already.
        for (const Slot& s : slots_)
            if (&s != pick && s.used && s.known && s.car == car) sheets_.erase(car);
        sheets_.try_emplace(car);
        index = kOnlineFirst + uint32_t(pick - slots_.data());
    }
    changed_(index);
    wake_.notify_all();
    return index;
}

void Online::Alive(uint32_t index, int64_t now_ms) {
    if (!IsOnlineIndex(index)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    slots_[index - kOnlineFirst].seen_ms = now_ms;
}

void Online::Friend(uint32_t index) {
    if (!IsOnlineIndex(index)) return;
    bool shown = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Slot& s = slots_[index - kOnlineFirst];
        if (!s.used || s.friendly) return;
        const bool before = Shown(s);
        s.friendly = true;
        shown = !before && Shown(s);
    }
    if (!shown) return;
    changed_(index);
    wake_.notify_all();
}

bool Online::Source(uint32_t index, Outgoing& out) const {
    if (!IsOnlineIndex(index)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    const Slot& s = slots_[index - kOnlineFirst];
    if (!s.used) return false;
    out = {s.wire, s.hash, s.known};
    return true;
}

SharedBytes Online::Tex(uint32_t index) {
    Hash hash;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!IsOnlineIndex(index)) return nullptr;
        const Slot& s = slots_[index - kOnlineFirst];
        if (!Shown(s) || !s.ready) return nullptr;
        hash = s.hash;
    }
    PictureStore* store = StoreOf(hash);
    return store ? store->Tex(hash) : nullptr;
}

SharedBytes Online::Packed(uint32_t index) const {
    Hash hash;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!IsOnlineIndex(index)) return nullptr;
        const Slot& s = slots_[index - kOnlineFirst];
        if (!s.used || !s.ready || blocked_.contains(s.hash)) return nullptr;
        hash = s.hash;
    }
    const PictureStore* store = StoreOf(hash);
    return store ? store->Packed(hash) : nullptr;
}

bool Online::SavingAllowed(uint32_t index) const {
    if (!IsOnlineIndex(index)) return true;
    std::lock_guard<std::mutex> lock(mutex_);
    return slots_[index - kOnlineFirst].saving;
}

Online::State Online::StateOf(uint32_t index) const {
    State out;
    if (!IsOnlineIndex(index)) return out;
    std::lock_guard<std::mutex> lock(mutex_);
    const Slot& s = slots_[index - kOnlineFirst];
    out.here = s.used && s.ready;
    out.gone = s.dead;
    out.shown = Shown(s);
    out.saving = s.saving;
    if (s.known) out.hash = s.hash;
    out.reported = s.known && reported_.contains(s.hash);
    out.blocked = s.known && blocked_.contains(s.hash);
    return out;
}

void Online::Publish(const Fingerprint& car, const std::vector<Outgoing>& pictures) {
    Sheet sheet;
    for (const Outgoing& p : pictures) {
        // Someone else's car, not read yet: its owner publishes it.
        if (!p.known) return;
        sheet.push_back({p.wire, p.hash});
    }
    if (!SheetValid(sheet)) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto [it, added] = out_.try_emplace(car);
        if (added) it->second.sheet = std::move(sheet);
        it->second.wait.next_ms = 0;
        // The player repaints: only the last few cars matter.
        while (out_.size() > 32) {
            auto oldest = out_.end();
            for (auto i = out_.begin(); i != out_.end(); ++i)
                if (i != it && (oldest == out_.end() || i->second.sent_ms < oldest->second.sent_ms)) oldest = i;
            out_.erase(oldest);
        }
    }
    wake_.notify_all();
}

void Online::Report(uint32_t index) {
    if (!IsOnlineIndex(index)) return;
    std::vector<uint32_t> hidden;  // the same picture may be on several cars
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const Slot& s = slots_[index - kOnlineFirst];
        if (!s.used || !s.known) return;
        for (size_t i = 0; i < slots_.size(); ++i)
            if (slots_[i].known && slots_[i].hash == s.hash && Shown(slots_[i]))
                hidden.push_back(kOnlineFirst + uint32_t(i));
        reports_.push_back(s.hash);
        reported_.insert(s.hash);
    }
    for (const uint32_t i : hidden) changed_(i);
    wake_.notify_all();
}

void Online::RoomLeft() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tidy_ = true;
    }
    wake_.notify_all();
}

std::set<Hash> Online::InUse() const {
    std::set<Hash> keep;
    const int64_t now = SteadyMs();
    std::lock_guard<std::mutex> lock(mutex_);
    for (const Slot& s : slots_)
        if (s.used && s.known && s.seen_ms + kGoneMs >= now) keep.insert(s.hash);
    return keep;
}

void Online::ClearCache() { cache_.Trim(0, InUse()); }

void Online::Later(Wait& wait) const {
    const size_t last = std::size(kWaits) - 1;
    wait.next_ms = SteadyMs() + kWaits[std::min<size_t>(wait.tries, last)];
    ++wait.tries;
}

void Online::Run() {
    std::unique_lock<std::mutex> lock(mutex_);
    int64_t tidy_at = 0;
    while (!stop_) {
        const int64_t now = SteadyMs();
        if (tidy_ || now > tidy_at) {
            // A room just left still has its cars for a moment; the next round gets them.
            tidy_at = now + kGoneMs + 1000;
            tidy_ = false;
            Tidy(lock);
        }
        const bool busy = !options_.server.empty() && (StepPublish(lock) || StepSheet(lock) ||
                                                 StepPicture(lock) || StepReport(lock) || StepBlocked(lock));
        if (!busy && !stop_) wake_.wait_for(lock, std::chrono::seconds(1));
    }
}

void Online::Tidy(std::unique_lock<std::mutex>& lock) {
    const uint64_t room = options_.keep ? options_.max_bytes : 0;
    lock.unlock();
    cache_.Trim(room, InUse());
    lock.lock();
    // What went may be needed again when its car comes back into sight.
    for (Slot& s : slots_) {
        if (!s.used || !s.ready || StoreOf(s.hash)) continue;
        s.ready = false;
        pictures_.try_emplace(s.hash);
    }
}

bool Online::StepPublish(std::unique_lock<std::mutex>& lock) {
    const int64_t now = SteadyMs();
    auto it = std::find_if(out_.begin(), out_.end(), [&](const auto& c) {
        return c.second.wait.next_ms <= now &&
               (c.second.sent_ms < 0 || c.second.sent_ms + kPublishAgainMs < now);
    });
    if (it == out_.end()) return false;
    net::Request q;
    q.op = net::Op::kPublish;
    q.car = it->first;
    q.sheet = it->second.sheet;
    q.flags = options_.allow_saving ? 0 : net::kSheetNoSaving;
    lock.unlock();
    std::optional<net::Reply> a = send_(q);
    bool refused = false;
    if (a && a->status == net::Status::kMissing) {
        for (const Hash& hash : a->missing) {
            const PictureStore* store = StoreOf(hash);
            const SharedBytes packed = store ? store->Packed(hash) : nullptr;
            const bool asked = std::any_of(q.sheet.begin(), q.sheet.end(),
                                           [&](const SheetEntry& e) { return e.hash == hash; });
            if (!packed || !asked) {
                refused = true;
                break;
            }
            net::Request put;
            put.op = net::Op::kPut;
            put.hash = hash;
            put.packed = *packed;
            const std::optional<net::Reply> r = send_(put);
            if (!r || r->status != net::Status::kOk) {
                refused = r && r->status != net::Status::kBusy;
                a = r;
                break;
            }
            std::this_thread::sleep_for(kPutPause);
        }
        if (a && a->status == net::Status::kMissing && !refused) a = send_(q);
    }
    refused |= a && (a->status == net::Status::kRefused || a->status == net::Status::kBad);
    lock.lock();
    it = out_.find(q.car);
    if (it == out_.end()) return true;
    if (a && a->status == net::Status::kOk) {
        it->second.sent_ms = SteadyMs();
        it->second.wait = {};
    } else if (refused) {
        log_(true, "the server does not take the decals of this car: other players will not see them");
        it->second.sent_ms = SteadyMs() + 24ll * 3600 * 1000;
    } else {
        Later(it->second.wait);
    }
    return true;
}

bool Online::StepSheet(std::unique_lock<std::mutex>& lock) {
    const int64_t now = SteadyMs();
    Fingerprint car{};
    bool found = false;
    for (auto it = sheets_.begin(); it != sheets_.end();) {
        const bool worn = std::any_of(slots_.begin(), slots_.end(), [&](const Slot& s) {
            return s.used && !s.known && !s.dead && s.car == it->first;
        });
        if (!worn) {
            it = sheets_.erase(it);
            continue;
        }
        const bool shown = std::any_of(slots_.begin(), slots_.end(), [&](const Slot& s) {
            return s.car == it->first && Shown(s) && s.seen_ms + kGoneMs >= now;
        });
        if (!found && shown && it->second.next_ms <= now) {
            car = it->first;
            found = true;
        }
        ++it;
    }
    if (!found) return false;
    net::Request q;
    q.op = net::Op::kSheet;
    q.car = car;
    lock.unlock();
    const std::optional<net::Reply> a = send_(q);
    std::vector<uint32_t> ready;
    lock.lock();
    // Refused: every picture of that car was blocked, and its empty sheet says the same.
    if (!a || (a->status != net::Status::kOk && a->status != net::Status::kRefused)) {
        if (const auto it = sheets_.find(car); it != sheets_.end()) Later(it->second);
        return true;
    }
    sheets_.erase(car);
    for (Slot& s : slots_) {
        if (!s.used || s.known || s.car != car) continue;
        const auto e = std::find_if(a->sheet.begin(), a->sheet.end(),
                                    [&](const SheetEntry& x) { return x.wire == s.wire; });
        if (e == a->sheet.end()) {
            s.dead = true;
            continue;
        }
        s.known = true;
        s.hash = e->hash;
        s.saving = !(a->flags & net::kSheetNoSaving);
        s.ready = StoreOf(s.hash) != nullptr;
        if (s.ready)
            ready.push_back(kOnlineFirst + uint32_t(&s - slots_.data()));
        else
            pictures_.try_emplace(s.hash);
    }
    lock.unlock();
    for (const uint32_t index : ready) changed_(index);
    lock.lock();
    return true;
}

bool Online::StepPicture(std::unique_lock<std::mutex>& lock) {
    const int64_t now = SteadyMs();
    Hash hash{};
    bool found = false;
    for (auto it = pictures_.begin(); it != pictures_.end();) {
        bool worn = false, shown = false;
        for (const Slot& s : slots_) {
            if (!s.used || !s.known || s.ready || s.dead || s.hash != it->first) continue;
            worn = true;
            shown |= Shown(s) && s.seen_ms + kGoneMs >= now;
        }
        if (!worn) {
            it = pictures_.erase(it);
            continue;
        }
        if (!found && shown && it->second.next_ms <= now) {
            hash = it->first;
            found = true;
        }
        ++it;
    }
    if (!found) return false;
    net::Request q;
    q.op = net::Op::kGet;
    q.hash = hash;
    lock.unlock();
    const std::optional<net::Reply> a = send_(q);
    // Only the bytes the hash names, whoever sent them.
    std::vector<uint8_t> picture;
    Hash got{};
    const bool good = a && a->status == net::Status::kOk &&
                      UnpackBlocks(a->packed.data(), a->packed.size(), kPictureBytes, picture) &&
                      HashBytes(picture.data(), picture.size()) == hash && cache_.Put(picture, got);
    std::this_thread::sleep_for(kGetPause);
    std::vector<uint32_t> ready;
    lock.lock();
    const auto it = pictures_.find(hash);
    const bool never = a && a->status == net::Status::kRefused;
    if (!good && !never) {
        if (it != pictures_.end()) Later(it->second);
        return true;
    }
    if (it != pictures_.end()) pictures_.erase(it);
    for (Slot& s : slots_) {
        if (!s.used || !s.known || s.ready || s.hash != hash) continue;
        if (never) {
            s.dead = true;
        } else {
            s.ready = true;
            ready.push_back(kOnlineFirst + uint32_t(&s - slots_.data()));
        }
    }
    lock.unlock();
    for (const uint32_t index : ready) changed_(index);
    lock.lock();
    return true;
}

bool Online::StepBlocked(std::unique_lock<std::mutex>& lock) {
    const int64_t now = SteadyMs();
    if (now < blocked_at_) return false;
    std::set<Hash> asked;
    for (const Slot& s : slots_)
        if (s.used && s.known && s.seen_ms + kGoneMs >= now) asked.insert(s.hash);
    if (asked.empty()) return false;
    blocked_at_ = now + options_.blocked_every_ms;
    net::Request q;
    q.op = net::Op::kBlocked;
    q.hashes.assign(asked.begin(), asked.end());
    lock.unlock();
    const std::optional<net::Reply> a = send_(q);
    lock.lock();
    if (!a || a->status != net::Status::kOk) return true;
    std::vector<bool> before;
    for (const Slot& s : slots_) before.push_back(Shown(s));
    std::vector<Hash> gone;
    for (const Hash& hash : asked) {
        const bool blocked = std::find(a->blocked.begin(), a->blocked.end(), hash) != a->blocked.end();
        if (blocked ? !blocked_.insert(hash).second : !blocked_.erase(hash)) continue;
        if (blocked) gone.push_back(hash);
        for (Slot& s : slots_) {
            if (!s.used || !s.known || s.hash != hash) continue;
            s.dead = false;
            s.ready = !blocked && StoreOf(hash);
            if (!s.ready) pictures_.try_emplace(hash);  // for the day it is allowed again
        }
    }
    std::vector<uint32_t> changed;
    for (uint32_t i = 0; i < kOnlineCount; ++i)
        if (before[i] != Shown(slots_[i])) changed.push_back(kOnlineFirst + i);
    lock.unlock();
    // Also from the disk, or it would be back with the next start.
    for (const Hash& hash : gone) cache_.Remove(hash);
    for (const uint32_t index : changed) changed_(index);
    lock.lock();
    return true;
}

bool Online::StepReport(std::unique_lock<std::mutex>& lock) {
    if (reports_.empty()) return false;
    net::Request q;
    q.op = net::Op::kReport;
    q.hash = reports_.back();
    reports_.pop_back();
    lock.unlock();
    const std::optional<net::Reply> a = send_(q);
    log_(!a, a ? "report sent" : "report not sent: no answer from the server");
    lock.lock();
    return true;
}

}  // namespace larecomp::decals
