#pragma once
// Decal pictures on disk, and the player's own decals. No SDK, no game. Every class
// here may be used from any thread.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "decal_format.h"

namespace larecomp::decals {

using Bytes = std::vector<uint8_t>;
using SharedBytes = std::shared_ptr<const Bytes>;

// One folder of pictures by hash: <hash>.dcl holds the packed picture, which is also
// what travels online, and <hash>.tex what the game reads, ready made.
class PictureStore {
 public:
    explicit PictureStore(std::filesystem::path dir) : dir_(std::move(dir)) {}

    // Keeps a picture (kPictureBytes) and returns its hash; false when the disk refuses.
    bool Put(const Bytes& picture, Hash& hash);
    bool Has(const Hash& hash) const;
    // Packed picture; null when there is none or the file is damaged.
    SharedBytes Packed(const Hash& hash) const;
    // Shape and icon bytes (kTexBytes), made again when only the picture is left.
    SharedBytes Tex(const Hash& hash);
    void Touch(const Hash& hash) const;  // it was used now: the last to go
    void Remove(const Hash& hash);
    uint64_t Size() const;
    // Drops the pictures unused for longest until the folder is within `max_bytes`,
    // except the ones in `keep`. How many went.
    size_t Trim(uint64_t max_bytes, const std::set<Hash>& keep);
    const std::filesystem::path& dir() const { return dir_; }

 private:
    std::filesystem::path PathOf(const Hash& hash, const char* ext) const;

    const std::filesystem::path dir_;
    mutable std::mutex mutex_;
    std::vector<std::pair<Hash, SharedBytes>> recent_;  // tex, newest last
};

}  // namespace larecomp::decals
