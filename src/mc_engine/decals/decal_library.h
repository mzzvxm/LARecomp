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

struct Decal {
    uint32_t index = 0;  // 100..599
    uint16_t wire = 0;   // its number on other machines, one per decal
    Hash hash{};
    std::string file;    // relative to the pictures folder, UTF-8, '/' between folders
    bool listed = false; // its file is there: the editor shows it
};

// The pictures folder is the truth for what the editor lists. The index beside the
// saves remembers which shape number each picture got: a decal whose file is gone
// leaves the editor and stays on the cars that wear it.
class Library {
 public:
    using Log = std::function<void(bool warning, const std::string&)>;

    Library(std::filesystem::path pictures, std::filesystem::path data, Log log);

    void Load();
    // Looks at the pictures folder again. True when a decal came, went or changed;
    // `changed` gets the indices whose picture is another one since it was last asked for.
    bool Scan(std::vector<uint32_t>* changed = nullptr);

    std::vector<Decal> Listed() const;  // in the editor's order: oldest first
    bool ByIndex(uint32_t index, Decal& out) const;
    bool ByHash(const Hash& hash, Decal& out) const;
    // ---- the decals window. Each reads and writes files: not for a thread that draws.
    enum class Added { kYes, kAlready, kNotPicture, kFull, kDisk };
    // Copies a picture into the pictures folder. `out` is the decal it is now (kYes, kAlready).
    Added Add(const std::filesystem::path& from, Decal& out);
    // Takes a file away, to where the player can get it back if the system has such a place.
    using RemoveFile = std::function<bool(const std::filesystem::path&)>;
    // The picture's file goes, with any copy of it in the folder. The number stays with the
    // cars that wear it.
    bool Remove(uint32_t index, const RemoveFile& remove);
    enum class Renamed { kYes, kBadName, kTaken, kDisk };
    Renamed Rename(uint32_t index, const std::string& name);
    // Another picture for the same decal, so the cars that wear it follow. kAlready: it is
    // one of the other decals.
    Added Replace(uint32_t index, const std::filesystem::path& from, const RemoveFile& remove);

    // Someone else's picture becomes the player's: a .dds in <pictures>/saved, found
    // by the scan like any other. The decal it already is when the player has it.
    bool Save(const Bytes& picture, const std::string& name, Decal& out);

    PictureStore& store() { return store_; }
    const std::filesystem::path& pictures() const { return pictures_; }

 private:
    struct Entry : Decal {
        uint64_t size = 0;
        int64_t time = 0;
    };
    // A file in the folder that is not a decal of its own, as it was when it was looked at.
    struct Passed {
        uint64_t size = 0;
        int64_t time = 0;
        Hash same{};  // it is a copy of this picture; zero: it is no picture
    };
    // All of these with files_ held.
    bool ScanFiles();
    // The decal of a file whose picture is known. `any`: the index has to be written.
    Added Keep(const std::string& file, uint64_t size, int64_t time, const Bytes& picture, bool& any);
    bool WriteIndex();
    Entry* FreeEntry();
    Entry* ByFile(const std::string& file);
    Entry* WithHash(const Hash& hash);  // the listed one first
    uint16_t FreeWire(const Hash& hash) const;
    std::filesystem::path FreePath(const std::filesystem::path& wanted) const;

    const std::filesystem::path pictures_;
    const Log log_;
    PictureStore store_;
    const std::filesystem::path index_file_;
    // files_ is held while the folder is read or changed, which can take seconds; mutex_
    // only while entries_ or changed_ change, so whoever draws the list never waits for a
    // picture. Holding files_ is enough to read them.
    std::mutex files_;
    mutable std::mutex mutex_;
    std::map<uint32_t, Entry> entries_;
    std::vector<uint32_t> changed_;  // since the last Scan that asked
    std::map<std::string, Passed> passed_over_;
    bool index_damaged_ = false;
    bool full_said_ = false;
};

}  // namespace larecomp::decals
