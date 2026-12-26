#pragma once
// A file the game cannot unpack leaves it on its loading screen: the streamer (sub_821BC140) calls the decompressor until its output
// buffer is full, and only a failed read gets it out. When a damaged stream has nothing more to give, or its compressed bytes are used
// up, every further call takes nothing and writes nothing. A good file never makes even two such calls with room to write into, as the
// game would repeat them forever. This header finds that, and the file the bytes came from. Standard library only, for its test.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace larecomp::damaged {

// One per streamer thread.
class StreamStall {
public:
    static constexpr int kLimit = 1000;  // calls in a row that did nothing
    static constexpr size_t kSample = 64;

    // Before a call: keeps the start of the newest input of a useful length, to find the file by.
    void Input(uint32_t stream, const uint8_t* data, size_t size) {
        if (stream != stream_) Start(stream);
        if (size >= kSample) sample_.assign(data, data + kSample);
    }

    // After a call. True from the call that reaches kLimit on, until the stream moves again.
    bool Note(uint32_t stream, uint32_t room, uint32_t written, uint32_t consumed) {
        if (stream != stream_) Start(stream);
        if (room == 0 || written != 0 || consumed != 0) {
            count_ = 0;
            return false;
        }
        if (count_ < kLimit) ++count_;
        return count_ == kLimit;
    }

    const std::vector<uint8_t>& sample() const { return sample_; }

private:
    void Start(uint32_t stream) {
        stream_ = stream;
        count_ = 0;
        sample_.clear();
    }
    uint32_t stream_ = 0;
    int count_ = 0;
    std::vector<uint8_t> sample_;
};

// Where `bytes` first are in the file; nothing when they are not, or it cannot be read.
inline std::optional<uint64_t> FindInFile(const std::filesystem::path& path, std::span<const uint8_t> bytes) {
    if (bytes.empty()) return std::nullopt;
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    constexpr size_t kBlock = 4u << 20;
    std::vector<uint8_t> buffer(kBlock + bytes.size());
    size_t kept = 0;
    uint64_t base = 0;  // the file offset of buffer[0]
    // Skips ahead where it can: the archives are several gigabytes, and a player may close the game soon after the pop-up.
    const std::boyer_moore_horspool_searcher searcher(bytes.begin(), bytes.end());
    while (file) {
        file.read(reinterpret_cast<char*>(buffer.data() + kept), kBlock);
        const size_t have = kept + static_cast<size_t>(file.gcount());
        const auto end = buffer.begin() + static_cast<std::ptrdiff_t>(have);
        const auto at = std::search(buffer.begin(), end, searcher);
        if (at != end) return base + static_cast<uint64_t>(at - buffer.begin());
        kept = std::min(have, bytes.size() - 1);
        std::memmove(buffer.data(), buffer.data() + have - kept, kept);
        base += have - kept;
    }
    return std::nullopt;
}

// The pop-up's words.
inline constexpr const char* kTitle = "A GAME FILE IS DAMAGED";
inline constexpr const char* kText =
    "The game couldn't unpack one of its files, so it can't go on. Open the launcher, go to Install & updates and press Verify files "
    "to find out which one.";
inline constexpr const char* kModTitle = "A MOD FILE IS DAMAGED";
inline constexpr const char* kButton = "Close the game";

inline std::string ModText(std::span<const std::string> mods) {
    std::string names;
    for (size_t i = 0; i < mods.size(); ++i) {
        if (i != 0) names += i + 1 == mods.size() ? " or " : ", ";
        names += mods[i];
    }
    return "The game couldn't unpack a file from the mod " + names +
           ", so it can't go on. Remove the mod, or get a fresh copy of it, and start the game again.";
}

}  // namespace larecomp::damaged
