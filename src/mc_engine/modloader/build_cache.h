// What the mod loader built, kept between boots.
//
// Building a modded wheel, car or character (geometry rewrite, shading, paint,
// packing) takes from a fraction of a second to a second each, and the bytes do
// not change while their inputs do not. One file per item holds what its build
// did to the mod archive, under a key made of everything the build reads from
// disk; a boot whose key matches does the same to the archive and builds
// nothing.
//
// A build can also read an entry that is already in the archive, one another
// mod shipped, and amend it. Those reads are kept too, and the item is only
// taken from the cache while every one of them still finds the same bytes.
//
// A file that is missing, cut short, damaged or made under another key is a
// miss, never an error: the item is built again and the file replaced.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "read_failures.h"
#include "rpf3.h"

namespace mc::modloader {

struct CachedBuild {
    std::vector<Rpf3Step> steps;  // in the order the build made them
    // What the build left outside the archive, for its caller to put back.
    std::vector<std::pair<std::string, std::string>> notes;
    uint32_t count = 0;   // what the build added to the loader's tally
    std::string summary;  // for the log line of a start that takes it from here
};

// Collects the inputs of a build into one number. Every field goes in with its
// length, so two different lists of fields cannot read as the same bytes.
class BuildCacheKey {
 public:
    void Add(std::span<const uint8_t> bytes);
    void Add(std::string_view text);
    void Add(uint64_t value);
    // A file's content. False, with nothing added, when it cannot be read.
    bool AddFile(const std::filesystem::path& path);
    // Every file under `folder`, by relative name and content; a folder that is
    // not there adds nothing. False when part of it cannot be read.
    bool AddFolder(const std::filesystem::path& folder);
    uint64_t value() const { return value_; }

 private:
    uint64_t value_ = 0;
};

bool LoadCachedBuild(const std::filesystem::path& file, uint64_t key, CachedBuild& out);

// A failure leaves no cache; the item is built again at the next start.
void SaveCachedBuild(const std::filesystem::path& file, uint64_t key, const CachedBuild& build);

// One item of a build loop. Take() hands back what an earlier start built, when
// it still stands. Otherwise Record() has the writer note what the build does,
// and the object saves that when it goes out of scope, however the loop body is
// left -- unless the build added nothing, Spoil() was called or a read failed
// while the item was being handled (read_failures.h). The last of these is also
// handed to `report`, cached or not.
class CachedStep {
 public:
    using FailureReport = std::function<void(std::span<const std::string>)>;

    CachedStep(Rpf3Writer& writer, std::filesystem::path file, uint64_t key, bool usable,
               FailureReport report)
        : writer_(writer), file_(std::move(file)), key_(key), usable_(usable),
          report_(std::move(report)), failures_before_(ReadFailures().size()) {}
    ~CachedStep();
    CachedStep(const CachedStep&) = delete;
    CachedStep& operator=(const CachedStep&) = delete;

    bool Take(CachedBuild& out);
    // `tally` is the loop's running count; what it grows by is saved.
    void Record(const size_t& tally);
    // This build has something to complain about: do not keep it, so that it
    // says so again at the next start.
    void Spoil() { spoiled_ = true; }
    void Note(std::string name, std::string value) {
        build_.notes.emplace_back(std::move(name), std::move(value));
    }
    void Summary(std::string text) { build_.summary = std::move(text); }

 private:
    Rpf3Writer& writer_;
    std::filesystem::path file_;
    uint64_t key_;
    bool usable_;
    bool spoiled_ = false;
    FailureReport report_;
    size_t failures_before_ = 0;
    const size_t* tally_ = nullptr;
    size_t tally_before_ = 0;
    CachedBuild build_;
};

}  // namespace mc::modloader
