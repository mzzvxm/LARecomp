#include "decal_library.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>

#include "decal_image.h"

namespace larecomp::decals {
namespace fs = std::filesystem;
namespace {

constexpr size_t kRecentTex = 48;  // about 19 MB
constexpr const char* kIndexHead = "larecomp decals 1";

std::string Utf8(const fs::path& path) {
    const auto text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}
fs::path FromUtf8(const std::string& text) {
    return fs::path(std::u8string(text.begin(), text.end()));
}

bool ReadFile(const fs::path& path, Bytes& out, uint64_t max_bytes) {
    std::error_code ec;
    const uint64_t size = fs::file_size(path, ec);
    if (ec || size > max_bytes) return false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.resize(size_t(size));
    f.read(reinterpret_cast<char*>(out.data()), std::streamsize(size));
    return f.gcount() == std::streamsize(size);
}

// Whole or not at all.
bool WriteFile(const fs::path& path, const void* data, size_t size) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    fs::path part = path;
    part += ".part";
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        f.write(static_cast<const char*>(data), std::streamsize(size));
        f.flush();
        if (!f) {
            f.close();
            fs::remove(part, ec);
            return false;
        }
    }
    fs::rename(part, path, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(part, ignored);
        return false;
    }
    return true;
}

bool IsPictureName(const fs::path& path) {
    std::string ext = Utf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    for (const char* known : {".png", ".jpg", ".jpeg", ".bmp", ".tga", ".dds", ".gif", ".psd"})
        if (ext == known) return true;
    return false;
}

constexpr uint64_t kMaxFileBytes = uint64_t(64) << 20;

int64_t TimeOf(const fs::path& path) {
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    return ec ? 0 : int64_t(t.time_since_epoch().count());
}

}  // namespace

// ------------------------------------------------------------ PictureStore

fs::path PictureStore::PathOf(const Hash& hash, const char* ext) const {
    return dir_ / (ToHex(hash) + ext);
}

bool PictureStore::Put(const Bytes& picture, Hash& hash) {
    if (picture.size() != kPictureBytes) return false;
    hash = HashBytes(picture.data(), picture.size());
    if (Has(hash)) return true;
    const Bytes packed = PackBlocks(picture.data(), picture.size());
    Bytes tex;
    if (!BuildTex(picture, tex)) return false;
    const Bytes packed_tex = PackBlocks(tex.data(), tex.size());
    std::lock_guard<std::mutex> lock(mutex_);
    WriteFile(PathOf(hash, ".tex"), packed_tex.data(), packed_tex.size());
    return WriteFile(PathOf(hash, ".dcl"), packed.data(), packed.size());
}

bool PictureStore::Has(const Hash& hash) const {
    std::error_code ec;
    return fs::is_regular_file(PathOf(hash, ".dcl"), ec);
}

SharedBytes PictureStore::Packed(const Hash& hash) const {
    Bytes packed, picture;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ReadFile(PathOf(hash, ".dcl"), packed, MaxPackedBytes(kPictureBytes))) return nullptr;
    }
    if (!UnpackBlocks(packed.data(), packed.size(), kPictureBytes, picture) ||
        HashBytes(picture.data(), picture.size()) != hash)
        return nullptr;
    return std::make_shared<const Bytes>(std::move(packed));
}

SharedBytes PictureStore::Tex(const Hash& hash) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = recent_.begin(); it != recent_.end(); ++it) {
        if (it->first != hash) continue;
        auto hit = std::move(*it);
        recent_.erase(it);
        recent_.push_back(std::move(hit));
        return recent_.back().second;
    }
    Bytes packed, tex;
    if (!ReadFile(PathOf(hash, ".tex"), packed, MaxPackedBytes(kTexBytes)) ||
        !UnpackBlocks(packed.data(), packed.size(), kTexBytes, tex)) {
        Bytes picture;
        if (!ReadFile(PathOf(hash, ".dcl"), packed, MaxPackedBytes(kPictureBytes)) ||
            !UnpackBlocks(packed.data(), packed.size(), kPictureBytes, picture) ||
            HashBytes(picture.data(), picture.size()) != hash || !BuildTex(picture, tex))
            return nullptr;
        const Bytes again = PackBlocks(tex.data(), tex.size());
        WriteFile(PathOf(hash, ".tex"), again.data(), again.size());
    }
    if (recent_.size() >= kRecentTex) recent_.erase(recent_.begin());
    recent_.emplace_back(hash, std::make_shared<const Bytes>(std::move(tex)));
    return recent_.back().second;
}

void PictureStore::Touch(const Hash& hash) const {
    std::error_code ec;
    fs::last_write_time(PathOf(hash, ".dcl"), fs::file_time_type::clock::now(), ec);
}

void PictureStore::Remove(const Hash& hash) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::erase_if(recent_, [&](const auto& r) { return r.first == hash; });
    std::error_code ec;
    fs::remove(PathOf(hash, ".dcl"), ec);
    fs::remove(PathOf(hash, ".tex"), ec);
}

uint64_t PictureStore::Size() const {
    uint64_t total = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        const uint64_t size = it->file_size(one);
        if (!one) total += size;
    }
    return total;
}

size_t PictureStore::Trim(uint64_t max_bytes, const std::set<Hash>& keep) {
    struct File {
        fs::file_time_type time;
        uint64_t size;
        Hash hash;
    };
    std::vector<File> files;
    uint64_t total = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        // Only this folder's own files are ever looked at or removed.
        File f{};
        if (it->path().extension() != ".dcl" || !FromHex(Utf8(it->path().stem()), f.hash)) continue;
        std::error_code one;
        f.time = it->last_write_time(one);
        f.size = it->file_size(one);
        if (one) continue;
        const uint64_t tex = fs::file_size(PathOf(f.hash, ".tex"), one);
        if (!one) f.size += tex;
        total += f.size;
        files.push_back(f);
    }
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.time < b.time; });
    size_t gone = 0;
    for (const File& f : files) {
        if (total <= max_bytes) break;
        if (keep.contains(f.hash)) continue;
        Remove(f.hash);
        total -= f.size;
        ++gone;
    }
    return gone;
}

// ------------------------------------------------------------ Library

Library::Library(fs::path pictures, fs::path data, Log log)
    : pictures_(std::move(pictures)),
      log_(std::move(log)),
      store_(data / "pictures"),
      index_file_(data / "library.txt") {}

// One line per decal: index wire hash size time listed file
void Library::Load() {
    std::scoped_lock lock(files_, mutex_);
    entries_.clear();
    passed_over_.clear();
    index_damaged_ = false;
    std::error_code ec;
    if (!fs::exists(index_file_, ec)) return;
    std::ifstream f(index_file_, std::ios::binary);
    std::string line;
    bool good = f && std::getline(f, line) && line == kIndexHead;
    std::set<uint16_t> wires;
    while (good && std::getline(f, line)) {
        if (line.empty()) continue;
        std::istringstream in(line);
        Entry e;
        uint32_t wire = 0;
        std::string hash;
        int listed = 0;
        if (!(in >> e.index >> wire >> hash >> e.size >> e.time >> listed) || !IsLibraryIndex(e.index) ||
            !IsWireShape(wire) || !FromHex(hash, e.hash) || entries_.contains(e.index) ||
            !wires.insert(uint16_t(wire)).second) {
            good = false;
            break;
        }
        e.wire = uint16_t(wire);
        e.listed = listed != 0;
        in.get();
        std::getline(in, e.file);
        entries_[e.index] = std::move(e);
    }
    if (good) return;
    // Numbers given out again would put other pictures on saved cars: the damaged
    // file is kept aside, and what could be read stays in use.
    index_damaged_ = true;
    fs::path aside = index_file_;
    aside += ".damaged";
    fs::copy_file(index_file_, aside, fs::copy_options::overwrite_existing, ec);
    log_(true, "the decal index is damaged; " + std::to_string(entries_.size()) +
                   " entries read, a copy is in " + Utf8(aside));
}

bool Library::WriteIndex() {
    std::string text = std::string(kIndexHead) + "\n";
    for (const auto& [index, e] : entries_)
        text += std::to_string(index) + " " + std::to_string(e.wire) + " " + ToHex(e.hash) + " " +
                std::to_string(e.size) + " " + std::to_string(e.time) + " " + (e.listed ? "1 " : "0 ") + e.file + "\n";
    if (WriteFile(index_file_, text.data(), text.size())) return true;
    log_(true, "cannot write " + Utf8(index_file_));
    return false;
}

uint16_t Library::FreeWire(const Hash& hash) const {
    uint32_t wire = FirstWireOf(hash);
    const auto taken = [&](uint32_t w) {
        return std::any_of(entries_.begin(), entries_.end(), [&](const auto& e) { return e.second.wire == w; });
    };
    while (taken(wire)) wire = wire + 1 < kWireFirst + kWireCount ? wire + 1 : kWireFirst;
    return uint16_t(wire);
}

// A number never used, or null: numbers of removed decals are not given out again,
// since a saved car may still wear them.
Library::Entry* Library::FreeEntry() {
    for (uint32_t i = kLibraryFirst; i < kLibraryFirst + kLibraryCount; ++i) {
        if (entries_.contains(i)) continue;
        Entry& e = entries_[i];
        e.index = i;
        return &e;
    }
    return nullptr;
}

Library::Entry* Library::ByFile(const std::string& file) {
    for (auto& [index, e] : entries_)
        if (e.listed && e.file == file) return &e;
    return nullptr;
}

Library::Entry* Library::WithHash(const Hash& hash) {
    Entry* found = nullptr;
    for (auto& [index, e] : entries_) {
        if (e.hash != hash) continue;
        if (e.listed) return &e;
        if (!found) found = &e;
    }
    return found;
}

fs::path Library::FreePath(const fs::path& wanted) const {
    std::error_code ec;
    fs::path path = wanted;
    for (int i = 2; fs::exists(path, ec); ++i) {
        path = wanted.parent_path() / wanted.stem();
        path += " (" + std::to_string(i) + ")";
        path += wanted.extension();
    }
    return path;
}

bool Library::Scan(std::vector<uint32_t>* changed) {
    std::lock_guard<std::mutex> files(files_);
    const bool any = ScanFiles();
    if (changed) {
        std::lock_guard<std::mutex> lock(mutex_);
        changed->insert(changed->end(), changed_.begin(), changed_.end());
        changed_.clear();
    }
    return any;
}

Library::Added Library::Keep(const std::string& file, uint64_t size, int64_t time, const Bytes& picture,
                             bool& any) {
    const Hash hash = HashBytes(picture.data(), picture.size());
    Entry* mine = ByFile(file);
    Entry* same = WithHash(hash);
    if (same && same != mine && same->listed) {
        passed_over_[file] = {size, time, hash};  // the same picture twice is one decal
        if (mine) {
            std::lock_guard<std::mutex> lock(mutex_);
            mine->listed = false;
            any = true;
        }
        return Added::kAlready;
    }
    Hash kept{};
    if (!store_.Put(picture, kept)) {
        log_(true, "cannot keep " + file + " in " + Utf8(store_.dir()));
        return Added::kDisk;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    Entry* e = same ? same : mine ? mine : FreeEntry();
    if (!e) {
        if (!full_said_) log_(true, "all " + std::to_string(kLibraryCount) + " decal numbers are in use");
        full_said_ = true;
        passed_over_[file] = {size, time, {}};
        return Added::kFull;
    }
    if (same && mine && same != mine) mine->listed = false;
    if (e->hash != hash) {
        // An edited file keeps its number, so the cars that wear it follow.
        if (e->wire) changed_.push_back(e->index);
        e->wire = 0;
        e->wire = FreeWire(hash);
        e->hash = hash;
    }
    e->file = file;
    e->size = size;
    e->time = time;
    e->listed = true;
    any = true;
    log_(false, "decal " + std::to_string(e->index) + ": " + file);
    return Added::kYes;
}

bool Library::ScanFiles() {
    struct Found {
        fs::path path;
        std::string file;
        uint64_t size;
        int64_t time;
    };
    std::vector<Found> found;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(pictures_, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code one;
        if (it.depth() >= 3) it.disable_recursion_pending();
        if (!it->is_regular_file(one) || !IsPictureName(it->path())) continue;
        const std::string file = Utf8(it->path().lexically_relative(pictures_));
        if (file.empty() || file.find('\n') != std::string::npos) continue;
        const uint64_t size = it->file_size(one);
        if (one) continue;
        found.push_back({it->path(), file, size, TimeOf(it->path())});
    }
    // A folder that could not be read is not an empty one.
    if (ec && fs::exists(pictures_)) return false;
    std::sort(found.begin(), found.end(),
              [](const Found& a, const Found& b) { return a.time != b.time ? a.time < b.time : a.file < b.file; });

    bool any = false;
    std::set<std::string> names;
    for (const Found& f : found) names.insert(f.file);
    for (auto& [index, e] : entries_) {
        if (!e.listed || names.contains(e.file)) continue;
        std::lock_guard<std::mutex> lock(mutex_);
        e.listed = false;
        any = true;
        // Another copy of the picture may take its place.
        passed_over_.clear();
    }
    std::erase_if(passed_over_, [&](const auto& p) { return !names.contains(p.first); });

    for (const Found& f : found) {
        const Entry* mine = ByFile(f.file);
        if (mine && mine->size == f.size && mine->time == f.time && store_.Has(mine->hash)) continue;
        if (const auto it = passed_over_.find(f.file);
            it != passed_over_.end() && it->second.size == f.size && it->second.time == f.time)
            continue;

        Bytes data, picture;
        std::string error;
        if (!ReadFile(f.path, data, kMaxFileBytes)) {
            // Still being copied, or too large: asked again when it changes.
            if (f.size > kMaxFileBytes) passed_over_[f.file] = {f.size, f.time, {}};
            continue;
        }
        if (!PictureFromFile(data, picture, error)) {
            log_(true, f.file + ": " + error);
            passed_over_[f.file] = {f.size, f.time, {}};
            continue;
        }
        Keep(f.file, f.size, f.time, picture, any);
    }
    if (any) WriteIndex();
    return any;
}

std::vector<Decal> Library::Listed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Decal> out;
    for (const auto& [index, e] : entries_)
        if (e.listed) out.push_back(e);
    return out;
}

bool Library::ByIndex(uint32_t index, Decal& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(index);
    if (it == entries_.end()) return false;
    out = it->second;
    return true;
}

bool Library::ByHash(const Hash& hash, Decal& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    bool found = false;
    for (const auto& [index, e] : entries_) {
        if (e.hash != hash || (found && !e.listed)) continue;
        out = e;
        found = true;
        if (e.listed) break;
    }
    return found;
}

bool Library::Save(const Bytes& picture, const std::string& name, Decal& out) {
    if (picture.size() != kPictureBytes) return false;
    const Hash hash = HashBytes(picture.data(), picture.size());
    if (ByHash(hash, out) && out.listed) return true;
    std::string stem;
    for (char c : name) {
        const bool plain = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           c == '-' || c == '_';
        stem.push_back(plain ? c : '_');
        if (stem.size() >= 32) break;
    }
    if (stem.empty()) stem = "decal";
    stem += "_" + ToHex(hash).substr(0, 8);
    const Bytes dds = PictureToDds(picture);
    if (!WriteFile(pictures_ / "saved" / FromUtf8(stem + ".dds"), dds.data(), dds.size())) return false;
    Scan();
    return ByHash(hash, out) && out.listed;
}

}  // namespace larecomp::decals
