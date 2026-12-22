// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <list>
#include <memory>

namespace larecomp::friends {

// Most recently drawn first. A frame can have more than eight visible faces.
template <class Texture>
class PictureCache {
    struct Entry {
        uint32_t hash;
        int frame;
        std::unique_ptr<Texture> texture;
    };
    std::list<Entry> entries_;

 public:
    std::unique_ptr<Texture>& Use(uint32_t hash, int frame) {
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->hash != hash) continue;
            it->frame = frame;
            entries_.splice(entries_.begin(), entries_, it);
            return entries_.front().texture;
        }
        entries_.push_front({hash, frame, {}});
        return entries_.front().texture;
    }

    template <class Retire>
    void Trim(int frame, Retire retire) {
        int spare = 8;
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->frame >= frame || spare-- > 0) {
                ++it;
                continue;
            }
            if (it->texture) retire(std::move(it->texture));
            it = entries_.erase(it);
        }
    }
};

}  // namespace larecomp::friends
