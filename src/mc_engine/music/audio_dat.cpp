#include "mc_engine/music/audio_dat.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace mc::music {
namespace {

uint32_t LoadBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

void PushBE32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value >> 24));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void StoreBE32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value >> 24);
    p[1] = static_cast<uint8_t>(value >> 16);
    p[2] = static_cast<uint8_t>(value >> 8);
    p[3] = static_cast<uint8_t>(value);
}

// A record is its type, where its name is in the name blob (+1), and the body.
constexpr size_t kRecordHead = 5;

// A name as the game's hash sees it.
std::string HashKey(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c == '\\') c = '/';
    }
    return text;
}

// The same record, wherever each file keeps its name.
bool SameRecord(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    return a.size() == b.size() && a.size() >= kRecordHead && a[0] == b[0] &&
           std::equal(a.begin() + kRecordHead, a.end(), b.begin() + kRecordHead);
}

// The radio's song list: seven groups from +42 to the record's end, each a count
// byte and that many hashes of song names.
constexpr const char* kSongList = "music_0_manager";
constexpr size_t kSongGroupsAt = 42;
constexpr size_t kSongGroups = 7;
constexpr size_t kSongsPerGroup = 255;
using SongGroups = std::array<std::vector<uint32_t>, kSongGroups>;

bool ReadSongGroups(const std::vector<uint8_t>& record, SongGroups& groups) {
    size_t at = kSongGroupsAt;
    for (std::vector<uint32_t>& group : groups) {
        if (at >= record.size()) return false;
        const size_t count = record[at++];
        if (record.size() - at < count * 4) return false;
        for (size_t i = 0; i < count; ++i, at += 4) group.push_back(LoadBE32(record.data() + at));
    }
    return at == record.size();
}

// `mine` with the songs `theirs` adds to `shipped`, each in the group it has
// there. A song listed already, in any group, is not listed twice. Empty when
// one of them is not such a list or a group is full.
std::vector<uint8_t> JoinSongLists(const std::vector<uint8_t>& shipped,
                                   const std::vector<uint8_t>& mine,
                                   const std::vector<uint8_t>& theirs) {
    SongGroups before, groups, more;
    if (!ReadSongGroups(mine, groups) || !ReadSongGroups(theirs, more)) return {};
    if (!shipped.empty() && !ReadSongGroups(shipped, before)) return {};
    std::unordered_set<uint32_t> listed;
    for (const auto& group : before) listed.insert(group.begin(), group.end());
    for (const auto& group : groups) listed.insert(group.begin(), group.end());

    std::vector<uint8_t> out(mine.begin(), mine.begin() + kSongGroupsAt);
    for (size_t i = 0; i < kSongGroups; ++i) {
        for (const uint32_t song : more[i])
            if (listed.insert(song).second) groups[i].push_back(song);
        if (groups[i].size() > kSongsPerGroup) return {};
        out.push_back(static_cast<uint8_t>(groups[i].size()));
        for (const uint32_t song : groups[i]) {
            out.resize(out.size() + 4);
            StoreBE32(out.data() + out.size() - 4, song);
        }
    }
    return out;
}

}  // namespace

bool AudioDat::Parse(const std::vector<uint8_t>& blob, std::string& error) {
    const size_t n = blob.size();
    auto need = [&](size_t at, size_t bytes) { return at + bytes <= n; };
    // Sizes no real file comes near are refused: the disc's largest, sounds.dat, is 1.5 MB with 14,683 objects
    // and 52 KB of strings.
    if (n > (16u << 20)) {
        error = "the file is too large";
        return false;
    }

    if (!need(0, 8)) {
        error = "file is too short to hold a header";
        return false;
    }
    version_ = LoadBE32(blob.data());
    const uint32_t payload_size = LoadBE32(blob.data() + 4);
    if (!need(8, payload_size)) {
        error = "payload runs past the end of the file";
        return false;
    }
    payload_.assign(blob.begin() + 8, blob.begin() + 8 + payload_size);

    size_t p = 8 + payload_size;
    if (!need(p, 8)) {
        error = "no string section";
        return false;
    }
    const uint32_t section = LoadBE32(blob.data() + p);
    const uint32_t str_count = LoadBE32(blob.data() + p + 4);
    const size_t body = p + 8;
    if (section < 4 || !need(body, section - 4) || !need(body, 4ull * str_count)) {
        error = "string section runs past the end of the file";
        return false;
    }
    str_offsets_.resize(str_count);
    for (uint32_t i = 0; i < str_count; ++i) {
        str_offsets_[i] = LoadBE32(blob.data() + body + 4 * i);
    }
    const size_t str_base = body + 4ull * str_count;
    const size_t str_end = body + section - 4;
    if (str_base > str_end) {
        error = "string offsets overrun their own section";
        return false;
    }
    str_bytes_.assign(blob.begin() + str_base, blob.begin() + str_end);
    p = str_end;
    size_t string_bytes = 0;
    for (const uint32_t offset : str_offsets_) {
        if (offset >= str_bytes_.size()) continue;
        const auto begin = str_bytes_.begin() + offset;
        string_bytes += static_cast<size_t>(std::find(begin, str_bytes_.end(), uint8_t{0}) - begin) + 1;
        if (string_bytes > (4u << 20)) {
            error = "its strings add up to too much";
            return false;
        }
    }

    if (!need(p, 8)) {
        error = "no object index";
        return false;
    }
    const uint32_t obj_count = LoadBE32(blob.data() + p);
    name_blob_size_ = LoadBE32(blob.data() + p + 4);
    p += 8;
    if (obj_count > 100000) {
        error = "too many objects";
        return false;
    }
    uint64_t object_bytes = 0;

    objects_.clear();
    objects_.reserve(obj_count);
    for (uint32_t i = 0; i < obj_count; ++i) {
        if (!need(p, 1)) {
            error = "object index is truncated";
            return false;
        }
        const size_t len = blob[p++];
        if (!need(p, len + 8)) {
            error = "object index is truncated";
            return false;
        }
        Object object;
        object.name.assign(reinterpret_cast<const char*>(blob.data() + p), len);
        p += len;
        object.offset = LoadBE32(blob.data() + p);
        object.size = LoadBE32(blob.data() + p + 4);
        p += 8;
        if (static_cast<uint64_t>(object.offset) + object.size <= payload_.size()) object_bytes += object.size;
        if (object_bytes > 2ull * payload_.size()) {
            error = "its objects cover the same bytes over and over";
            return false;
        }
        objects_.push_back(std::move(object));
    }

    for (std::vector<uint32_t>* list : {&fixup_a_, &fixup_b_}) {
        if (!need(p, 4)) {
            error = "fixup list is truncated";
            return false;
        }
        const uint32_t count = LoadBE32(blob.data() + p);
        if (!need(p + 4, 4ull * count)) {
            error = "fixup list is truncated";
            return false;
        }
        list->resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            (*list)[i] = LoadBE32(blob.data() + p + 4 + 4 * i);
        }
        p += 4 + 4ull * count;
        std::vector<uint32_t> sorted = *list;
        std::sort(sorted.begin(), sorted.end());
        if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) {
            error = "a fixup place is listed twice";
            return false;
        }
    }

    if (p != n) {
        error = "parsed to " + std::to_string(p) + " of " + std::to_string(n) + " bytes";
        return false;
    }
    return true;
}

int AudioDat::IndexOf(std::string_view name) const {
    for (size_t i = 0; i < objects_.size(); ++i) {
        if (objects_[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

std::vector<uint8_t> AudioDat::Record(std::string_view name) const {
    const int index = IndexOf(name);
    if (index < 0) return {};
    const Object& object = objects_[static_cast<size_t>(index)];
    if (static_cast<size_t>(object.offset) + object.size > payload_.size()) return {};
    return std::vector<uint8_t>(payload_.begin() + object.offset,
                                payload_.begin() + object.offset + object.size);
}

uint32_t AudioDat::AddString(const std::string& text) {
    for (size_t i = 0; i < str_offsets_.size(); ++i) {
        const uint32_t off = str_offsets_[i];
        if (off < str_bytes_.size() &&
            std::strcmp(reinterpret_cast<const char*>(str_bytes_.data() + off), text.c_str()) == 0) {
            return static_cast<uint32_t>(i);
        }
    }
    str_offsets_.push_back(static_cast<uint32_t>(str_bytes_.size()));
    str_bytes_.insert(str_bytes_.end(), text.begin(), text.end());
    str_bytes_.push_back(0);
    return static_cast<uint32_t>(str_offsets_.size() - 1);
}

uint32_t AudioDat::AddObject(const std::string& name, std::vector<uint8_t> record) {
    StoreBE32(record.data() + 1, name_blob_size_);
    const uint32_t offset = static_cast<uint32_t>(payload_.size());
    payload_.insert(payload_.end(), record.begin(), record.end());
    objects_.push_back(Object{name, offset, static_cast<uint32_t>(record.size())});
    name_blob_size_ += static_cast<uint32_t>(name.size()) + 1;
    return offset;
}

uint32_t AudioDat::ReplaceObject(std::string_view name, std::vector<uint8_t> record) {
    const int index = IndexOf(name);
    if (index < 0) return 0;
    Object& object = objects_[static_cast<size_t>(index)];
    StoreBE32(record.data() + 1, LoadBE32(payload_.data() + object.offset + 1));
    object.offset = static_cast<uint32_t>(payload_.size());
    object.size = static_cast<uint32_t>(record.size());
    payload_.insert(payload_.end(), record.begin(), record.end());
    return object.offset;
}

AudioDat::MergeResult AudioDat::Merge(const AudioDat* stock, const AudioDat& other) {
    const auto index_names = [](const AudioDat& dat) {
        std::unordered_map<std::string, size_t> names;
        names.reserve(dat.objects_.size());
        for (size_t i = 0; i < dat.objects_.size(); ++i)
            names.emplace(HashKey(dat.objects_[i].name), i);
        return names;
    };
    const auto bytes = [](const AudioDat& dat, const Object& object) {
        if (static_cast<size_t>(object.offset) + object.size > dat.payload_.size())
            return std::vector<uint8_t>{};
        return std::vector<uint8_t>(dat.payload_.begin() + object.offset,
                                    dat.payload_.begin() + object.offset + object.size);
    };

    // The dwords fixup B rewrites hold the hash of a string, so the string has
    // to be here under any index.
    std::unordered_map<std::string, uint32_t> strings;
    const auto text_at = [](const AudioDat& dat, uint32_t offset) {
        if (offset >= dat.str_bytes_.size()) return std::string{};
        const auto begin = dat.str_bytes_.begin() + offset;
        return std::string(begin, std::find(begin, dat.str_bytes_.end(), uint8_t{0}));
    };
    for (uint32_t offset : str_offsets_) strings.emplace(HashKey(text_at(*this, offset)), offset);
    for (uint32_t offset : other.str_offsets_) {
        const std::string text = text_at(other, offset);
        if (text.empty()) continue;
        const uint32_t end = static_cast<uint32_t>(str_bytes_.size());
        if (!strings.emplace(HashKey(text), end).second) continue;
        str_offsets_.push_back(end);
        str_bytes_.insert(str_bytes_.end(), text.begin(), text.end());
        str_bytes_.push_back(0);
    }

    std::vector<uint32_t> from_a = other.fixup_a_, from_b = other.fixup_b_;
    std::sort(from_a.begin(), from_a.end());
    std::sort(from_b.begin(), from_b.end());
    // A fixup is the payload offset of its dword plus 8.
    const auto move_fixups = [](const std::vector<uint32_t>& from, const Object& object,
                                uint32_t to, std::vector<uint32_t>& out) {
        const uint32_t first = object.offset + 8;
        for (auto it = std::lower_bound(from.begin(), from.end(), first);
             it != from.end() && *it - first < object.size; ++it)
            out.push_back(*it - first + to + 8);
    };

    MergeResult result;
    auto mine = index_names(*this);
    const auto shipped =
        stock ? index_names(*stock) : std::unordered_map<std::string, size_t>{};
    for (const Object& object : other.objects_) {
        std::vector<uint8_t> record = bytes(other, object);
        if (record.size() < kRecordHead) continue;
        const std::string key = HashKey(object.name);
        const auto here = mine.find(key);
        uint32_t offset = 0;
        if (here == mine.end()) {
            offset = AddObject(object.name, std::move(record));
            mine.emplace(key, objects_.size() - 1);
            ++result.added;
        } else {
            const Object& own = objects_[here->second];
            const std::vector<uint8_t> current = bytes(*this, own);
            if (SameRecord(current, record)) continue;
            const auto original = shipped.find(key);
            const std::vector<uint8_t> before =
                original == shipped.end() ? std::vector<uint8_t>{}
                                          : bytes(*stock, stock->objects_[original->second]);
            if (SameRecord(before, record)) continue;
            if (!SameRecord(before, current)) {
                if (key == kSongList) {
                    std::vector<uint8_t> joined = JoinSongLists(before, current, record);
                    if (!joined.empty()) {
                        if (!SameRecord(joined, current)) {
                            ReplaceObject(own.name, std::move(joined));
                            ++result.replaced;
                        }
                        continue;
                    }
                }
                result.kept.push_back(object.name);
                continue;
            }
            offset = ReplaceObject(own.name, std::move(record));
            ++result.replaced;
        }
        move_fixups(from_a, object, offset, fixup_a_);
        move_fixups(from_b, object, offset, fixup_b_);
    }
    return result;
}

std::vector<uint8_t> AudioDat::Serialize() const {
    std::vector<uint8_t> out;
    out.reserve(payload_.size() + str_bytes_.size() + objects_.size() * 24 + 64);

    PushBE32(out, version_);
    PushBE32(out, static_cast<uint32_t>(payload_.size()));
    out.insert(out.end(), payload_.begin(), payload_.end());

    const uint32_t section =
        4 + 4 * static_cast<uint32_t>(str_offsets_.size()) + static_cast<uint32_t>(str_bytes_.size());
    PushBE32(out, section);
    PushBE32(out, static_cast<uint32_t>(str_offsets_.size()));
    for (uint32_t offset : str_offsets_) PushBE32(out, offset);
    out.insert(out.end(), str_bytes_.begin(), str_bytes_.end());

    PushBE32(out, static_cast<uint32_t>(objects_.size()));
    PushBE32(out, name_blob_size_);
    for (const Object& object : objects_) {
        out.push_back(static_cast<uint8_t>(object.name.size()));
        out.insert(out.end(), object.name.begin(), object.name.end());
        PushBE32(out, object.offset);
        PushBE32(out, object.size);
    }

    for (const std::vector<uint32_t>* list : {&fixup_a_, &fixup_b_}) {
        PushBE32(out, static_cast<uint32_t>(list->size()));
        for (uint32_t offset : *list) PushBE32(out, offset);
    }
    return out;
}

}  // namespace mc::music
