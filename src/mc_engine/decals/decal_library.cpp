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

std::string Utf8(const fs::path& path) {
    const auto text = path.generic_u8string();
    return std::string(text.begin(), text.end());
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

}  // namespace larecomp::decals
