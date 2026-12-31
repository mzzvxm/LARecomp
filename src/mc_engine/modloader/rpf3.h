// RPF3 archive reader/writer for MCLA.
//
// Layout was recovered from fiPackfile::Init (sub_821CD7A0) and
// fiPackfile::FindEntry (sub_821CBFC0), then verified byte for byte against
// the shipped xarchive_cache.rpf:
//
//   header (20 bytes, little endian, offset 0)
//     +0  magic 'RPF3'   (RPF0..RPF3 are all accepted by the engine)
//     +4  toc size in bytes
//     +8  entry count
//     +12 0
//     +16 0xFFFFFFFF
//
//   toc (offset 2048, `toc size` bytes, AES-256 ECB decrypted sixteen times)
//     entry[count], 16 bytes each, then the name heap (only the root's "/"
//     actually lives there -- every other lookup goes through the hash).
//
//   file entry     { hash, size, (offset / 2048) << 11 | resourceType, flag }
//   directory entry{ hash, 0,    0x80000000 | firstChild,               childCount }
//
// Children of a directory are contiguous and sorted ascending by hash, because
// FindEntry binary-searches them. `flag` is the same word the RSC5 header
// carries: bit31 marks a resource, bit30 marks LZX compression, and the
// remaining bits encode the virtual/physical segment sizes.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

namespace mc::modloader {

// rage's string hash (sub_821C9790): lowercases A-Z, folds '\' to '/'.
uint32_t RageHash(std::string_view text);

struct Rpf3Entry {
    uint32_t hash = 0;
    uint32_t size = 0;
    uint32_t offset_type = 0;
    uint32_t flag = 0;

    bool is_directory() const { return (offset_type & 0x80000000u) != 0; }
    uint32_t first_child() const { return offset_type & 0x7FFFFFFFu; }
    uint32_t child_count() const { return flag & 0x3FFFFFFFu; }
    bool is_resource() const { return (flag & 0x80000000u) != 0; }

    // The low bits of offset_type mean different things either side of
    // is_resource, and the split is eight bits, not eleven.
    //
    // Measured over the 14,928 resources and 7,140 plain files in
    // xarchive_cache.rpf: every resource has bits 8..10 clear and a low byte no
    // larger than 226, while plain files use all eight values of bits 8..10 and
    // low bytes up to 255. So a resource carries an eight-bit type over a
    // 256-byte offset, and a plain file an eleven-bit byte offset inside its
    // 2048-byte sector -- several small files share one sector.
    //
    // Both readings agree on the shipped data, because a shipped resource never
    // sets bits 8..10. They disagree on a resource whose type does not fit in a
    // byte, and the .xct tune is one: type 37938, stored as 50. Writing eleven
    // bits there puts 0x400 into the offset, the streamer reads 1024 bytes into
    // the file, and the resource arrives as whatever was at that spot.
    //
    // The plain-file half used to drop the in-sector offset, which read the
    // right bytes only for a file that happens to start on a sector boundary.
    // game.dat and sounds.dat do; waveslots.xml sits at +0x6BB in its sector
    // and came back as whatever led the sector.
    uint64_t data_offset() const {
        if (is_resource()) return static_cast<uint64_t>(offset_type & ~0xFFu);
        return static_cast<uint64_t>(offset_type >> 11) * 2048ull + sector_offset();
    }
    uint32_t resource_type() const { return offset_type & 0xFFu; }
    uint32_t sector_offset() const { return offset_type & 0x7FFu; }
};

// Read-only view over an existing archive; only what the template extractor
// needs (open, resolve a path, pull the raw bytes out).
class Rpf3Reader {
 public:
    bool Open(const std::filesystem::path& path);

    // `path` is archive-relative, e.g. "resources/character/x/x.xrsc".
    bool Find(std::string_view path, Rpf3Entry& out) const;

    // Raw on-disk bytes of a file entry (still LZX-compressed for resources).
    bool ReadFile(const Rpf3Entry& entry, std::vector<uint8_t>& out) const;

    // The root directory, entry 0 of the table. False for an archive that has
    // not been opened.
    bool Root(Rpf3Entry& out) const;

    // Every child of `directory`, in table order (ascending hash). `directory`
    // is an entry that came out of this reader (Root, Children, Find...): the
    // children are located by the first-child index and count it carries. False
    // for a file entry or a child range that runs past the table.
    bool Children(const Rpf3Entry& directory, std::vector<Rpf3Entry>& out) const;

    // A plain file (not a resource) as the engine's own reader hands it out.
    // One stored compressed has bit 30 of its flag set, the length of the
    // deflate stream in the low thirty bits and `size` the length once
    // inflated; the stream is raw deflate, with no zlib header. The inflated
    // length has to be exactly `size`, otherwise the read fails (a short or
    // overlong stream means the table or the archive is not what this reader
    // assumes). A file stored plain is `size` bytes at its offset. False for a
    // directory or a resource.
    bool ReadPlainFile(const Rpf3Entry& entry, std::vector<uint8_t>& out) const;

    // Number of entries in the table (the root, directories and files).
    size_t entry_count() const { return entries_.size(); }

    // Every child of one directory, in TOC order. The TOC keeps hashes and not
    // names, so what comes back can be copied but not printed -- which is
    // exactly what cloning a donor car's folder needs: several of its parts are
    // named by a hash nobody has cracked, and they still have to travel.
    bool ListDirectory(std::string_view path, std::vector<Rpf3Entry>& out) const;

    const std::filesystem::path& path() const { return path_; }

 private:
    // `size` bytes at byte `offset` of the archive file. Clears `out` on failure.
    bool ReadAt(uint64_t offset, size_t size, std::vector<uint8_t>& out) const;

    std::filesystem::path path_;
    std::vector<Rpf3Entry> entries_;
};

// One thing done to a writer, as its journal keeps it: an entry added or
// replaced, or one looked up, with what was there.
struct Rpf3Step {
    enum class Kind : uint32_t { kAdd, kAddHashed, kReplace, kRead };
    Kind kind = Kind::kAdd;
    std::string path;
    std::vector<uint8_t> data;  // for a read, what it found
    uint32_t flag = 0;
    uint32_t resource_type = 0;
    uint32_t name_hash = 0;
    bool found = false;  // reads only
};

// What an Add did: whether the entry was kept and, when it was, the flag and the
// payload size it was kept with (a resource gate may have changed both).
struct Rpf3Added {
    bool added = false;
    uint32_t flag = 0;
    uint64_t size = 0;
    explicit operator bool() const { return added; }
};

// Looks at every resource (a flag with bit 31 set) before the writer keeps it, at
// the one point they all go through: Add, AddHashed and Replace. It may change
// the payload and the flag (a repaired resource) and returns false to leave the
// entry out. `path` is the entry's archive path.
using Rpf3ResourceGate = std::function<bool(const std::string& path, std::vector<uint8_t>& data,
                                            uint32_t& flag, uint32_t resource_type)>;

// What a writer was given for one entry and by whom: the archive itself keeps neither names nor origins.
struct Rpf3Source {
    uint32_t hash = 0;
    uint64_t size = 0;
    std::vector<std::string> origins;
};

// Builds a fresh archive from a set of resource files held in memory.
class Rpf3Writer {
 public:
    // `path` is archive-relative and uses '/' separators. `data` is the exact
    // payload the engine will stream: for an uncompressed resource that is the
    // virtual segment followed by the physical segment, and `flag` must have
    // bit30 clear.
    Rpf3Added Add(std::string path, std::vector<uint8_t> data, uint32_t flag, uint32_t resource_type);

    // The same, for a file whose name is not known -- only the hash the shipped
    // archive filed it under. The last component of `path` is a label: it has
    // to be unique within its directory and is never hashed, `name_hash` is
    // written into the entry instead. Anything that looks the file up by name
    // therefore finds it exactly as it found the original.
    Rpf3Added AddHashed(std::string path, uint32_t name_hash, std::vector<uint8_t> data,
                        uint32_t flag, uint32_t resource_type);

    // Every resource added from now on passes through `gate` first (see
    // Rpf3ResourceGate). A plain file never does, nor does AddFromFile, which
    // only holds plain files.
    void SetResourceGate(Rpf3ResourceGate gate) { gate_ = std::move(gate); }

    // The same, for a payload that is already a file on disk and goes in
    // unchanged. It is copied straight from `source` into the archive at Write
    // time and never held in memory, which is what makes a folder of hundreds
    // of music banks affordable: holding them all would be gigabytes of host
    // RAM for bytes that are only ever copied.
    void AddFromFile(std::string path, std::filesystem::path source, uint64_t size, uint32_t flag,
                     uint32_t resource_type);

    bool Write(const std::filesystem::path& out_path) const;

    // Write, unless `out_path` already holds exactly what this writer would
    // produce. The archive is a pure function of the entries, so a fingerprint
    // of them (paths, hashes, sizes and, for files on disk, source path and
    // mtime) is kept in `<out_path>.stamp`. With hundreds of music banks the
    // copy is gigabytes, and it used to run on every boot even when nothing
    // had changed.
    bool WriteIfChanged(const std::filesystem::path& out_path) const;

    bool empty() const { return files_.empty(); }
    size_t size() const { return files_.size(); }

    // Associates new and amended entries with the mod that supplied them.
    // This metadata is not part of the archive.
    void SetOrigin(std::string origin) {
        origins_.clear();
        if (!origin.empty()) origins_.push_back(std::move(origin));
    }
    void SetOrigins(std::vector<std::string> origins) { origins_ = std::move(origins); }
    std::vector<std::string> Origins() const {
        std::vector<std::string> result;
        for (const auto& file : files_)
            result.insert(result.end(), file.origins.begin(), file.origins.end());
        return result;
    }

    std::vector<Rpf3Source> Sources() const {
        std::vector<Rpf3Source> result;
        for (const auto& file : files_) {
            const std::string_view path = file.path;
            const uint32_t hash = file.hashed ? file.name_hash : RageHash(path.substr(path.find_last_of('/') + 1));
            result.push_back({hash, file.payload_size(), file.origins});
        }
        return result;
    }

    // While a journal is set, Add, AddHashed, Replace (when it replaces) and
    // Read are noted in it, in order. Null stops. AddFromFile is not noted.
    void SetJournal(std::vector<Rpf3Step>* journal) { journal_ = journal; }
    // Does again what a journal noted. A read does nothing.
    void Apply(Rpf3Step step);

    // The payload already added under `path` (compared without regard to case),
    // read from memory or from the file it will be copied from. Lets a later pass
    // amend a file an earlier one shipped -- a car's Parts.gtun from files/, which
    // goes in from disk, that garage. lines add to. False when there is none.
    bool Read(std::string_view path, std::vector<uint8_t>& out) const;
    // Replaces that payload and its flag; an entry copied from disk is held in
    // memory from then on. False when there is nothing to replace, or when the
    // resource gate leaves the new payload out (the old one stays).
    bool Replace(std::string_view path, std::vector<uint8_t> data, uint32_t flag);
    // Whether an entry was added under `path` (compared without regard to case).
    bool Has(std::string_view path) const;
    // Takes every entry of `path` out. A journal does not note it.
    void Remove(std::string_view path);
    // Write refuses the whole archive when two entries share a path, so this
    // keeps the first entry of every path (compared without regard to case)
    // and drops the later ones, returning the paths it dropped.
    std::vector<std::string> DropRepeats();

    // For each entry, the index of the first entry holding the same bytes, or its own. Such entries are written
    // once and share the place; only bytes already in memory are compared.
    std::vector<size_t> Originals() const;
    // Each entry's size, who supplied it, and the entry whose bytes it shares (Originals).
    template <class Visit>
    void ForEachPayload(Visit&& visit) const {
        const std::vector<size_t> originals = Originals();
        for (size_t i = 0; i < files_.size(); ++i) visit(files_[i].payload_size(), files_[i].origins, originals[i]);
    }

 private:
    uint64_t Fingerprint() const;
    bool ReadEntry(std::string_view path, std::vector<uint8_t>& out) const;

    struct PendingFile {
        std::string path;
        std::vector<uint8_t> data;
        uint32_t flag = 0;
        uint32_t resource_type = 0;
        bool hashed = false;      // whether `name_hash` replaces the name's own
        uint32_t name_hash = 0;

        // Set when the payload lives on disk instead of in `data`.
        std::filesystem::path source;
        uint64_t source_size = 0;
        std::vector<std::string> origins;

        bool on_disk() const { return !source.empty(); }
        uint64_t payload_size() const { return on_disk() ? source_size : data.size(); }
    };

    // Runs the resource gate on a resource; true when there is none or it keeps the entry.
    bool PassesGate(const std::string& path, std::vector<uint8_t>& data, uint32_t& flag,
                    uint32_t resource_type) const {
        if (!gate_ || (flag & 0x80000000u) == 0) return true;
        return gate_(path, data, flag, resource_type);
    }

    std::vector<PendingFile> files_;
    std::vector<std::string> origins_;
    std::vector<Rpf3Step>* journal_ = nullptr;
    Rpf3ResourceGate gate_;
};

}  // namespace mc::modloader
