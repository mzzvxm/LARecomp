#include "build_cache.h"

#include <cstring>
#include <fstream>
#include <map>
#include <set>

#include <rex/hash.h>

#include "os/file_replace.h"

// File layout, little endian:
//   u32 magic, u64 key, u64 hash of everything after this field
//   string summary, u32 build count
//   u32 note count, per note: string name, string value
//   u32 step count, per step: u32 kind, string path, u32 flag, u32 resource type,
//     u32 name hash, u32 found, bytes data
// where a string or a byte run is a u64 length followed by that many bytes.

namespace mc::modloader {
namespace {

constexpr uint32_t kMagic = 0x31444C42u;  // 'BLD1'
constexpr size_t kHeaderSize = sizeof(uint32_t) + 2 * sizeof(uint64_t);

uint64_t Hash(std::span<const uint8_t> bytes) {
    return rex::HashXXH3(bytes);
}

bool ReadWhole(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    out.clear();
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streamoff size = in.tellg();
    if (size < 0) return false;
    in.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(size));
    if (size == 0) return true;
    in.read(reinterpret_cast<char*>(out.data()), size);
    return in.gcount() == size;
}

template <typename T>
void Put(std::vector<uint8_t>& out, T value) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
    out.insert(out.end(), bytes, bytes + sizeof(value));
}

void PutRun(std::vector<uint8_t>& out, const void* data, size_t size) {
    Put(out, static_cast<uint64_t>(size));
    const auto* bytes = static_cast<const uint8_t*>(data);
    out.insert(out.end(), bytes, bytes + size);
}

void PutText(std::vector<uint8_t>& out, const std::string& text) {
    PutRun(out, text.data(), text.size());
}

// Reads from what is left of the file; every length is held against it before
// anything of that size is made.
struct Cursor {
    std::span<const uint8_t> rest;
    bool ok = true;

    template <typename T>
    T Get() {
        T value{};
        if (!ok || rest.size() < sizeof(value)) {
            ok = false;
            return value;
        }
        std::memcpy(&value, rest.data(), sizeof(value));
        rest = rest.subspan(sizeof(value));
        return value;
    }

    std::span<const uint8_t> Run() {
        const uint64_t size = Get<uint64_t>();
        if (!ok || size > rest.size()) {
            ok = false;
            return {};
        }
        const auto run = rest.first(static_cast<size_t>(size));
        rest = rest.subspan(static_cast<size_t>(size));
        return run;
    }

    std::string Text() {
        const auto run = Run();
        return std::string(run.begin(), run.end());
    }
};

// Every entry the build read before writing it itself holds what it held then.
bool ReadsStillStand(const std::vector<Rpf3Step>& steps, const Rpf3Writer& writer) {
    std::set<std::string> written;
    std::vector<uint8_t> now;
    for (const Rpf3Step& step : steps) {
        if (step.kind != Rpf3Step::Kind::kRead) {
            written.insert(step.path);
            continue;
        }
        if (written.contains(step.path)) continue;  // its own bytes
        const bool found = writer.Read(step.path, now);
        if (found != step.found || (found && now != step.data)) return false;
    }
    return true;
}

}  // namespace

void BuildCacheKey::Add(std::span<const uint8_t> bytes) {
    const uint64_t fields[3] = {value_, static_cast<uint64_t>(bytes.size()), Hash(bytes)};
    value_ = Hash({reinterpret_cast<const uint8_t*>(fields), sizeof(fields)});
}

void BuildCacheKey::Add(std::string_view text) {
    Add(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

void BuildCacheKey::Add(uint64_t value) {
    Add(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&value), sizeof(value)));
}

bool BuildCacheKey::AddFile(const std::filesystem::path& path) {
    std::vector<uint8_t> bytes;
    if (!ReadWhole(path, bytes)) return false;
    Add(std::span<const uint8_t>(bytes));
    return true;
}

bool BuildCacheKey::AddFolder(const std::filesystem::path& folder) {
    std::error_code ec;
    if (!std::filesystem::is_directory(folder, ec)) return true;
    // Sorted: a directory listing has no order to rely on.
    std::map<std::string, std::filesystem::path> files;
    for (std::filesystem::recursive_directory_iterator it(folder, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::u8string name = it->path().lexically_relative(folder).generic_u8string();
        files.emplace(std::string(name.begin(), name.end()), it->path());
    }
    if (ec) return false;
    Add(static_cast<uint64_t>(files.size()));
    for (const auto& [name, path] : files) {
        Add(std::string_view(name));
        if (!AddFile(path)) return false;
    }
    return true;
}

bool LoadCachedBuild(const std::filesystem::path& file, uint64_t key, CachedBuild& out) {
    std::vector<uint8_t> bytes;
    if (!ReadWhole(file, bytes) || bytes.size() < kHeaderSize) return false;

    Cursor cursor{bytes};
    if (cursor.Get<uint32_t>() != kMagic) return false;
    if (cursor.Get<uint64_t>() != key) return false;
    const uint64_t stored = cursor.Get<uint64_t>();
    if (stored != Hash(cursor.rest)) return false;

    CachedBuild build;
    build.summary = cursor.Text();
    build.count = cursor.Get<uint32_t>();
    const uint32_t notes = cursor.Get<uint32_t>();
    for (uint32_t i = 0; cursor.ok && i < notes; ++i) {
        std::string name = cursor.Text();
        std::string value = cursor.Text();
        build.notes.emplace_back(std::move(name), std::move(value));
    }
    const uint32_t steps = cursor.Get<uint32_t>();
    for (uint32_t i = 0; cursor.ok && i < steps; ++i) {
        Rpf3Step step;
        const uint32_t kind = cursor.Get<uint32_t>();
        if (kind > static_cast<uint32_t>(Rpf3Step::Kind::kRead)) return false;
        step.kind = static_cast<Rpf3Step::Kind>(kind);
        step.path = cursor.Text();
        step.flag = cursor.Get<uint32_t>();
        step.resource_type = cursor.Get<uint32_t>();
        step.name_hash = cursor.Get<uint32_t>();
        step.found = cursor.Get<uint32_t>() != 0;
        const auto data = cursor.Run();
        step.data.assign(data.begin(), data.end());
        build.steps.push_back(std::move(step));
    }
    if (!cursor.ok || !cursor.rest.empty()) return false;

    out = std::move(build);
    return true;
}

void SaveCachedBuild(const std::filesystem::path& file, uint64_t key, const CachedBuild& build) {
    std::vector<uint8_t> body;
    PutText(body, build.summary);
    Put(body, build.count);
    Put(body, static_cast<uint32_t>(build.notes.size()));
    for (const auto& [name, value] : build.notes) {
        PutText(body, name);
        PutText(body, value);
    }
    Put(body, static_cast<uint32_t>(build.steps.size()));
    for (const Rpf3Step& step : build.steps) {
        Put(body, static_cast<uint32_t>(step.kind));
        PutText(body, step.path);
        Put(body, step.flag);
        Put(body, step.resource_type);
        Put(body, step.name_hash);
        Put(body, static_cast<uint32_t>(step.found));
        PutRun(body, step.data.data(), step.data.size());
    }

    std::vector<uint8_t> bytes;
    bytes.reserve(kHeaderSize + body.size());
    Put(bytes, kMagic);
    Put(bytes, key);
    Put(bytes, Hash(body));
    bytes.insert(bytes.end(), body.begin(), body.end());

    std::string why;
    (void)larecomp::os::WriteFileReplacing(file, bytes.data(), bytes.size(), &why, larecomp::os::kLargeFileMoveOptions);
}

bool CachedStep::Take(CachedBuild& out) {
    if (!usable_) return false;
    CachedBuild build;
    if (!LoadCachedBuild(file_, key_, build) || !ReadsStillStand(build.steps, writer_))
        return false;
    for (Rpf3Step& step : build.steps) writer_.Apply(std::move(step));
    build.steps.clear();
    out = std::move(build);
    return true;
}

void CachedStep::Record(const size_t& tally) {
    if (!usable_) return;
    tally_ = &tally;
    tally_before_ = tally;
    writer_.SetJournal(&build_.steps);
}

CachedStep::~CachedStep() {
    if (tally_) writer_.SetJournal(nullptr);
    const std::vector<std::string>& failures = ReadFailures();
    if (failures.size() > failures_before_) {
        if (report_) report_(std::span<const std::string>(failures).subspan(failures_before_));
        return;
    }
    if (!tally_) return;
    bool wrote = false;
    for (const Rpf3Step& step : build_.steps) wrote |= step.kind != Rpf3Step::Kind::kRead;
    if (spoiled_ || !wrote) return;
    build_.count = static_cast<uint32_t>(*tally_ - tally_before_);
    SaveCachedBuild(file_, key_, build_);
}

}  // namespace mc::modloader
