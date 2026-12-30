#include "archive_mount_internal.h"
#include "mod_session.h"
#include "archive_key_test.h"
#include "rpf3.h"

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

void Patch_ArchiveMounted(PPCRegister& r31);

namespace {
std::array<uint8_t, 12> object{};
std::array<uint8_t, 8> globals{};
std::array<uint8_t, 276> entry{};
std::array<uint8_t, 8> devices{};
std::vector<std::vector<std::string>> origins;
std::vector<size_t> counts;
std::unique_ptr<larecomp::mods::SessionCount> session;

void Put32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value >> 24);
    p[1] = static_cast<uint8_t>(value >> 16);
    p[2] = static_cast<uint8_t>(value >> 8);
    p[3] = static_cast<uint8_t>(value);
}
void StartSession(bool disabled) {
    counts.clear();
    session = std::make_unique<larecomp::mods::SessionCount>(disabled,
        [](size_t count) { counts.push_back(count); });
}
void GuestMount(bool present) {
    object.fill(0); globals.fill(0); entry.fill(0); devices.fill(0);
    Put32(object.data() + 4, 2);
    Put32(object.data() + 8, 0x2000);
    Put32(globals.data(), 0x3000);
    globals[5] = 1;
    constexpr char name[] = "a:/archive/";
    std::copy(std::begin(name), std::end(name), entry.begin());
    Put32(entry.data() + 268, 0x4000);
    entry[273] = 2;
    Put32(devices.data(), 0x2000);
    Put32(devices.data() + 4, present ? 0x2000 + 1144 : 0x7000);
}
bool Check(bool value, const char* message) {
    if (!value) std::fprintf(stderr, "%s\n", message);
    return value;
}
}  // namespace

namespace mc::modloader::mount {
uint8_t* GuestPointer(uint32_t address) {
    switch (address) {
        case 0x1000: return object.data();
        case 0x82860844: return globals.data();
        case 0x82860848: return globals.data() + 4;
        case 0x3000: return entry.data();
        case 0x4000: return devices.data();
        default: return nullptr;
    }
}
uint32_t AppendedOrigins(std::vector<std::vector<std::string>>& out) {
    out = origins;
    return static_cast<uint32_t>(origins.size());
}
void AcceptOrigin(std::string_view origin) { session->Accept(origin); }
void ReportMoved(size_t, size_t) {}
}  // namespace mc::modloader::mount

namespace mc::modloader {
void AppendModArchiveTo(uint32_t, size_t) {}
void AliasDriverAnimName(uint32_t, size_t) {}
}  // namespace mc::modloader
extern "C" REX_FUNC(__imp__rex_sub_822C3EF0) {}

int main() {
    mc::modloader::UseTestArchiveKey();
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("larecomp-archive-mount-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return 1;
    const auto raw = root / "invented.txt";
    const auto raw2 = root / "second.txt";
    const auto archive = root / "invented.rpf";
    std::ofstream(raw, std::ios::binary) << "invented raw file";
    std::ofstream(raw2, std::ios::binary) << "another invented raw file";
    mc::modloader::Rpf3Writer writer;
    writer.SetOrigin(larecomp::mods::ModFolderOrigin("example"));
    const auto length = fs::file_size(raw);
    writer.AddFromFile("one.txt", raw, length, static_cast<uint32_t>(length), 0);
    const auto length2 = fs::file_size(raw2);
    writer.AddFromFile("two.txt", raw2, length2, static_cast<uint32_t>(length2), 0);
    bool ok;
    {
        mc::modloader::Rpf3Reader reader;
        mc::modloader::Rpf3Entry item{};
        ok = Check(writer.Write(archive) && reader.Open(archive) && reader.Find("one.txt", item) &&
                       reader.Find("two.txt", item),
                   "both invented raw files must be accepted into a readable archive");
    }
    origins = {writer.Origins()};
    PPCRegister manager{};
    manager.u32 = 0x1000;
    GuestMount(true);
    StartSession(false);
    Patch_ArchiveMounted(manager);
    ok &= Check(counts == std::vector<size_t>{0, 1},
                "a mounted archive counts its source folder once, even with two files");
    Patch_ArchiveMounted(manager);
    ok &= Check(counts == std::vector<size_t>{0, 1}, "mounting the same source again must not add a mod");
    origins[0].push_back(larecomp::mods::ModFolderOrigin("another"));
    Patch_ArchiveMounted(manager);
    ok &= Check(counts == std::vector<size_t>{0, 1, 2}, "another source folder must count separately");
    StartSession(false);
    GuestMount(false);
    Patch_ArchiveMounted(manager);
    ok &= Check(counts == std::vector<size_t>{0}, "an archive without a mounted device is not counted");
    StartSession(true);
    GuestMount(true);
    Patch_ArchiveMounted(manager);
    ok &= Check(counts == std::vector<size_t>{0}, "the no-mod session remains at zero");
    fs::remove(archive);
    fs::remove(raw2);
    fs::remove(raw);
    fs::remove(root);
    return ok ? 0 : 1;
}
