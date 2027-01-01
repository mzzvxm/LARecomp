#include "content_merge.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <sstream>

namespace mc::modloader::merge {

namespace {

// .strtbl, little endian:
//   u32 languages; u32 offset[languages] (absolute; a block that ends where it
//   starts is empty); u32 unk; u32 keys; key[]: u32 len, len chars, NUL
//   language block: u32 count; entry[]: u32 hash, u16 flags, u32 font length,
//   font, u32 text units (with the NUL), units * 2 bytes, f32, f32, u8, u8
constexpr uint32_t kMaxLanguages = 32;

struct Entry {
    uint32_t hash = 0;
    Bytes raw;  // the whole record, hash included
};

struct Table {
    uint32_t unk = 0;
    std::vector<std::string> keys;
    std::vector<std::vector<Entry>> languages;
};

class Cursor {
 public:
    Cursor(const Bytes& data, size_t at, size_t end) : data_(data), at_(at), end_(end) {}
    bool Skip(size_t count) {
        if (end_ - at_ < count) return false;
        at_ += count;
        return true;
    }
    bool U32(uint32_t& out) {
        if (end_ - at_ < 4) return false;
        out = static_cast<uint32_t>(data_[at_]) | (static_cast<uint32_t>(data_[at_ + 1]) << 8) |
              (static_cast<uint32_t>(data_[at_ + 2]) << 16) |
              (static_cast<uint32_t>(data_[at_ + 3]) << 24);
        at_ += 4;
        return true;
    }
    size_t at() const { return at_; }

 private:
    const Bytes& data_;
    size_t at_;
    size_t end_;
};

bool Parse(const Bytes& data, Table& table, std::string& error) {
    const auto fail = [&](const char* why) {
        error = why;
        return false;
    };
    Cursor head(data, 0, data.size());
    uint32_t languages = 0;
    if (!head.U32(languages) || languages == 0 || languages > kMaxLanguages)
        return fail("not a string table");
    std::vector<uint32_t> offsets(languages);
    for (uint32_t& offset : offsets)
        if (!head.U32(offset)) return fail("cut inside the language offsets");
    uint32_t keys = 0;
    if (!head.U32(table.unk) || !head.U32(keys) || keys > data.size() / 5)
        return fail("bad key count");
    table.keys.reserve(keys);
    for (uint32_t i = 0; i < keys; ++i) {
        uint32_t length = 0;
        if (!head.U32(length) || length >= data.size()) return fail("bad key length");
        const size_t at = head.at();
        if (!head.Skip(size_t{length} + 1)) return fail("cut inside a key");
        table.keys.emplace_back(reinterpret_cast<const char*>(data.data() + at), length);
    }
    table.languages.assign(languages, {});
    for (uint32_t i = 0; i < languages; ++i) {
        const size_t begin = offsets[i];
        const size_t end = i + 1 < languages ? offsets[i + 1] : data.size();
        if (end <= begin) continue;
        if (end > data.size()) return fail("language block past the end");
        Cursor block(data, begin, end);
        uint32_t count = 0;
        if (!block.U32(count) || count > (end - begin) / 24) return fail("bad entry count");
        table.languages[i].reserve(count);
        for (uint32_t n = 0; n < count; ++n) {
            const size_t at = block.at();
            Entry entry;
            uint32_t font = 0, units = 0;
            if (!block.U32(entry.hash) || !block.Skip(2) || !block.U32(font) || !block.Skip(font) ||
                !block.U32(units) || units > data.size() || !block.Skip(size_t{units} * 2 + 10))
                return fail("cut inside an entry");
            entry.raw.assign(data.begin() + at, data.begin() + block.at());
            table.languages[i].push_back(std::move(entry));
        }
        if (block.at() != end) return fail("language block longer than its entries");
    }
    return true;
}

void Put32(Bytes& out, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

Bytes Build(const Table& table) {
    std::vector<Bytes> blocks;
    for (const auto& language : table.languages) {
        Bytes block;
        if (!language.empty()) {
            Put32(block, static_cast<uint32_t>(language.size()));
            for (const Entry& entry : language)
                block.insert(block.end(), entry.raw.begin(), entry.raw.end());
        }
        blocks.push_back(std::move(block));
    }
    Bytes keys;
    for (const std::string& key : table.keys) {
        Put32(keys, static_cast<uint32_t>(key.size()));
        keys.insert(keys.end(), key.begin(), key.end());
        keys.push_back(0);
    }
    const uint32_t languages = static_cast<uint32_t>(table.languages.size());
    uint32_t cursor = 4 + 4 * languages + 8 + static_cast<uint32_t>(keys.size());
    Bytes out;
    Put32(out, languages);
    for (const Bytes& block : blocks) {
        Put32(out, cursor);
        cursor += static_cast<uint32_t>(block.size());
    }
    Put32(out, table.unk);
    Put32(out, static_cast<uint32_t>(table.keys.size()));
    out.insert(out.end(), keys.begin(), keys.end());
    for (const Bytes& block : blocks) out.insert(out.end(), block.begin(), block.end());
    return out;
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

struct Sample {
    std::string id;    // name and mod
    std::string text;  // "sample" to the closing brace
};

bool ParseSamples(const Bytes& data, std::vector<Sample>& out, std::string& error) {
    const std::string text(data.begin(), data.end());
    size_t at = 0;
    while (true) {
        const size_t begin = text.find_first_not_of(" \t\r\n", at);
        if (begin == std::string::npos || text[begin] == '\0') return true;
        const size_t open = text.find('{', begin);
        const size_t close = open == std::string::npos ? open : text.find('}', open);
        if (close == std::string::npos || text.compare(begin, 6, "sample") != 0) {
            error = "not a list of sample blocks";
            return false;
        }
        std::istringstream body(text.substr(open + 1, close - open - 1));
        std::string word, name, mod;
        while (body >> word) {
            if (word == "name") body >> name;
            else if (word == "mod") body >> mod;
        }
        if (name.empty()) {
            error = "a sample with no name";
            return false;
        }
        out.push_back(Sample{Lower(name) + ' ' + mod, text.substr(begin, close + 1 - begin)});
        at = close + 1;
    }
}

}  // namespace

bool MergeStringTable(const Bytes* stock, const Bytes& under, const Bytes& over, Bytes& out,
                      std::string& error) {
    Table base, below, above;
    if (stock && !Parse(*stock, base, error)) return false;
    if (!Parse(under, below, error) || !Parse(over, above, error)) return false;
    if (below.languages.size() != above.languages.size()) {
        error = "the two tables have different language counts";
        return false;
    }

    std::set<std::string> known;
    for (const std::string& key : below.keys) known.insert(Lower(key));
    for (const std::string& key : above.keys)
        if (known.insert(Lower(key)).second) below.keys.push_back(key);

    for (size_t i = 0; i < below.languages.size(); ++i) {
        std::map<uint32_t, const Bytes*> shipped;
        if (stock && i < base.languages.size())
            for (const Entry& entry : base.languages[i]) shipped[entry.hash] = &entry.raw;
        std::map<uint32_t, size_t> place;
        for (size_t n = 0; n < below.languages[i].size(); ++n)
            place[below.languages[i][n].hash] = n;
        for (const Entry& entry : above.languages[i]) {
            const auto found = place.find(entry.hash);
            if (found == place.end()) {
                place[entry.hash] = below.languages[i].size();
                below.languages[i].push_back(entry);
                continue;
            }
            const auto original = shipped.find(entry.hash);
            if (original != shipped.end() && *original->second == entry.raw) continue;
            below.languages[i][found->second] = entry;
        }
    }
    out = Build(below);
    return true;
}

uint32_t StringKeyHash(const std::string& key) {
    uint32_t hash = 0;
    for (const char c : Lower(key)) {
        hash += static_cast<uint8_t>(c == '\\' ? '/' : c);
        hash += hash << 10;
        hash ^= hash >> 6;
    }
    hash += hash << 3;
    hash ^= hash >> 11;
    hash += hash << 15;
    return hash;
}

bool StringKeys(const Bytes& table, std::set<uint32_t>& hashes, std::string& error) {
    Table parsed;
    if (!Parse(table, parsed, error)) return false;
    for (const Entry& entry : parsed.languages[0]) hashes.insert(entry.hash);
    return true;
}

std::u16string StringText(const Bytes& table, const std::string& key) {
    Table parsed;
    std::string error;
    std::u16string text;
    if (!Parse(table, parsed, error)) return text;
    const uint32_t hash = StringKeyHash(key);
    for (const Entry& entry : parsed.languages[0]) {
        if (entry.hash != hash) continue;
        // Parse checked the lengths.
        Cursor cursor(entry.raw, 6, entry.raw.size());
        uint32_t font = 0, units = 0;
        if (!cursor.U32(font) || !cursor.Skip(font) || !cursor.U32(units)) return text;
        for (uint32_t i = 0; i < units; ++i) {
            const size_t at = cursor.at() + 2 * i;
            const char16_t unit =
                static_cast<char16_t>(entry.raw[at] | (entry.raw[at + 1] << 8));
            if (unit == 0) break;
            text.push_back(unit);
        }
        return text;
    }
    return text;
}

Bytes BuildStringTable(const std::vector<std::pair<std::string, std::u16string>>& texts) {
    constexpr size_t kLanguages = 11;
    constexpr uint32_t kShippedUnk = 512;
    constexpr uint32_t kOne = 0x3F800000;  // both text scales
    const std::string font = "nofont";
    Table table;
    table.unk = kShippedUnk;
    std::vector<Entry> entries;
    for (const auto& [key, text] : texts) {
        table.keys.push_back(key);
        Entry entry;
        entry.hash = StringKeyHash(key);
        Put32(entry.raw, entry.hash);
        entry.raw.insert(entry.raw.end(), {1, 0});  // flags; 0 drops the entry
        Put32(entry.raw, static_cast<uint32_t>(font.size()));
        entry.raw.insert(entry.raw.end(), font.begin(), font.end());
        Put32(entry.raw, static_cast<uint32_t>(text.size() + 1));
        for (const char16_t unit : text + u'\0') {
            entry.raw.push_back(static_cast<uint8_t>(unit));
            entry.raw.push_back(static_cast<uint8_t>(unit >> 8));
        }
        Put32(entry.raw, kOne);
        Put32(entry.raw, kOne);
        entry.raw.insert(entry.raw.end(), {0, 0});
        entries.push_back(std::move(entry));
    }
    table.languages.assign(kLanguages, entries);
    return Build(table);
}

bool MergeSampleList(const Bytes& under, const Bytes& over, Bytes& out, std::string& error) {
    std::vector<Sample> below, above;
    if (!ParseSamples(under, below, error) || !ParseSamples(over, above, error)) return false;
    for (Sample& sample : above) {
        const auto same = std::find_if(below.begin(), below.end(),
                                       [&](const Sample& s) { return s.id == sample.id; });
        if (same != below.end()) *same = std::move(sample);
        else below.push_back(std::move(sample));
    }
    std::string text;
    for (const Sample& sample : below) text += sample.text + "\r\n";
    out.assign(text.begin(), text.end());
    return true;
}

namespace {

struct VehicleBlock {
    bool vehicle = false;  // else a manufacturer
    std::string name;      // lowercased
    std::string maker;
    std::string text;      // the keyword to the closing brace
    std::string words;     // the same with the spacing evened out, to compare
};

bool ParseVehicleList(const Bytes& data, std::vector<VehicleBlock>& out, std::string& error) {
    if (data.size() > kMaxVehicleListBytes) {
        error = "vehicle list exceeds 1 MiB";
        return false;
    }
    constexpr const char* kSpace = " \t\r\n";
    std::string text(data.begin(), data.end());
    if (text.find_first_not_of('\0', text.find('\0')) != std::string::npos) {
        error = "text after a null byte";
        return false;
    }
    text.resize(std::min(text.size(), text.find('\0')));
    if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
    out.clear();
    // Comments blanked, for finding blocks: a brace after ';' is not one to the game.
    std::string bare = text;
    for (size_t pos = 0; (pos = bare.find(';', pos)) != std::string::npos;) {
        const size_t stop = std::min(bare.find('\n', pos), bare.size());
        std::fill(bare.begin() + pos, bare.begin() + stop, ' ');
        pos = stop;
    }
    for (size_t at = 0;;) {
        const size_t begin = bare.find_first_not_of(kSpace, at);
        if (begin == std::string::npos) return true;
        const size_t open = bare.find('{', begin);
        if (open == std::string::npos) {
            error = "text outside a block";
            return false;
        }
        std::istringstream head(bare.substr(begin, open - begin));
        std::string keyword, more;
        head >> keyword;
        keyword = Lower(keyword);
        if ((keyword != "vehicle" && keyword != "manufacturer") || head >> more) {
            error = "not a list of Vehicle and Manufacturer blocks";
            return false;
        }
        const size_t close = bare.find('}', open);
        // The last block may end with the file.
        const size_t end = std::min(close, text.size());
        if (bare.substr(open + 1, end - open - 1).find('{') != std::string::npos) {
            error = "a block that is not closed";
            return false;
        }
        VehicleBlock block;
        block.vehicle = keyword == "vehicle";
        // A brace the file lacks goes on a line of its own: the last line may be a comment.
        block.text = text.substr(begin, end - begin) + (close == std::string::npos ? "\r\n}" : "}");
        const std::string fields = bare.substr(open + 1, end - open - 1);
        std::istringstream body(fields);
        for (std::string word; body >> word;) {
            if (block.vehicle && Lower(word) == "manufacturer") {
                if (!(body >> more) || !block.maker.empty()) {
                    error = "missing or repeated manufacturer";
                    return false;
                }
                block.maker = Lower(more);
                word += ' ' + block.maker;
            } else if (block.name.empty() && Lower(word) == "name" && body >> more) {
                block.name = Lower(more);
                word += ' ' + block.name;
            }
            block.words += word + ' ';
        }
        if (block.name.size() > 255 || block.maker.size() > 255) {
            error = "vehicle or manufacturer name is too long";
            return false;
        }
        if (block.name.empty()) {
            error = "a block with no name";
            return false;
        }
        if (out.size() >= 4096) {
            error = "too many vehicle list blocks";
            return false;
        }
        out.push_back(std::move(block));
        if (close == std::string::npos) return true;
        at = close + 1;
    }
}

// sub_82396D18 and sub_823964C0 read a block by position and do not look at the keys: a maker is a name, a
// vehicle is up to two flags, then name, police description, class and maker. Whatever follows is skipped to
// the closing brace. With one of these absent the reader takes the next token for it and runs past the file.
bool FitsTheGame(const VehicleBlock& block) {
    std::vector<std::string> words;
    std::istringstream in(block.words);
    for (std::string word; in >> word;) words.push_back(Lower(word));
    if (!block.vehicle) return words.size() >= 2 && words[0] == "name";
    size_t at = 0;
    if (!words.empty() && words[0] == "notforsale") at = 1;
    // The other flag: one word before the name.
    if (at + 1 < words.size() && words[at] != "name" && words[at + 1] == "name") ++at;
    constexpr const char* kKeys[] = {"name", "policedesc", "class", "manufacturer"};
    for (const char* key : kKeys) {
        if (at + 1 >= words.size() || words[at] != key) return false;
        at += 2;
    }
    return true;
}

Bytes WriteVehicleList(const std::vector<VehicleBlock>& blocks) {
    std::string text;
    for (const bool vehicles : {false, true})
        for (const VehicleBlock& block : blocks)
            if (block.vehicle == vehicles) text += block.text + "\r\n";
    return Bytes(text.begin(), text.end());
}

}  // namespace

bool MergeVehicleList(const Bytes* stock, const Bytes& under, const Bytes& over, Bytes& out,
                      std::string& error) {
    std::vector<VehicleBlock> shipped, below, above;
    if ((stock && !ParseVehicleList(*stock, shipped, error)) ||
        !ParseVehicleList(under, below, error) || !ParseVehicleList(over, above, error))
        return false;
    using Key = std::pair<bool, std::string>;
    std::map<Key, size_t> index;
    std::map<Key, std::string> originals;
    for (auto& block : shipped)
        originals.emplace(Key{block.vehicle, block.name}, std::move(block.words));
    std::vector<VehicleBlock> merged;
    for (auto* layer : {&below, &above}) {
        for (auto& block : *layer) {
            const Key key{block.vehicle, block.name};
            const auto [it, added] = index.emplace(key, merged.size());
            if (added) {
                merged.push_back(std::move(block));
            } else if (layer == &above) {
                const auto original = originals.find(key);
                if (original == originals.end() || original->second != block.words)
                    merged[it->second] = std::move(block);
            }
        }
    }
    out = WriteVehicleList(merged);
    return true;
}

bool VehicleNames(const Bytes& list, std::vector<std::string>& names, std::string& error) {
    std::vector<VehicleBlock> blocks;
    names.clear();
    if (!ParseVehicleList(list, blocks, error)) return false;
    for (VehicleBlock& block : blocks)
        if (block.vehicle) names.push_back(std::move(block.name));
    return true;
}

bool LeaveOutMisfits(const Bytes& in, Bytes& out, std::vector<std::string>& left_out,
                     std::string& error) {
    std::vector<VehicleBlock> blocks;
    left_out.clear();
    if (!ParseVehicleList(in, blocks, error)) return false;
    std::erase_if(blocks, [&](const VehicleBlock& block) {
        if (FitsTheGame(block)) return false;
        left_out.push_back(block.name);
        return true;
    });
    out = left_out.empty() ? in : WriteVehicleList(blocks);
    return true;
}

bool RemoveVehicles(const Bytes& in, const std::set<std::string>& names, Bytes& out,
                    std::string& error) {
    std::vector<VehicleBlock> blocks;
    if (!ParseVehicleList(in, blocks, error)) return false;
    std::erase_if(blocks, [&](const VehicleBlock& b) { return b.vehicle && names.contains(b.name); });
    out = WriteVehicleList(blocks);
    return true;
}

bool KeepVehicles(const Bytes& in, const std::function<bool(const std::string&)>& has_model,
                  Bytes& out, std::vector<std::string>& removed, std::string& error) {
    std::vector<VehicleBlock> blocks;
    removed.clear();
    if (!ParseVehicleList(in, blocks, error)) return false;
    std::vector<VehicleBlock> kept;
    for (VehicleBlock& block : blocks) {
        if (block.vehicle && !has_model(block.name)) removed.push_back(std::move(block.name));
        else kept.push_back(std::move(block));
    }
    out = WriteVehicleList(kept);
    return true;
}

bool BuildVehicleLists(const VehicleLists& game, std::vector<VehicleInput>& mods,
                       VehicleLists& out, const std::function<bool(const std::string&)>& installed,
                       bool reserve_gtr, std::string& error) {
    using Blocks = std::vector<VehicleBlock>;
    std::array<Blocks, kLastVehicleList + 1> lists;
    std::array<size_t, kLastVehicleList + 1> copies{};
    std::map<std::string, std::pair<int, size_t>> makers;
    std::set<std::string> changed_makers;
    std::map<std::string, std::pair<int, size_t>> cars;
    size_t car_count = 0, maker_count = 0;
    out = {};
    for (int n = 0; n <= kLastVehicleList; ++n) {
        if (!ParseVehicleList(game[n], lists[n], error)) return false;
        for (size_t i = 0; i < lists[n].size(); ++i) {
            const auto& b = lists[n][i];
            if (b.vehicle) {
                cars.try_emplace(b.name, n, i);
                ++car_count;
            } else {
                makers.try_emplace(b.name, n, i);
                ++maker_count;
            }
        }
    }
    // The restore runs after the mod archives have been mounted.
    if (reserve_gtr && !cars.contains("vp_nsn_gtr_08")) ++car_count;
    for (auto& mod : mods) {
        if (mod.number < 0) {
            error = "invalid vehicle list number";
            return false;
        }
        mod.warning.clear();
        mod.passthrough = false;
        ++copies[std::min(mod.number, kLastVehicleList)];
    }
    std::vector<Blocks> parsed(mods.size());
    for (size_t i = 0; i < mods.size(); ++i) {
        auto& mod = mods[i];
        const int n = std::min(mod.number, kLastVehicleList);
        if (!ParseVehicleList(mod.data, parsed[i], mod.warning)) {
            parsed[i].clear();
            mod.passthrough = mod.number == n && copies[n] == 1 &&
                              mod.data.size() <= kMaxVehicleListBytes;
        }
    }

    // The game reads makers before cars within each list. Keep declarations
    // even when every car from the same file has already been supplied.
    for (int n = 0; n <= kLastVehicleList; ++n) {
        for (size_t i = 0; i < mods.size(); ++i) {
            auto& mod = mods[i];
            if (std::min(mod.number, kLastVehicleList) != n) continue;
            for (auto& b : parsed[i]) {
                if (b.vehicle || changed_makers.contains(b.name)) continue;
                if (const auto found = makers.find(b.name); found != makers.end()) {
                    if (found->second.first == n) {
                        auto& original = lists[n][found->second.second];
                        if (original.words != b.words) {
                            changed_makers.insert(b.name);
                            original = std::move(b);
                        }
                    }
                    continue;
                }
                if (maker_count >= 255) {
                    mod.warning = "manufacturer limit reached";
                    continue;
                }
                makers.try_emplace(b.name, n, lists[n].size());
                changed_makers.insert(b.name);
                ++maker_count;
                lists[n].push_back(std::move(b));
            }
        }
    }

    std::set<std::string> changed;
    for (size_t i = 0; i < mods.size(); ++i) {
        auto& mod = mods[i];
        const int n = std::min(mod.number, kLastVehicleList);
        for (auto& b : parsed[i]) {
            if (!b.vehicle || changed.contains(b.name)) continue;
            const auto existing = cars.find(b.name);
            if (existing != cars.end() && existing->second.first != n) continue;
            const auto maker = makers.find(b.maker);
            if (maker == makers.end() || maker->second.first > n) {
                mod.warning = "undeclared manufacturer for " + b.name;
                continue;
            }
            if (existing != cars.end()) {
                auto& original = lists[n][existing->second.second];
                if (original.words == b.words) continue;
                changed.insert(b.name);
                original = std::move(b);
                continue;
            }
            if (installed && !installed(b.name)) {
                mod.warning = "no installed vehicle for " + b.name;
                continue;
            }
            const bool restored = reserve_gtr && b.name == "vp_nsn_gtr_08";
            if (!restored && car_count >= 1000) {
                mod.warning = "vehicle limit reached";
                continue;
            }
            if (!restored) ++car_count;
            changed.insert(b.name);
            lists[n].push_back(std::move(b));
        }
    }
    for (int n = 0; n <= kLastVehicleList; ++n) {
        if (!copies[n]) continue;
        out[n] = WriteVehicleList(lists[n]);
        if (out[n].size() > kMaxVehicleListBytes) {
            error = "combined vehicle list exceeds 1 MiB";
            return false;
        }
    }
    return true;
}

int VehicleListNumber(const std::string& archive_path) {
    constexpr std::string_view kPrefix = "tune/vehicle/vehicle", kSuffix = ".lst";
    const std::string path = Lower(archive_path);
    if (!path.starts_with(kPrefix) || !path.ends_with(kSuffix)) return -1;
    const size_t digits = path.size() - kPrefix.size() - kSuffix.size();
    if (digits == 0) return 0;
    if (digits != 4) return -1;
    int number = 0;
    for (size_t i = 0; i < digits; ++i) {
        const char c = path[kPrefix.size() + i];
        if (c < '0' || c > '9') return -1;
        number = number * 10 + (c - '0');
    }
    return number == 0 ? -1 : number;
}

bool FillEmptyPortuguese(const Bytes& in, Bytes& out, std::string& error) {
    constexpr size_t kEnglish = 0, kPortuguese = 5;
    error.clear();
    Table table;
    if (!Parse(in, table, error)) return false;
    if (table.languages.size() <= kPortuguese || !table.languages[kPortuguese].empty() ||
        table.languages[kEnglish].empty())
        return false;
    table.languages[kPortuguese] = table.languages[kEnglish];
    out = Build(table);
    return true;
}

namespace {

// A wheel list: names, some of them followed by a braced block of more names.
struct ListNode {
    std::string name;
    bool block = false;
    std::vector<ListNode> children;
};

std::string LowerName(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool ParseWheelList(const Bytes& in, std::vector<ListNode>& out, std::string& error) {
    out.clear();
    std::vector<ListNode> open{ListNode{}};  // the root, then each open block
    for (size_t at = 0; at < in.size();) {
        const char c = static_cast<char>(in[at]);
        if (c == '\0' || std::isspace(static_cast<unsigned char>(c))) {
            ++at;
        } else if (c == '{') {
            std::vector<ListNode>& names = open.back().children;
            if (names.empty() || names.back().block) {
                error = "a block without a name";
                return false;
            }
            ListNode block = std::move(names.back());
            names.pop_back();
            block.block = true;
            open.push_back(std::move(block));
            ++at;
        } else if (c == '}') {
            if (open.size() == 1) {
                error = "a closing brace too many";
                return false;
            }
            ListNode done = std::move(open.back());
            open.pop_back();
            open.back().children.push_back(std::move(done));
            ++at;
        } else {
            std::string name;
            while (at < in.size() && in[at] != 0 && in[at] != '{' && in[at] != '}' &&
                   !std::isspace(static_cast<unsigned char>(in[at]))) {
                name.push_back(static_cast<char>(in[at++]));
            }
            open.back().children.push_back(ListNode{std::move(name), false, {}});
        }
    }
    if (open.size() != 1) {
        error = "a block is not closed";
        return false;
    }
    out = std::move(open.front().children);
    return true;
}

ListNode* FindNode(std::vector<ListNode>& nodes, const std::string& name) {
    const std::string wanted = LowerName(name);
    for (ListNode& node : nodes)
        if (LowerName(node.name) == wanted) return &node;
    return nullptr;
}

void WriteNodes(const std::vector<ListNode>& nodes, size_t depth, std::string& out) {
    for (const ListNode& node : nodes) {
        out.append(depth, '\t').append(node.name).append("\r\n");
        if (!node.block) continue;
        out.append(depth, '\t').append("{\r\n");
        WriteNodes(node.children, depth + 1, out);
        out.append(depth, '\t').append("}\r\n");
    }
}

}  // namespace

bool AppendWheelEntries(const std::vector<Bytes>& catalog, const Bytes& extra, Bytes& tail,
                        size_t& added, std::string& error) {
    added = 0;
    std::vector<ListNode> incoming, last;
    if (!ParseWheelList(extra, incoming, error) || !ParseWheelList(tail, last, error))
        return false;

    // What is named already: "section/name", and "section/name/child".
    std::set<std::string> known;
    const auto learn = [&known](std::vector<ListNode>& sections) {
        for (ListNode& section : sections) {
            for (const ListNode& entry : section.children) {
                const std::string path = LowerName(section.name) + "/" + LowerName(entry.name);
                known.insert(path);
                for (const ListNode& child : entry.children)
                    known.insert(path + "/" + LowerName(child.name));
            }
        }
    };
    for (const Bytes& list : catalog) {
        std::vector<ListNode> sections;
        std::string ignored;  // a list nobody can parse names nothing
        if (ParseWheelList(list, sections, ignored)) learn(sections);
    }
    learn(last);

    // The game reads the three sections in this order and expects all of them.
    std::vector<ListNode> result;
    for (const char* name : {"tires", "rims", "brakes"}) {
        ListNode* have = FindNode(last, name);
        result.push_back(have ? std::move(*have) : ListNode{name, true, {}});
        result.back().block = true;
    }

    for (const ListNode& section : incoming) {
        ListNode* target = FindNode(result, section.name);
        if (!target) continue;
        for (const ListNode& entry : section.children) {
            const std::string path = LowerName(section.name) + "/" + LowerName(entry.name);
            const bool fresh = !known.contains(path);
            ListNode addition{entry.name, entry.block, {}};
            for (const ListNode& child : entry.children) {
                if (!known.insert(path + "/" + LowerName(child.name)).second) continue;
                addition.children.push_back(child);
                ++added;
            }
            if (!fresh && addition.children.empty()) continue;
            if (fresh) {
                known.insert(path);
                ++added;
            }
            ListNode* same = FindNode(target->children, entry.name);
            if (!same) {
                target->children.push_back(std::move(addition));
            } else {
                same->block = same->block || addition.block;
                for (ListNode& child : addition.children)
                    same->children.push_back(std::move(child));
            }
        }
    }

    std::string text;
    WriteNodes(result, 0, text);
    tail.assign(text.begin(), text.end());
    return true;
}

namespace {

// A word or a brace of a wheel list, and where it is.
struct ListToken {
    size_t at = 0;
    size_t end = 0;
    std::string text;
};

std::vector<ListToken> ListTokens(const Bytes& in) {
    std::vector<ListToken> tokens;
    for (size_t at = 0; at < in.size();) {
        const char c = static_cast<char>(in[at]);
        if (c == '\0' || std::isspace(static_cast<unsigned char>(c))) {
            ++at;
        } else if (c == '{' || c == '}') {
            tokens.push_back(ListToken{at, at + 1, std::string(1, c)});
            ++at;
        } else {
            size_t end = at;
            while (end < in.size() && in[end] != 0 && in[end] != '{' && in[end] != '}' &&
                   !std::isspace(static_cast<unsigned char>(in[end]))) {
                ++end;
            }
            tokens.push_back(ListToken{at, end, std::string(in.begin() + at, in.begin() + end)});
            at = end;
        }
    }
    return tokens;
}

// The tokens of the top-level "rims" block: [open brace, close brace]. False
// when the list has none, or does not close it.
bool FindRimsBlock(const std::vector<ListToken>& tokens, size_t& open, size_t& close) {
    int depth = 0;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const std::string& token = tokens[i].text;
        if (token == "{") {
            ++depth;
        } else if (token == "}") {
            --depth;
        } else if (depth == 0 && token == "rims" && i + 1 < tokens.size() &&
                   tokens[i + 1].text == "{") {
            open = i + 1;
            int inner = 0;
            for (size_t j = open; j < tokens.size(); ++j) {
                if (tokens[j].text == "{") {
                    ++inner;
                } else if (tokens[j].text == "}" && --inner == 0) {
                    close = j;
                    return true;
                }
            }
            return false;
        }
    }
    return false;
}

}  // namespace

std::vector<std::string> RimNames(const Bytes& list) {
    std::vector<std::string> rims;
    const std::vector<ListToken> tokens = ListTokens(list);
    size_t open = 0, close = 0;
    if (!FindRimsBlock(tokens, open, close)) return rims;
    int depth = 0;
    for (size_t i = open + 1; i < close; ++i) {
        const std::string& token = tokens[i].text;
        if (token == "{") {
            ++depth;
        } else if (token == "}") {
            --depth;
        } else if (depth == 0 && !(i + 1 < close && tokens[i + 1].text == "{")) {
            rims.push_back(token);
        }
    }
    return rims;
}

bool ReplaceRims(const Bytes& in, const std::vector<std::string>& rims, Bytes& out,
                 std::string& error) {
    const std::vector<ListToken> tokens = ListTokens(in);
    size_t open = 0, close = 0;
    if (!FindRimsBlock(tokens, open, close)) {
        error = "no rims block";
        return false;
    }
    const bool crlf = std::search(in.begin(), in.end(), std::begin("\r\n"),
                                  std::end("\r\n") - 1) != in.end();
    const std::string newline = crlf ? "\r\n" : "\n";
    std::string block = newline;
    for (const std::string& rim : rims) block.append("\t").append(rim).append(newline);

    out.assign(in.begin(), in.begin() + tokens[open].end);
    out.insert(out.end(), block.begin(), block.end());
    out.insert(out.end(), in.begin() + tokens[close].at, in.end());
    return true;
}

RimOrder KeepRimOrder(const std::vector<std::string>& remembered,
                      const std::vector<std::string>& installed) {
    RimOrder order;
    const std::set<std::string> have(installed.begin(), installed.end());
    std::set<std::string> seen;
    for (const std::string& name : remembered)
        if (!name.empty() && seen.insert(name).second) order.remembered.push_back(name);
    for (const std::string& name : installed)
        if (seen.insert(name).second) order.remembered.push_back(name);

    // Past the last installed name the catalog simply ends: a car whose rim
    // lies there asks for one past the count, which the game takes as the car's
    // own rim.
    size_t end = order.remembered.size();
    while (end > 0 && !have.contains(order.remembered[end - 1])) --end;
    order.catalog.assign(order.remembered.begin(),
                         order.remembered.begin() + static_cast<std::ptrdiff_t>(end));
    for (const std::string& name : order.catalog)
        if (!have.contains(name)) order.absent.push_back(name);
    return order;
}

uint32_t MoveRimIndex(const std::vector<std::string>& native,
                      const std::vector<std::string>& catalog, uint32_t index) {
    if (index >= native.size()) return kRimByName;
    const auto found = std::find(catalog.begin(), catalog.end(), native[index]);
    return found == catalog.end() ? kRimByName : static_cast<uint32_t>(found - catalog.begin());
}

bool AddStreamableNames(const Bytes& base, const std::vector<std::string>& names, Bytes& out,
                        size_t& added, std::string& error) {
    added = 0;
    const std::string text(base.begin(), base.end());
    // The closing brace: the last line that starts with one.
    size_t close = std::string::npos;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        size_t first = at;
        while (first < end && (text[first] == ' ' || text[first] == '\t')) ++first;
        if (first < end && text[first] == '}') close = at;
        at = end + 1;
    }
    if (close == std::string::npos) {
        error = "the list has no closing brace";
        return false;
    }

    const auto trimmed = [](std::string line) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        size_t first = 0;
        while (first < line.size() && std::isspace(static_cast<unsigned char>(line[first]))) ++first;
        return line.substr(first);
    };
    std::set<std::string> listed;
    for (size_t at = 0; at < close;) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos || end > close) end = close;
        listed.insert(Lower(trimmed(text.substr(at, end - at))));
        at = end + 1;
    }

    // The file's own line ending, and its space after the name.
    const bool crlf = text.find("\r\n") != std::string::npos;
    std::string insert;
    for (const std::string& name : names) {
        const std::string key = Lower(name);
        if (key.empty() || !listed.insert(key).second) continue;
        insert += name + " " + (crlf ? "\r\n" : "\n");
        ++added;
    }
    const std::string result = text.substr(0, close) + insert + text.substr(close);
    out.assign(result.begin(), result.end());
    return true;
}

std::vector<std::string> StreamableNames(const Bytes& list) {
    std::vector<std::string> names;
    const std::string text(list.begin(), list.end());
    bool inside = false;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        size_t first = at, last = end;
        while (first < last && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
        while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
        at = end + 1;
        if (first == last) continue;
        if (text[first] == '{') {
            inside = true;
        } else if (text[first] == '}') {
            inside = false;
        } else if (inside) {
            names.push_back(text.substr(first, last - first));
        }
    }
    return names;
}

bool CombineStreamables(const std::vector<Bytes>& lists, const std::vector<std::string>& more, Bytes& out,
                        size_t& used, size_t& added, std::string& error) {
    error = "there is no list";
    for (used = 0; used < lists.size(); ++used) {
        std::vector<std::string> names;
        for (size_t i = 0; i < lists.size(); ++i) {
            if (i == used) continue;
            const std::vector<std::string> theirs = StreamableNames(lists[i]);
            names.insert(names.end(), theirs.begin(), theirs.end());
        }
        names.insert(names.end(), more.begin(), more.end());
        if (AddStreamableNames(lists[used], names, out, added, error)) return true;
    }
    return false;
}

Kind KindOf(const std::string& archive_path) {
    const std::string path = Lower(archive_path);
    if (path.starts_with("ui/") && path.ends_with(".strtbl")) return Kind::kStringTable;
    if (path.starts_with("tune/vehicle/car_performance_sample") && path.ends_with(".lst"))
        return Kind::kSampleList;
    const int list = VehicleListNumber(path);
    if (list >= 0 && list <= kLastVehicleList) return Kind::kVehicleList;
    return Kind::kNone;
}

bool Merge(Kind kind, const Bytes* stock, const Bytes& under, const Bytes& over, Bytes& out,
           std::string& error) {
    switch (kind) {
        case Kind::kStringTable: return MergeStringTable(stock, under, over, out, error);
        case Kind::kSampleList: return MergeSampleList(under, over, out, error);
        case Kind::kVehicleList: return MergeVehicleList(stock, under, over, out, error);
        case Kind::kNone: break;
    }
    error = "no merge for this kind of file";
    return false;
}

}  // namespace mc::modloader::merge
