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
        std::weak_ptr<const void> picture;
        int frame;
        std::unique_ptr<Texture> texture;
    };
    std::list<Entry> entries_;

 public:
    std::unique_ptr<Texture>& Use(const std::shared_ptr<const void>& picture, int frame) {
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->picture.lock() != picture) continue;
            it->frame = frame;
            entries_.splice(entries_.begin(), entries_, it);
            return entries_.front().texture;
        }
        entries_.push_front({picture, frame, {}});
        return entries_.front().texture;
    }

    template <class Retire>
    void Trim(int frame, Retire retire) {
        int spare = 8;
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->frame >= frame || (!it->picture.expired() && spare-- > 0)) {
                ++it;
                continue;
            }
            if (it->texture) retire(std::move(it->texture));
            it = entries_.erase(it);
        }
    }
};

}  // namespace larecomp::friends
