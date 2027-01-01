#include "test_drive.h"
#include <optional>
#include "modloader.h"
#include "mod_session_setting.h"
#include "mod_session_active.h"
#include "mod_rules.h"
#include "archive_build.h"
#include "features/mod_data_scan.h"
#include "archive_mount_internal.h"
#include "../hooks/part_menu.h"
#include "settings/immortal.h"

#include "settings/larecomp_settings.h"
#include <rex/kernel/memory_view.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/title_paths.h>
#include <rex/platform/file.h>
#include <format>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <mutex>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

#include "../../larecomp_log.h"
#include "os/file_replace.h"
#include "build_cache.h"
#include "content_merge.h"
#include "dlc_content.h"
#include "gtr_restore.h"
#include "gltf.h"
#include "modsbrowser/mod_download_publish_rules.h"
#include "objmesh.h"
#include "ordered_parallel.h"
#include "picture_dict.h"
#include "placement_repair.h"
#include "read_failures.h"
#include "stream_files.h"
#include "mod_source.h"
#include "mc_engine/hooks/damaged_file_core.h"
#include "mc_engine/ui/mod_file_toast.h"
#include "rim_names.h"
#include "rim_shop.h"
#include "rpf3.h"
#include "rsc5.h"
#include "rsc5_compact.h"
#include "rsc5_placement.h"
#include "stock_cars.h"
#include "../hooks/tire_choice.h"
#include "texture.h"
#include "xcompress.h"
#include "mc_engine/core/boot_progress.h"
#include "mc_engine/music/archive_split.h"
#include "mc_engine/music/audio_dat.h"
#include "mc_engine/music/custom_music.h"
#include "larecomp_guest.h"


namespace mc::modloader {

namespace {

struct ModOrigin {
    Rpf3Writer& writer;
    ModOrigin(Rpf3Writer& w, const std::string& name) : writer(w) { writer.SetOrigin(larecomp::mods::ModFolderOrigin(name)); }
    ModOrigin(Rpf3Writer& w, std::vector<std::string> names) : writer(w) { writer.SetOrigins(std::move(names)); }
    ~ModOrigin() { writer.SetOrigin({}); }
};

constexpr const char* kModArchiveName = "xarchive_mods.rpf";
constexpr const char* kSourceArchiveName = "xarchive_cache.rpf";
constexpr size_t kMaxMusicArchives = 12;
// Every archive is another device on the one mount point "a:/archive/", and the
// game crashes with a guest read of 0x7 right after the list is mounted once
// there are nine of them (measured 24/10: 5 music + audlo, cache and mods boots,
// 6 does not). Music is split only because of how far into one archive the game
// can open a file (music/archive_split.h), and the split is capped at four
// archives, which leaves a slot free for a DLC or another archive. Slots past
// them are only ever cleaned up.

std::string MusicArchiveName(size_t index) {
    return "xarchive_music_" + std::string(index < 10 ? "0" : "") +
           std::to_string(index) + ".rpf";
}

// Removes a generated archive and the ".stamp" Rpf3Writer::WriteIfChanged keeps
// beside it, so taking the mods away leaves the game folder as it was.
void RemoveArchive(const std::filesystem::path& archive) {
    std::error_code ec;
    std::filesystem::remove(archive, ec);
    std::filesystem::path stamp = archive;
    stamp += ".stamp";
    std::filesystem::remove(stamp, ec);
}

// Side of one atlas cell. Four materials land in a 2x2 grid of these, which is
// exactly the 512x512 the character's diffuse map measures, so the common case
// costs no resampling at all.
constexpr uint32_t kAtlasCell = 256;

// Bytes left between the last buffer of a rebuilt drawable and the end of its
// segment. The end of a resource does not arrive intact; see PadResourceTail
// for the two measurements that bracket it.
constexpr uint32_t kResourceTailSlack = 65536;

// A two layer wheel's zones, as shares of its radius: SPOKE B reaches this far
// from the axle, and the LIP starts here.
constexpr float kRimHubShare = 0.30f;
constexpr float kRimLipShare = 0.84f;

// Page class a rebuilt vehicle drawable is restated in: 256 << 8 = 65536, which
// makes the blocks it is split into 4096 << 8 = 1 MB. See
// MeshOffset::block_align for why a block has to be able to hold a whole buffer.
constexpr uint32_t kCarPageShift = 8;

bool g_mod_archive_ready = false;
// The mod archive and what went into it, for ModsWithData.
std::filesystem::path& g_mod_archive_path = larecomp::Leak<std::filesystem::path>();
std::vector<Rpf3Source>& g_mod_entry_sources = larecomp::Leak<std::vector<Rpf3Source>>();
// How many names AppendModArchiveTo put at the end of the game's list: those are
// the last devices of the list, which PromoteModArchives looks for.
std::atomic<uint32_t> g_appended_archives{0};
std::vector<std::string>& g_archives_to_mount = larecomp::Leak<std::vector<std::string>>();
std::vector<std::vector<std::string>>& g_archive_origins = larecomp::Leak<std::vector<std::vector<std::string>>>();
std::vector<std::vector<std::string>>& g_appended_origins = larecomp::Leak<std::vector<std::vector<std::string>>>();
std::mutex g_appended_origins_mutex;

// The raw files that went into the mod archive: lowercased archive path -> the file on disk.
// Filled once at the end of Init, read through ModRawFile.
std::map<std::string, std::filesystem::path, std::less<>>& g_raw_file_sources = larecomp::Leak<std::map<std::string, std::filesystem::path, std::less<>>>();

// Driver animation name of each new car -> the name whose animations it borrows.
// Filled while the cars are built, read by the guest's path formatters.
std::mutex g_driver_alias_mutex;
std::map<std::string, std::string, std::less<>>& g_driver_alias = larecomp::Leak<std::map<std::string, std::string, std::less<>>>();

// The name the driver animations are filed under: the car's name without its
// "vp_" (sub_823D2AB0 and sub_823B7BD0 skip three characters unless the name
// starts with "vpd"; the bytes at 0x82058B5C are "vpd").
std::string DriverAnimName(const std::string& car) {
    if (car.rfind("vpd", 0) == 0) return car;
    return car.substr(std::min<size_t>(3, car.size()));
}

std::filesystem::path ExeDir() {
#if defined(_WIN32)
    wchar_t buffer[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, buffer, MAX_PATH) == 0) return {};
    return std::filesystem::path(buffer).parent_path();
#else
    // The folder of the executable, not the current directory: a game started from another folder (a shell, a shortcut with no start
    // folder) still finds the mods that sit beside the program. The current directory is the way back if the system cannot name the file.
    const std::filesystem::path folder = rex::platform::GetExecutableFolder();
    if (!folder.empty()) return folder;
    std::error_code ec;
    return std::filesystem::current_path(ec);
#endif
}

// Cached decompressed template: our own header, then [virtual][physical].
constexpr uint32_t kTemplateMagic = 0x4D545031u;  // 'MTP1'

bool LoadTemplateCache(const std::filesystem::path& path, Rsc5Resource& out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streamoff file_size = in.tellg();
    in.seekg(0, std::ios::beg);

    uint32_t header[5] = {};
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!in || header[0] != kTemplateMagic) return false;
    // The file has to hold what the header says, before a buffer of that size is made: a cut-short or damaged cache is left out (and extracted again), it does not ask
    // for gigabytes. (A file with more bytes than that, as older builds could write, is read as it always was.)
    if (file_size < 0 || uint64_t(file_size) < sizeof(header) + uint64_t(header[1]) + uint64_t(header[2])) return false;

    out.virtual_size = header[1];
    out.physical_size = header[2];
    out.type = header[3];
    out.flag = header[4];

    const size_t total = static_cast<size_t>(out.virtual_size) + out.physical_size;
    out.data.assign(total, 0);
    in.read(reinterpret_cast<char*>(out.data.data()), static_cast<std::streamsize>(total));
    return static_cast<size_t>(in.gcount()) == total;
}

void SaveTemplateCache(const std::filesystem::path& path, const Rsc5Resource& resource) {
    const uint32_t header[5] = {kTemplateMagic, resource.virtual_size, resource.physical_size,
                                resource.type, resource.flag};
    std::vector<uint8_t> bytes(sizeof(header) + resource.data.size());
    std::memcpy(bytes.data(), header, sizeof(header));
    if (!resource.data.empty()) std::memcpy(bytes.data() + sizeof(header), resource.data.data(), resource.data.size());
    // Under a temporary name of its own and in one step over the old file (os/file_replace.h): two games that extract the same template at once (parallel runs share the
    // cache folder) each write a whole file, and one that reads while another writes never sees half of it. A failure leaves no cache; the template is extracted again.
    std::string why;
    (void)larecomp::os::WriteFileReplacing(path, bytes.data(), bytes.size(), &why);
}

// Pulls a resource out of the shipped archive and decompresses it.
bool ExtractTemplate(const Rpf3Reader& archive, const std::string& archive_path,
                     Rsc5Resource& out, std::string& error) {
    Rpf3Entry entry;
    if (!archive.Find(archive_path, entry)) {
        error = "not found in " + std::string(kSourceArchiveName);
        return false;
    }

    std::vector<uint8_t> raw;
    if (!archive.ReadFile(entry, raw)) {
        error = "cannot read archive data";
        return false;
    }

    size_t payload_offset = 0, payload_size = 0;
    if (!ParseRsc5Header(raw, out, payload_offset, payload_size, error)) {
        NoteReadFailure(archive_path);
        return false;
    }

    const size_t total = static_cast<size_t>(out.virtual_size) + out.physical_size;
    if (!LzxDecompress(raw.data() + payload_offset, payload_size, out.data, total)) {
        error = "LZX decompression failed";
        NoteReadFailure(archive_path);
        return false;
    }
    return true;
}

// Ships the packs of `from`'s driver (the donor's short name, as DriverAnimName
// gives it) under the short name `to`, the driver moved by `offset`: the four
// packs of $/resources/animation/drv/<player|opponent>/<male|female>/. A pack
// the donor does not have is skipped (the game falls back as it would for the
// donor); any other failure ships nothing, and the caller keeps borrowing the
// donor's packs by name. Returns how many packs were shipped.
size_t ShipMovedDriverPacks(const Rpf3Reader& archive, Rpf3Writer& writer, const std::string& from,
                            const std::string& to, const float offset[3],
                            const std::string& mod_name, const std::string& car) {
    struct Built {
        std::string path;
        std::vector<uint8_t> file;
        uint32_t flag = 0, type = 0;
    };
    std::vector<Built> built;
    for (const char* who : {"player", "opponent"}) {
        for (const char* sex : {"male", "female"}) {
            const std::string folder = std::string("resources/animation/drv/") + who + "/" + sex + "/";
            Rpf3Entry entry;
            if (!archive.Find(folder + from + ".xapk", entry)) continue;
            Rsc5Resource pack;
            std::string error;
            DriverPackShift stats;
            Built out;
            if (!ExtractTemplate(archive, folder + from + ".xapk", pack, error) ||
                !ShiftDriverPack(pack, offset, error, &stats) ||
                !BuildRsc5File(pack, out.file, out.flag, error)) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: driver_offset: {}{}.xapk: {}", mod_name,
                                   car, folder, from, error);
                return 0;
            }
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {}/{} driver moved by ({} {} {}): {} of {} "
                              "animation(s) seated, {} left on the centre line, {} unreadable",
                              mod_name, car, who, sex, offset[0], offset[1], offset[2],
                              stats.moved, stats.animations, stats.kept, stats.unreadable);
            out.path = folder + to + ".xapk";
            out.type = pack.type;
            built.push_back(std::move(out));
        }
    }
    for (Built& pack : built) writer.Add(pack.path, std::move(pack.file), pack.flag, pack.type);
    return built.size();
}

uint8_t* GuestPointer(uint32_t address) {
    auto* runtime = REX_RUNTIME();
    if (!runtime || !address) return nullptr;

    auto* base = runtime->GetMembase().GetBase();
    return base ? base + address : nullptr;
}

struct ModEntry {
    std::string asset;              // e.g. drv_mp_01_set
    std::filesystem::path obj;      // source mesh
    std::string mod_name;           // owning folder, for logs

    // A wheel the game does not ship, built from one it does. Empty for the
    // ordinary case, where the asset replaces itself. A new car's stock wheel
    // is looked up by a name derived from the car's own (sub_8238F9D0 strips
    // "vp_" and asks for "whl_stk_<rest>"), so a car nobody has heard of needs
    // a wheel nobody has heard of, and there is no template under that name.
    std::string donor;

    // The file's own name, when the wheel goes in under another because two
    // mods picked the same one (SeparateRepeatedRims). Empty otherwise.
    std::string file_name;

    // What the files beside the mesh are called.
    const std::string& FileName() const { return file_name.empty() ? asset : file_name; }
};

// A car replacement is a folder, not a file: one mesh plus the mapping that
// says which of its parts fills which slot of the vehicle.
struct VehicleMod {
    std::string car;                // e.g. vp_nsn_skyline_99
    std::filesystem::path folder;
    std::string mod_name;
};

// A file the mod ships as-is, and the archive path it has to land on.
struct RawFile {
    std::string archive_path;       // e.g. tune/vehicle/vehicle0003.lst
    std::filesystem::path source;
    std::string mod_name;
    std::vector<std::string> origins;
    bool synthetic = false;
};

std::vector<std::string> RawOrigins(const RawFile& file) {
    if (!file.origins.empty()) return file.origins;
    if (file.synthetic) return {};
    return {larecomp::mods::ModFolderOrigin(file.mod_name)};
}

// Name a mesh this and it stands in for every character -- or, in the rims
// folder, for every wheel -- in the game.
constexpr const char* kEveryAsset = "all";

// Wheels live in their own folder inside a mod, because a wheel and a character
// are different assets under different paths and a name alone cannot say which
// one a mesh is meant for:
//
//   models/<mod>/<character>.glb       ->  resources/character/<name>/<name>.xrsc
//   models/<mod>/rims/<wheel>.glb      ->  resources/rims/<name>/body_lod_0.xrsc
//                                      +   resources/rims/<name>/<name>.xtp
//
// A wheel is two resources, not one: the drawable holds no textures, so the
// mesh goes into body_lod_0.xrsc and any image the mod brought goes into the
// texture pack beside it. Replacing only the first is what left modded rims
// wearing the shipped wheel's paint.
constexpr const char* kRimFolder = "rims";
constexpr const char* kTireFolder = "tires";

struct WheelKind {
    const char* folder;
    const char* archive_dir;
    const char* cache_tag;
    bool rim;
};
constexpr WheelKind kRimKind{kRimFolder, "resources/rims/", "rim", true};
constexpr WheelKind kTireKind{kTireFolder, "resources/tires/models/", "tire", false};

// Cars live one folder deeper still, named after the vehicle they replace,
// because a car is not one asset: a player car ships as around a hundred and
// seventy resources, one per part, and a mod has to say which of its own parts
// goes into which of them.
//
//   models/<mod>/vehicles/vp_nsn_skyline_99/<anything>.glb
//   models/<mod>/vehicles/vp_nsn_skyline_99/parts.txt
//
// parts.txt is one line per slot, `slot = group[, group...]`, naming the glTF
// nodes that fill it:
//
//   widebody0 = bbme38_dno
//   hood0     = bbme38_hood_rest
//   door_l0   = bbme38_door_FL
//
// A slot with no line keeps the shipped part, which is what makes a partial
// swap possible -- MCLA's Skyline has five spoiler slots and a BMW has no
// spoiler at all.
constexpr const char* kVehicleFolder = "vehicles";


// Files that are not meshes at all, copied into the mod archive byte for byte
// under the path they already have:
//
//   models/<mod>/files/tune/vehicle/vehicle0003.lst
//     -> tune/vehicle/vehicle0003.lst
//
// The archive is mounted last, so anything here wins over the shipped copy, and
// a path the game has never seen is simply a new file. This is what lets a mod
// add a car to the showroom -- the roster is read from tune/vehicle/vehicle.lst
// plus vehicle0001.lst..vehicle0008.lst, and only 0001 and 0002 are taken.
//
// They go in uncompressed. The shipped archive holds 1718 entries like that and
// the rule they follow is that the flag word IS the size, with the compressed
// and resource bits clear, so nothing has to be encoded to add one.
constexpr const char* kFilesFolder = "files";

// Enough of the RSC5 header to tell a resource from a plain file and read the
// two words that describe it. rsc5.cpp keeps its own copies of these; they are
// four lines and duplicating them is cheaper than widening that header for one
// caller.
constexpr uint32_t kRsc5Magic = 0x05435352u;
constexpr size_t kRsc5HeaderSize = 16;

// 'LARC' -- a mod shipping an archive entry exactly as some other archive holds
// it: the bytes, its flag and its resource type, with nothing interpreted.
//
// This exists because most of what a mod wants to clone cannot be rebuilt. A
// per-car CarCfg, for one: all 401 of them are LZX-compressed with the framing
// used for plain files, which no host-side decoder here can read, so the only
// way to give a new car a config is to hand it another car's bytes untouched.
constexpr uint32_t kLarcMagic = 0x4C415243u;  // 'LARC'

uint32_t LoadBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}
constexpr const char* kVehiclePartsFile = "parts.txt";

// Textures a mod ships beside its model rather than inside it, one file per
// material name -- see LoadSidecarTextures.
constexpr const char* kTextureFolder = "textures";

// The part of the car every other part is measured against. One scale factor is
// worked out from this slot and used for all of them, so the car arrives as one
// vehicle rather than twenty independently resized pieces.
constexpr const char* kVehicleBodySlot = "widebody0";

// Every character resource the archive holds.
//
// Which one the game asks for is not a question that can be answered from the
// outside: a character is translated to another before it is loaded, on whether
// the racer is on a bike and whether they are the local player -- the engine
// says as much when it fails, "Cannot translate character to requested type %s,
// bike=%d local=%d" -- and the table that does it is built at runtime from data,
// keyed by name. So switching to a motorcycle can quietly ask for a resource
// nobody replaced, and the shipped driver comes back.
//
// The archive cannot be listed either: its table of contents keeps hashes, not
// names, and the only name in it is the root. What it can do is answer whether a
// name exists, so the shipped naming -- drv_<two letters>_<number>_set, with the
// odd word in the middle -- is walked and every hit kept. On the retail archive
// that turns up 33 characters, the eight selectable ones among them.
std::vector<std::string> DiscoverCharacterAssets(const Rpf3Reader& archive) {
    static const char* const kInfixes[] = {"", "jacket", "cap"};
    std::vector<std::string> found;
    char name[64];

    for (char first = 'a'; first <= 'z'; ++first) {
        for (char second = 'a'; second <= 'z'; ++second) {
            for (int number = 0; number <= 99; ++number) {
                for (const char* infix : kInfixes) {
                    for (int digits = 2; digits <= 3; ++digits) {
                        if (*infix) {
                            std::snprintf(name, sizeof name, "drv_%c%c_%s_%0*d_set", first, second,
                                          infix, digits, number);
                        } else {
                            std::snprintf(name, sizeof name, "drv_%c%c_%0*d_set", first, second,
                                          digits, number);
                        }
                        Rpf3Entry entry;
                        if (archive.Find(std::string("resources/character/") + name + "/" + name +
                                             ".xrsc",
                                         entry)) {
                            found.emplace_back(name);
                        }
                    }
                }
            }
        }
    }
    return found;
}

// A character ships as several resources built from the same mesh: the base
// set, the "_h" variant the game raises to up close
// (mcCineScript::UseRacerNativeCharacter), and the low LOD the cine loader
// falls back to. Replacing only the base leaves the original model showing
// whenever the game switches, so every variant that exists gets the same mesh.
std::vector<std::string> AssetVariants(const std::string& asset) {
    std::vector<std::string> variants{asset, asset + "_h"};

    constexpr const char* kSuffix = "_set";
    const size_t suffix_len = std::strlen(kSuffix);
    if (asset.size() > suffix_len &&
        asset.compare(asset.size() - suffix_len, suffix_len, kSuffix) == 0) {
        const std::string stem = asset.substr(0, asset.size() - suffix_len);
        variants.push_back(stem + "_lod02_set");
        variants.push_back(stem + "_lod02_set_h");
    }
    return variants;
}

bool IsMeshFile(const std::filesystem::path& path) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".obj" || extension == ".gltf" || extension == ".glb";
}

void ScanFolder(const std::filesystem::path& folder, const std::string& mod_name,
                std::vector<ModEntry>& out) {
    std::error_code ec;
    for (const auto& file : std::filesystem::directory_iterator(folder, ec)) {
        if (ec) break;
        if (!file.is_regular_file() || !IsMeshFile(file.path())) continue;

        // A sidecar naming the asset this one is built out of: put
        // "whl_am_bbs_ch" in whl_stk_bmw_740i_98.donor and the shipped BBS is
        // the template while the file lands under the new name.
        std::string donor;
        std::ifstream sidecar(folder / (file.path().stem().string() + ".donor"));
        if (sidecar) {
            std::getline(sidecar, donor);
            const size_t first = donor.find_first_not_of(" \t\r\n");
            const size_t last = donor.find_last_not_of(" \t\r\n");
            donor = first == std::string::npos ? std::string()
                                               : donor.substr(first, last - first + 1);
        }
        out.push_back(
            ModEntry{file.path().stem().string(), file.path(), mod_name, std::move(donor)});
    }
}

// Diagnostics land beside the cache, in a folder the mod scan skips for
// starting with a dot -- which matters, because one of the three files written
// per asset is an .obj and would otherwise be picked up as a mod of its own.
void WriteDiagnostics(const std::filesystem::path& cache_dir, const std::string& mod_name,
                      const std::string& variant, const RewriteStats& stats) {
    if (stats.report.empty() && stats.obj_after.empty()) return;

    const std::filesystem::path folder = cache_dir.parent_path() / ".diag";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);

    const std::string stem = mod_name + "__" + variant;
    auto put = [&](const char* suffix, const std::string& body) {
        if (body.empty()) return;
        std::ofstream out(folder / (stem + suffix), std::ios::binary);
        out.write(body.data(), static_cast<std::streamsize>(body.size()));
    };
    put(".txt", stats.report);
    put("_before.obj", stats.obj_before);
    put("_after.obj", stats.obj_after);
    put("_template.obj", stats.obj_template);
}

// Collects everything under `files_dir`, keeping the folder structure as the
// archive path. Empty files are skipped: an entry of size zero would take the
// shipped file's place and give the game nothing.
void ScanRawFiles(const std::filesystem::path& files_dir, const std::string& mod_name,
                  std::vector<RawFile>& out) {
    std::error_code ec;
    for (const auto& file : std::filesystem::recursive_directory_iterator(files_dir, ec)) {
        if (ec) break;
        if (!file.is_regular_file()) continue;

        std::error_code rel_ec;
        const std::filesystem::path relative =
            std::filesystem::relative(file.path(), files_dir, rel_ec);
        if (rel_ec || relative.empty()) continue;

        std::string archive_path = relative.generic_string();
        if (archive_path.empty() || archive_path.front() == '.') continue;

        if (std::filesystem::file_size(file.path(), rel_ec) == 0 || rel_ec) {
            LARECOMP_APP_ERROR("[mods] {}/files/{}: empty, skipped", mod_name, archive_path);
            continue;
        }

        out.push_back(RawFile{std::move(archive_path), file.path(), mod_name});
    }
}

void ScanMods(const std::filesystem::path& models_dir, std::vector<ModEntry>& characters,
              std::vector<ModEntry>& rims, std::vector<ModEntry>& tires,
              std::vector<VehicleMod>& vehicles,
              std::vector<RawFile>& raw_files) {
    std::error_code ec;

    for (const auto& mod_dir : std::filesystem::directory_iterator(models_dir, ec)) {
        if (ec) break;
        if (!mod_dir.is_directory()) continue;
        const std::string mod_name = mod_dir.path().filename().string();
        if (IsReservedModFolder(mod_name)) continue;  // dumps, .cache etc
        ScanFolder(mod_dir.path(), mod_name, characters);

        // Its own error_code: a mod without a rims folder is the normal case,
        // and letting that failure land in the iterator's own `ec` would end the
        // whole scan at the next `if (ec) break` -- every mod after the first one
        // without wheels silently stopped being seen.
        std::error_code sub_ec;
        // The folders' names are found whatever their case (mod_paths.h: a mod made on Windows
        // with a "Rims" or "Files" folder is read on Linux too).
        const std::filesystem::path rim_dir = FindDirNoCase(mod_dir.path(), kRimFolder);
        if (std::filesystem::is_directory(rim_dir, sub_ec)) ScanFolder(rim_dir, mod_name, rims);
        const std::filesystem::path tire_dir = FindDirNoCase(mod_dir.path(), kTireFolder);
        if (std::filesystem::is_directory(tire_dir, sub_ec)) ScanFolder(tire_dir, mod_name, tires);

        const std::filesystem::path files_dir = FindDirNoCase(mod_dir.path(), kFilesFolder);
        if (std::filesystem::is_directory(files_dir, sub_ec))
            ScanRawFiles(files_dir, mod_name, raw_files);

        const std::filesystem::path vehicle_dir = FindDirNoCase(mod_dir.path(), kVehicleFolder);
        if (!std::filesystem::is_directory(vehicle_dir, sub_ec)) continue;
        std::error_code car_ec;
        for (const auto& car : std::filesystem::directory_iterator(vehicle_dir, car_ec)) {
            if (car_ec) break;
            if (!car.is_directory()) continue;
            vehicles.push_back(VehicleMod{car.path().filename().string(), car.path(), mod_name});
        }
    }

    // Folders are listed in no order on Linux, and which mod keeps a repeated
    // name depends on who comes first.
    const auto file = [](const ModEntry& entry) { return entry.obj.filename().string(); };
    rules::SortByName(characters, file);
    rules::SortByName(rims, file);
    rules::SortByName(tires, file);
    rules::SortByName(vehicles, [](const VehicleMod& entry) { return entry.car; });
    rules::SortByName(raw_files, [](const RawFile& entry) { return entry.archive_path; });
}

std::string RimResourcePath(const std::string& rim);

// Mods whose files did not fit under 2 GiB in the last pass, and whether to build again without them.
std::set<std::string> g_too_big;
bool g_rebuild = false;

// A file past 2 GiB in an archive cannot be read by the game. Leaves out whole mods, from the end of the name
// order, until what the rest put in the archive fits. Bytes that entries share are stored, and counted, once.
bool LeaveOutModsBeyondArchive(const Rpf3Writer& writer) {
    // Room is kept for the table of contents.
    uint64_t budget = ((1ull << 31) - (96ull << 20)) >> 10;
    ModStreamCosts costs;
    std::map<size_t, uint32_t> own;
    writer.ForEachPayload([&](uint64_t size, const std::vector<std::string>& origins, size_t original) {
        const auto kib = static_cast<uint32_t>(((size + 2047) & ~uint64_t{2047}) >> 10);
        const auto mod = std::find_if(origins.begin(), origins.end(),
                                      [](const std::string& origin) { return origin.starts_with("mod:"); });
        if (mod == origins.end())
            own[original] = kib;
        else
            costs[mod->substr(4)].emplace_back(std::to_string(original), kib);
    });
    for (const auto& [original, kib] : own) budget -= std::min<uint64_t>(budget, kib);

    std::set<std::string> left_out = ModsBeyondStreamBudget(costs, static_cast<uint32_t>(budget));
    // Another pass is only worth making when it drops a mod that was not dropped before.
    std::erase_if(left_out, [](const std::string& mod) { return g_too_big.contains(mod); });
    if (left_out.empty()) return false;
    for (const std::string& mod : left_out) {
        LARECOMP_APP_ERROR("[mods] {}: left out. The mods are too big to load together; turn some off", mod);
        larecomp::mods::ActiveSession().Retract(larecomp::mods::ModFolderOrigin(mod));
    }
    mcla::ui::ReportRefusedModFile(*left_out.begin(),
                                   std::to_string(left_out.size()) + " mod(s) left out, this one first",
                                   "Your mods are too big to load together. Turn some off.");
    g_too_big.insert(left_out.begin(), left_out.end());
    return true;
}

// Takes out of the scan whole mods whose new files would not fit in the game's table of open files
// (stream_files.h), so that they are as if switched off. Returns their folders' names.
std::set<std::string> LeaveOutModsBeyondOpenFiles(const std::filesystem::path& source_archive,
                                                  std::vector<ModEntry>& characters,
                                                  std::vector<ModEntry>& rims, std::vector<ModEntry>& tires,
                                                  std::vector<VehicleMod>& vehicles,
                                                  std::vector<RawFile>& raw_files) {
    const auto erase = [&](const std::set<std::string>& mods) {
        const auto out = [&](const auto& item) { return mods.contains(item.mod_name); };
        std::erase_if(characters, out);
        std::erase_if(rims, out);
        std::erase_if(tires, out);
        std::erase_if(vehicles, out);
        std::erase_if(raw_files, out);
    };
    erase(g_too_big);
    Rpf3Reader stock;
    if (!stock.Open(source_archive)) return g_too_big;
    // A new car built from a model brings a copy of its donor's folder; the fullest hold under 220 files.
    constexpr uint32_t kBuiltCarSlots = 220;
    constexpr uint32_t kBuiltWheelSlots = 2;  // a mesh and its textures
    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    ModStreamCosts costs;
    Rpf3Entry entry;
    for (const RawFile& file : raw_files)
        if (!stock.Find(file.archive_path, entry))
            costs[file.mod_name].emplace_back(lower(file.archive_path), 1);
    for (const VehicleMod& car : vehicles)
        if (std::vector<Rpf3Entry> own; !stock.ListDirectory("resources/vehicle/" + car.car, own))
            costs[car.mod_name].emplace_back("car:" + lower(car.car), kBuiltCarSlots);
    for (const auto* wheels : {&rims, &tires})
        for (const ModEntry& wheel : *wheels)
            if (!stock.Find(RimResourcePath(wheel.asset), entry))
                costs[wheel.mod_name].emplace_back("wheel:" + lower(wheel.asset), kBuiltWheelSlots);

    std::set<std::string> left_out = ModsBeyondStreamBudget(costs, kModStreamBudget);
    if (left_out.empty()) return g_too_big;
    erase(left_out);
    for (const std::string& mod : left_out)
        LARECOMP_APP_ERROR("[mods] {}: left out. The mods add more files than the game can hold open; "
                           "turn some car mods off", mod);
    mcla::ui::ReportRefusedModFile(*left_out.begin(),
                                   std::to_string(left_out.size()) + " mod(s) left out, this one first",
                                   "Too many car and wheel mods to load at once. Turn some off.");
    left_out.insert(g_too_big.begin(), g_too_big.end());
    return left_out;
}

// Whether an image is meant to cover a surface rather than sit on one.
//
// It is the only thing in a mod that says which. Every shipped wheel texture is
// a decal sheet: a logo floating in empty space, two thirds of it transparent,
// and across the DXT5 ones the median is a third opaque. A texture painted to
// be a rim's skin has nothing to be transparent for. So an image with real
// transparency is a badge and an opaque one is a skin, and the threshold is set
// far from both -- an image is a skin only if almost every texel is solid, which
// leaves room for a soft edge without letting a logo through.
// Only the cells that were filled. The atlas grid is square, so a mod carrying
// one texture and one untextured material fills two cells of a two by two and
// leaves the other two as the zeroes they were allocated with. Measuring the
// whole sheet reads that padding as transparency and calls a solid rim skin a
// badge, which is how a wheel mod ends up with its paint on the hub cap.
bool ImageIsOpaque(const Image& image, uint32_t cells, uint32_t cell_size) {
    if (image.empty() || cells == 0 || cell_size == 0) return false;

    const uint32_t columns = std::max(1u, image.width / cell_size);
    size_t texels = 0, clear = 0;
    for (uint32_t cell = 0; cell < cells; ++cell) {
        const uint32_t left = (cell % columns) * cell_size;
        const uint32_t top = (cell / columns) * cell_size;
        if (left + cell_size > image.width || top + cell_size > image.height) continue;
        for (uint32_t y = 0; y < cell_size; ++y) {
            const size_t row = (static_cast<size_t>(top + y) * image.width + left) * 4;
            for (uint32_t x = 0; x < cell_size; ++x) {
                ++texels;
                if (image.rgba[row + static_cast<size_t>(x) * 4 + 3] < 250) ++clear;
            }
        }
    }
    return texels != 0 && clear * 100 < texels * 2;
}

bool LoadMeshFile(const std::filesystem::path& path, Mesh& mesh, std::string& error) {
    std::string suffix = path.extension().string();
    std::transform(suffix.begin(), suffix.end(), suffix.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const bool loaded = suffix == ".obj" ? LoadObj(path, mesh, error) : LoadGltf(path, mesh, error);
    if (mesh.bad_triangles != 0) {
        const std::u8string name = (path.parent_path().filename() / path.filename()).generic_u8string();
        LARECOMP_APP_WARN("[mods] {}: {} triangle(s) left out, they name a vertex the model does not have",
                          std::string(name.begin(), name.end()), mesh.bad_triangles);
    }
    return loaded;
}

// Image files a mod may drop beside its model, most wanted first. .dds is on
// the list because it is what the games these models come from stored, and
// making people convert a folder of them before anything shows is a step that
// buys nothing -- see DecodeDds.
constexpr const char* kTextureExtensions[] = {".dds", ".png", ".jpg", ".jpeg", ".tga", ".bmp"};

// Textures a mod ships as loose files rather than inside its model.
//
// A .glb can embed one image per material and a well-behaved exporter does, but
// two common cases do not reach here that way: a .obj carries no images at all,
// and a .glb baked from a converted model arrives with its materials stripped to
// names. Both are the shape a car mod actually turns up in -- the model comes
// out of one tool and the textures out of another -- so a `textures/` folder
// beside the model, one file per material name, is read as if the model had
// carried them.
//
// Only materials that have no image already: what the file itself says wins, so
// dropping a folder next to a fully textured .glb changes nothing.
size_t LoadSidecarTextures(const std::filesystem::path& folder, Mesh& mesh) {
    std::error_code ec;
    if (!std::filesystem::is_directory(folder, ec)) return 0;

    // The folder is listed once and keyed by lowercased stem: a material called
    // "MAT_7" has to find "mat_7.dds", and asking the filesystem about each
    // name in turn would be case-sensitive on the platforms that are.
    std::map<std::string, std::filesystem::path> by_stem;
    for (const auto& file : std::filesystem::directory_iterator(folder, ec)) {
        if (ec) break;
        if (!file.is_regular_file()) continue;

        std::string extension = file.path().extension().string();
        std::string stem = file.path().stem().string();
        for (std::string* text : {&extension, &stem}) {
            std::transform(text->begin(), text->end(), text->begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        }
        if (std::find(std::begin(kTextureExtensions), std::end(kTextureExtensions), extension) ==
            std::end(kTextureExtensions)) {
            continue;
        }
        // Earlier extensions win, so a folder holding both mat_7.dds and
        // mat_7.png resolves the same way every run.
        const auto existing = by_stem.find(stem);
        if (existing != by_stem.end()) {
            std::string held = existing->second.extension().string();
            std::transform(held.begin(), held.end(), held.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const auto rank = [](const std::string& e) {
                return std::find(std::begin(kTextureExtensions), std::end(kTextureExtensions), e) -
                       std::begin(kTextureExtensions);
            };
            if (rank(held) <= rank(extension)) continue;
        }
        by_stem[stem] = file.path();
    }
    if (ec) NoteReadFailure(folder.string());
    if (by_stem.empty()) return 0;

    std::map<std::string, int> image_of;  // stem -> index into mesh.images
    // Two materials naming the same picture have to end up on the same image,
    // or they each take a cell of the atlas and everything in it gets smaller.
    //
    // A folder keyed by material name cannot avoid holding duplicates -- this
    // car's three tail-lamp materials are three copies of one 750i_taillight,
    // because the map from material to texture is what the folder states -- so
    // the loader collapses them by content. Measured: the wheel-and-lamp shader
    // reported six images for four pictures and took a four by four grid at
    // 128 pixels a cell where two by two at 256 was available.
    std::map<std::pair<size_t, size_t>, int> image_of_content;
    size_t attached = 0;
    for (MeshPart& part : mesh.parts) {
        if (part.image >= 0 || part.material.empty()) continue;

        std::string stem = part.material;
        std::transform(stem.begin(), stem.end(), stem.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        const auto cached = image_of.find(stem);
        if (cached != image_of.end()) {
            part.image = cached->second;
            if (cached->second >= 0) ++attached;
            continue;
        }

        const auto file = by_stem.find(stem);
        if (file == by_stem.end()) {
            image_of[stem] = -1;
            continue;
        }

        std::ifstream stream(file->second, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(stream)),
                                   std::istreambuf_iterator<char>());
        if (bytes.empty() || stream.bad()) {
            NoteReadFailure(file->second.string());
            image_of[stem] = -1;
            continue;
        }

        // Keyed by size and a checksum rather than by the bytes themselves:
        // these are whole textures, and holding a second copy of each to compare
        // against costs more than the cell it saves is worth.
        size_t sum = 0;
        for (uint8_t byte : bytes) sum = sum * 131u + byte;
        const auto same = larecomp::settings::model_mods_share_images.Get()
                              ? image_of_content.find({bytes.size(), sum})
                              : image_of_content.end();
        if (same != image_of_content.end()) {
            image_of[stem] = same->second;
            part.image = same->second;
            ++attached;
            continue;
        }

        const int index = static_cast<int>(mesh.images.size());
        image_of_content[{bytes.size(), sum}] = index;
        mesh.images.push_back(std::move(bytes));
        image_of[stem] = index;
        part.image = index;
        ++attached;
    }
    return attached;
}

// Turns a wheel model onto the axle the game spins wheels about.
//
// Every shipped wheel measures half a unit across X against a full unit in Y and
// Z, so X is the axle and the other two are the diameter. A model exported from
// a modelling tool lands on whichever axis that tool calls up, and the thin axis
// is what gives it away -- a wheel is a disc, so its shortest extent is the one
// through the hub. Rotating that onto X is the whole correction, and it is a
// quarter turn either way or nothing at all.
void AlignRimToAxle(const Mesh& mesh, MeshOffset& offset) {
    if (mesh.vertices.empty()) return;

    float min[3], max[3];
    mesh.Bounds(min, max);

    int thinnest = 0;
    for (int axis = 1; axis < 3; ++axis) {
        if (max[axis] - min[axis] < max[thinnest] - min[thinnest]) thinnest = axis;
    }

    if (thinnest == 1) {
        offset.roll += 90.0f;   // about Z, so Y lands on X
    } else if (thinnest == 2) {
        offset.yaw += 90.0f;    // about Y, so Z lands on X
    }
}

// One slot of a car, and the glTF nodes that fill it.
struct PartMapping {
    std::string slot;
    std::vector<std::string> groups;
};

std::vector<PartMapping> ReadPartsFile(const std::filesystem::path& path, std::string& error) {
    std::vector<PartMapping> out;
    std::ifstream in(path);
    if (!in) {
        std::error_code exists_error;
        if (std::filesystem::exists(path, exists_error)) NoteReadFailure(path.string());
        error = "cannot open " + path.filename().string();
        return out;
    }

    std::string line;
    while (std::getline(in, line)) {
        // A comment starts at a '#' that begins the line or follows whitespace.
        // Not at every '#': "InteriorTrim#3" names the fourth drawn InteriorTrim,
        // and cutting it there silently turned every such rule into plain
        // "InteriorTrim" -- the whole BMW cabin, fourteen materials meant for ten
        // shaders, landed on one.
        for (size_t at = line.find('#'); at != std::string::npos; at = line.find('#', at + 1)) {
            if (at == 0 || line[at - 1] == ' ' || line[at - 1] == '\t') {
                line.resize(at);
                break;
            }
        }

        const size_t equals = line.find('=');
        if (equals == std::string::npos) continue;

        auto trim = [](std::string text) {
            const size_t first = text.find_first_not_of(" \t\r\n");
            if (first == std::string::npos) return std::string();
            const size_t last = text.find_last_not_of(" \t\r\n");
            return text.substr(first, last - first + 1);
        };

        PartMapping mapping;
        mapping.slot = trim(line.substr(0, equals));
        if (mapping.slot.empty()) continue;

        std::string rest = line.substr(equals + 1);
        size_t start = 0;
        while (start <= rest.size()) {
            const size_t comma = rest.find(',', start);
            std::string group = trim(rest.substr(start, comma == std::string::npos
                                                            ? std::string::npos
                                                            : comma - start));
            if (!group.empty()) mapping.groups.push_back(group);
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
        if (!mapping.groups.empty()) out.push_back(std::move(mapping));
    }
    return out;
}

// The triangles a slot line names, as a mesh of their own.
//
// A name matches either the object a part came from (`o` in the .obj, the node
// in the .glb) or its MATERIAL. Both, because the two ways a model says "this
// is the cabin" are a node called that and a set of materials that are it, and
// a car exported out of GTA IV only ever offers the second: the bake collapses
// the whole shell into one node, so `interior0 = body` would claim the entire
// car while `interior0 = MAT_1, MAT_2, ...` claims the fourteen materials that
// really are its cabin.
//
// This is what lets a heavy car stop inflating body_lod_0. Measured on
// vp_chv_impala_96: its body_lod_0 is 245,760 bytes and its interior0_lod_0 is
// 950,272, drawing 25,069 triangles over TWENTY shader slots. The game does not
// put a cabin in the body, and neither should a mod.
bool NamesPart(const std::vector<std::string>& names, const MeshPart& part) {
    return std::find(names.begin(), names.end(), part.group) != names.end() ||
           std::find(names.begin(), names.end(), part.material) != names.end();
}

// The box a set of named groups occupies inside `mesh`.
bool GroupBounds(const Mesh& mesh, const std::vector<std::string>& groups,
                 float min_out[3], float max_out[3]) {
    bool any = false;
    for (const MeshPart& part : mesh.parts) {
        // Same match as ExtractGroups, or the box is measured over a different
        // set of triangles than the one that gets built.
        if (!NamesPart(groups, part)) continue;
        for (uint32_t i = 0; i < part.vertex_count; ++i) {
            const MeshVertex& vertex = mesh.vertices[part.first_vertex + i];
            const float p[3] = {vertex.px, vertex.py, vertex.pz};
            for (int c = 0; c < 3; ++c) {
                if (!any) {
                    min_out[c] = max_out[c] = p[c];
                } else {
                    min_out[c] = std::min(min_out[c], p[c]);
                    max_out[c] = std::max(max_out[c], p[c]);
                }
            }
            any = true;
        }
    }
    return any;
}

// Everything a slot line does NOT name. A material routed to a part slot has to
// leave the body, or the car is drawn twice: once in the body it was never
// removed from and once in the slot it was sent to, which reads as z-fighting
// over the whole cabin and spends the budget twice.
Mesh ExcludeGroups(const Mesh& mesh, const std::vector<std::string>& groups) {
    std::vector<uint32_t> remap(mesh.vertices.size(), 0xFFFFFFFFu);
    Mesh out;
    out.images = mesh.images;

    for (const MeshPart& part : mesh.parts) {
        if (NamesPart(groups, part)) continue;
        MeshPart copy = part;
        copy.first_vertex = static_cast<uint32_t>(out.vertices.size());
        for (uint32_t i = 0; i < part.vertex_count; ++i) {
            const uint32_t source = part.first_vertex + i;
            remap[source] = static_cast<uint32_t>(out.vertices.size());
            out.vertices.push_back(mesh.vertices[source]);
        }
        out.parts.push_back(copy);
    }

    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t a = remap[mesh.indices[i]];
        const uint32_t b = remap[mesh.indices[i + 1]];
        const uint32_t c = remap[mesh.indices[i + 2]];
        if (a == 0xFFFFFFFFu || b == 0xFFFFFFFFu || c == 0xFFFFFFFFu) continue;
        out.indices.push_back(a);
        out.indices.push_back(b);
        out.indices.push_back(c);
    }
    return out;
}

// Everything belonging to `groups`, lifted out as a mesh of its own. A triangle
// comes along only when all three of its vertices do, so a primitive is never
// split down the middle.
Mesh ExtractGroups(const Mesh& mesh, const std::vector<std::string>& groups) {
    std::vector<uint32_t> remap(mesh.vertices.size(), 0xFFFFFFFFu);
    Mesh out;
    out.images = mesh.images;

    for (const MeshPart& part : mesh.parts) {
        if (!NamesPart(groups, part)) continue;
        MeshPart copy = part;
        copy.first_vertex = static_cast<uint32_t>(out.vertices.size());
        for (uint32_t i = 0; i < part.vertex_count; ++i) {
            const uint32_t source = part.first_vertex + i;
            remap[source] = static_cast<uint32_t>(out.vertices.size());
            out.vertices.push_back(mesh.vertices[source]);
        }
        out.parts.push_back(copy);
    }

    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t a = remap[mesh.indices[i]];
        const uint32_t b = remap[mesh.indices[i + 1]];
        const uint32_t c = remap[mesh.indices[i + 2]];
        if (a == 0xFFFFFFFFu || b == 0xFFFFFFFFu || c == 0xFFFFFFFFu) continue;
        out.indices.push_back(a);
        out.indices.push_back(b);
        out.indices.push_back(c);
    }
    return out;
}

// Puts a part where the slot it replaces sits: turned to face the way the game
// does, scaled by the car's own factor -- never by the part's, or the pieces
// stop matching each other -- and moved so its middle lands on the slot's.
void PlacePart(Mesh& mesh, float yaw, float scale, const float slot_min[3],
               const float slot_max[3]) {
    TransformMesh(mesh, yaw, 0.0f, 0.0f, 1.0f);

    float min[3], max[3];
    mesh.Bounds(min, max);
    const float centre[3] = {(min[0] + max[0]) * 0.5f, (min[1] + max[1]) * 0.5f,
                             (min[2] + max[2]) * 0.5f};
    const float target[3] = {(slot_min[0] + slot_max[0]) * 0.5f,
                             (slot_min[1] + slot_max[1]) * 0.5f,
                             (slot_min[2] + slot_max[2]) * 0.5f};
    for (auto& vertex : mesh.vertices) {
        vertex.px = (vertex.px - centre[0]) * scale + target[0];
        vertex.py = (vertex.py - centre[1]) * scale + target[1];
        vertex.pz = (vertex.pz - centre[2]) * scale + target[2];
    }
}

// ---------------------------------------------------------------------------
// A car the game has never heard of.
//
// Everything above replaces a vehicle MCLA ships. This builds one it does not:
// the roster is data, so a `tune/vehicle/vehicle000N.lst` entry naming a car
// makes the showroom ask for `$/resources/vehicle/<name>/...`, and nothing
// under that path has to have existed before. What the loader
// (sub_823723C8) asks for, in order:
//
//   body_lod_0..2          the drawable, three LODs, resource type 63
//   <name>.xtl, <name>.xtp two type-83 material packs, which also carry the
//                          physics bound the player-vehicle path needs
//   <name>.xct             the car tune, type 37938 (50 in the archive entry)
//   <name>.xspm            type 19 -- the manifest saying which parts exist
//   <slot><i>_lod_<l>      55 slot names x 10 indices x 3 LODs, gated by the
//                          .xspm and each existence-checked
//
// Every one of those sits behind an exists-first check, so a file a mod does
// not ship is simply not drawn. That is what makes a donor workable: clone the
// parts of another vehicle that are not geometry -- its tune, its packs, its
// bound, its manifest -- and put the mod's own mesh in the drawable.
//
// The donor is named in parts.txt, and so is the material map, because a car is
// not one surface. MCLA draws paint, glass, lights and trim with different
// shaders of the same drawable, and a body dealt across all of them comes back
// with painted windows. A mod says which of its materials is which by naming
// the game's own car shader, and the rewrite then runs once per shader.
struct ShaderRule {
    std::string material;  // the mod's material name, or "*" for the fallback
    std::string effect;    // a name from the game's car shader list
    // Which drawable the rule speaks for: empty is the car's body, otherwise a
    // part slot such as "bumper_f0".
    //
    // One map for the whole car is not enough once parts are filled separately,
    // because the same shader index appears in more than one of its drawables.
    // Measured on the Impala: CarPaintCustomizable#1 draws 673 vertices of the
    // body AND 1731 of bumper_f0, so a material sent to it without saying which
    // drawable is meant would be written into both and drawn twice. A rule
    // naming a slot applies only there and beats the unqualified one.
    std::string slot;
};

struct VehiclePlan {
    std::string donor;
    // Whose driver animations the car borrows. Empty means the donor's. The
    // seat, the wheel and the pedals are where the donor's skeleton puts them,
    // so the donor's own pack is the one that fits; the game's fallback for a
    // car with no pack is the Challenger's, and in the Impala's seat that sat
    // the driver inside the seat back with his hands off the wheel. A donor
    // with no pack of its own (vp_chv_police_96) names one here.
    std::string driver;
    std::vector<PartMapping> slots;
    std::vector<ShaderRule> shaders;
    std::vector<std::string> silenced;  // slots shipped empty
    std::vector<std::string> kept;  // effects left exactly as the donor drew them
    // Effects whose UVs are flooded with the template's, because the mod has no
    // picture for them -- glass, whose GTA shader carries no diffuse at all.
    std::vector<std::string> flat_uv;
    // How much of a capped body's room each effect is worth, by name. Absent
    // means 1. Triangle count alone says how much a shader brought, not how
    // much of it the player looks at -- a cabin blocker is half the mesh and
    // nobody sees it, the painted shell is the car's whole silhouette.
    std::map<std::string, float> effect_weight;
    float scale = 1.0f;
    float yaw = 0.0f;
    // Pitch and roll, for a model whose file does not agree with the game about
    // which way is up. A .glb out of a modelling tool usually does -- the
    // exporter is asked for Y-up and gives it -- but a .obj converted straight
    // out of another game does not: the openFormats export of this car measures
    // 4.857 along Y and 1.294 along Z, which is Z-up, and the quarter turn that
    // fixes it used to be done by hand in Blender on the way through.
    float pitch = 0.0f;
    float roll = 0.0f;
    float offset[3] = {0.0f, 0.0f, 0.0f};
    bool placed = false;  // whether a measured transform was given

    // `frame.<slot> = tx ty tz rx ry rz [scale]`: the rest pose of the bone
    // that draws the slot, so the part is written in that bone's own space.
    //
    // A part drawn by a moving bone has to be authored around it, or it moves
    // around the wrong point: the steering wheel turns about the bone's local
    // Z. Re-centring on the slot's box (PlacePart) only translates, so a wheel
    // raked like the car's column came out raked twice. Numbers are read off
    // the donor's skeleton: the bone struct holds its translation at +0x20 and
    // its Euler angles, radians, at +0x30. vp_chv_impala_96 `steer` is
    // (-0.428 0.847 -0.376) turned -0.2928 about X -- and the BMW's own wheel,
    // placed, is centred at (-0.423 0.851 -0.413) with its axis 2.1 degrees
    // off that bone's Z, which is what proved the convention. The optional
    // scale is about the axis: the driver's hands grip the DONOR's rim
    // (radius 0.220) and the BMW's is 0.202.
    //
    // `frame.<slot> = tx ty tz rx ry rz rigid`: the same move into the bone's
    // space and nothing else -- no centring on an axis, no scale. That is what a
    // body panel wants: a bumper or a hood has to stay exactly where it meets
    // the rest of THIS car's body, and only needs to be expressed relative to
    // the bone the game swings or drops it by. Centring it on the slot instead
    // puts the BMW's bumper where the Impala's was.
    struct SlotFrame {
        float t[3] = {0.0f, 0.0f, 0.0f};
        float r[3] = {0.0f, 0.0f, 0.0f};
        float scale = 1.0f;
        bool rigid = false;
    };
    std::map<std::string, SlotFrame> frames;

    // `license.<slot> = TL TR BL BR`, twelve numbers: the corners of a licence
    // plate as seen from outside the car, in car space, and the drawable that
    // carries it ("body" or a part slot with a rigid frame). The game writes the
    // car's own plate text on it, where a mod's plate is a picture with
    // somebody else's registration on it -- and on a part slot it goes with the
    // part, so a front plate falls off with its bumper instead of hanging in
    // the air where the bumper used to be.
    //
    // The donor only has one plate, a four-vertex quad in bumper_r0 (the
    // Impala has no front plate at all), so the quad is drawn in the donor's
    // Underbody submesh of that drawable -- the same vertex layout, POSITION
    // NORMAL COLOUR0 TEX0 TANGENT at stride 28, and a shader no BMW material
    // uses -- repointed at LicensePlate.
    std::map<std::string, std::array<float, 12>> licenses;
    // `exhaust.<slot> = x y z`: where the tail pipes go when this part is on,
    // car space, the left pipe's mouth (the right one is the mirror). The game
    // draws exh_pipe<N> at two bones INSIDE the rear bumper drawable,
    // extPrimary<i> / extSecondary<i> under bumr0<i>, and every one of the
    // donor's rear bumpers puts them somewhere else (Impala: +-0.664, 0.293,
    // 0.126, 0.526, 0.428 from the centre line). Those bones are moved here and
    // all given the same half turn about y, so one exh_pipe part, written in a
    // `frame.exh_pipe<N>` with that turn, fits them all.
    std::map<std::string, std::array<float, 3>> exhausts;
    // `exhaust.<slot> = x y z single`: a car with ONE tail pipe. Both smoke bones
    // go to that one point (x as given, not mirrored), so no smoke comes out of
    // the side that has no pipe -- the game always emits at both bones a bumper
    // carries, and a donor with twin pipes would smoke on both sides.
    std::set<std::string> exhaust_single;
    // `locator.<slot>.<prefix> = x y z`: every bone of that part named
    // <prefix><digits> moves to this car-space point, x mirrored by the side the
    // bone is on (hl_low_0 left, hl_low_1 right), each keeping its rotation.
    // Lamp parts carry their light sources as such bones -- hl_low_/hl_hi_/fog_
    // in a headlight, brake_ in a taillight, amber_ in a front bumper on the R34
    // -- and the halo and the beam start there, not at the lamp's geometry.
    std::map<std::string, std::vector<std::pair<std::string, std::array<float, 3>>>> locators;
    // Donor part slots whose lamps are sampled for lamp indices -- see
    // MeshOffset::extra_bands. `lamp_from = headlight0, taillight0`.
    std::vector<std::string> lamp_from;
    // `lamp_box = <index> <MAT_n|*> xmin xmax ymin ymax zmin zmax`, x as |x|. See
    // MeshOffset::lamp_boxes. First matching line wins.
    std::vector<LampBox> lamp_boxes;

    // Whether the tune is rewritten to carry this car's name, or copied exactly
    // as the donor holds it.
    //
    // Rewriting is what the car wants -- the tune objects are filed under
    // "<name>_base", "<name>_mods" and so on (sub_82363990 formats exactly
    // those), so a clone left carrying the donor's name has its handling looked
    // up under a name that is not its own. But the rewritten bytes cannot be
    // put back the way they came: a resource is stored LZX-compressed, a stored
    // LZX stream of 32768 bytes is larger than the 32768 the streamer will read
    // for it, and the only other shape on offer is uncompressed -- which the
    // game never uses. Not once: of the 14,927 resources in xarchive_cache.rpf,
    // 14,927 are compressed and none are not, and pgStreamer::Read sizes a
    // compressed request as vsize + psize + 12, the twelve being the header
    // that an uncompressed payload does not carry.
    //
    // So the default is the copy. A car with the donor's tune name drives like
    // nothing in particular; a car with an uncompressed tune never finished
    // loading, which is what four separate attempts at this produced. Those
    // attempts predate the 12-byte header BuildRsc5File now gives the
    // uncompressed road, so the rename is worth trying again -- but not by
    // default.
    bool rename_tune = false;

    // `tune.<field> = <value>`: fields of the car's tune changed after the
    // donor's is copied in, by name. Only a renamed tune is rewritten, so these
    // need `tune = rename`. See ApplyTuneOverrides for the fields and values.
    std::vector<std::pair<std::string, std::string>> tune_overrides;

    // `paint_shade = F4000000`: one colour word for every CarPaintCustomizable
    // vertex the car gets, body, part slots and body models alike, instead of
    // each drawable flooding its own donor submesh's average.
    //
    // The average is the donor's baked occlusion for that panel, and it varies
    // a lot. Measured on the BMW over vp_chv_impala_96: shell 0xF4, boot lid
    // 0xBE, hood 0xAB, rear bumper 0x94, front bumper 0x8B, and the shell's
    // MAT_21 in interior0 averaged 0x6D, taken off the Impala's door insides.
    // The level scales how much of the chosen paint shows, so the panels came
    // out as five shades of one colour and the shell the dullest of them.
    // 0 keeps the per-drawable flood.
    uint32_t paint_shade = 0;

    // `atlas_cell = 1024`: how big a textured shader's atlas cell may grow to
    // hold the picture it carries (the next power of two of it, never below
    // kAtlasCell). The .xtp texture the atlas lands on grows with it; the .xtl,
    // the far copy, keeps its size. Every car pack the game ships stores its
    // cabin at 256 at most, so a mod's 1024 cabin sheet otherwise reaches the
    // screen at a sixteenth of its texels. 0 keeps kAtlasCell.
    uint32_t atlas_cell = 0;

    // `band.<slot> = 9`: the texcoord1.x every pass of that part slot floods,
    // instead of its donor submesh's. See MeshOffset::fixed_band -- on
    // InteriorTrim it picks the interior zone, and with it the zone's colour
    // and UV scale.
    std::map<std::string, float> bands;

    // `light.<slot> = vertex`: the slot's vertices wear the model file's own
    // colours (glTF COLOR_0) instead of the donor's. In a cabin the word is the
    // light baked into every vertex: alpha is how much daylight reaches it and
    // scales everything that lights the pixel, red, green and blue weight the
    // car's three interior lights. The donor's is right for the donor's shape
    // only. Opt-in, because exporters write a white COLOR_0 nobody painted.
    std::set<std::string> lights;

    // `zone.<slot>.<material> = 12`: the interior zone of one material of a
    // slot, where `band.` states one for all of it. The zone picks which of the
    // garage's interior colours the material takes and how it shines, so a
    // roof lining and a dash can share a donor that gave them one colour.
    std::map<std::string, std::map<std::string, int8_t>> zones;

    // `dial.<clip> = tx ty tz rx ry rz, frame degrees, frame degrees, ...`: a
    // gauge the game turns with one of the body's clips (`tach`, `speedo`) moved
    // to this car's dial, its needle swept to this car's face. See
    // RewriteDialClip. The needle itself is a `body_m<N>` line (speedo_rotator
    // carries model 4, tach_rotator model 5) whose rigid frame is this pose.
    std::vector<DialClip> dials;

    // `bone.<name> = tx ty tz rx ry rz`: the rest pose of one bone of the body's
    // skeleton, in every LOD (car space, Euler radians). Whatever hangs from the
    // bone follows it -- `bone.str` puts the R34's steering wheel bone, and the
    // wheel the game turns on it, on this car's own column. See SetBonePoseByName.
    std::map<std::string, std::array<float, 6>> bone_poses;

    // `driver_offset = dx dy dz`: the driver sits this far from where the donor's
    // driver sat (metres, car space). The donor's driver animation packs are
    // shipped again under this car's own name with every seated animation's root
    // moved, and this car stops borrowing the donor's by name. See ShiftDriverPack.
    bool driver_offset_set = false;
    float driver_offset[3] = {0.0f, 0.0f, 0.0f};

    // `template.<slot><i> = <slot><j>`: a part variant the donor never had, built
    // from the donor's variant j of the same family (its file is the mould: page
    // layout, shaders, bone) and shipped as `<slot><i>_lod_<l>`. The loader asks
    // for indices 0..9 of every slot and keeps the drawables in a [55][10][3]
    // table (sub_82371A38), so a donor with five bumpers is not a five-bumper
    // ceiling: the manifest byte of each new variant is switched on in the
    // cloned .xspm (EnableManifestParts) and the garage lists it by its index.
    std::map<std::string, std::string> part_template;

    // `extend = 1`: add parts to a car the game ships, under its own name (the
    // vehicle folder is named after it). The car is its own donor: every file of
    // it is copied as shipped -- body, packs, textures, tune, manifest -- and only
    // the slots this parts.txt lists are built, new variants included
    // (`template.`). Nothing is renamed and no texture is written, so the car
    // looks as it did; a new part draws with the car's own shaders. Parts are
    // authored in the car's space: each is written in the frame of the bone its
    // slot hangs from, read off the car's skeleton, unless a frame. line says
    // otherwise.
    bool extend = false;

    // `garage.<section> = key brand price variant`: a line added to the car's own
    // Parts.gtun (tune/garage/<car>_Parts.gtun) under <!-- section --> -- how a
    // new variant gets into the garage list. key is a string-table key (the
    // game's own bumper_f_1.. say "1 OF 4"; a mod's own names go in its
    // ui/mc4stringtable_000N.strtbl), brand the manufacturer logo (0 none, 52
    // stock), variant the slot index the line selects.
    std::map<std::string, std::vector<std::array<std::string, 4>>> garage_lines;

    // Where the donor's licence plate has to move to land on this car's rear.
    // Metres, in the car's own space: x is lateral, y up, z back.
    float plate[3] = {0.0f, 0.0f, 0.0f};

    // Clone the donor and rewrite nothing.
    //
    // A control, not a feature. Two things could keep a new car from loading --
    // the machinery that gives it a name and a set of files, or the geometry
    // written into its body -- and they can only be told apart by shipping one
    // without the other. A verbatim car is the donor under a new name, down to
    // the last byte of its drawables: if that loads, the naming is sound and
    // the fault is in the mesh; if it does not, the mesh was never the problem.
    bool verbatim = false;
};

// Writes a part in the space of the bone that draws it. See VehiclePlan::frames.
//
// The rotation is Rz * Ry * Rx (X applied first); the part arrives in car space,
// so it is taken back through the inverse: p' = R^T (p - t), normals by R^T.
// Then it is put ON the axis the bone turns about -- centred in local XY -- and
// its rim, the outer fifth of it by radius, at local z = 0, which is where the
// donor's own steer_whl0 has its rim (mean z 0.002 over r > 0.18). A wheel a
// few centimetres off the axis wobbles as it turns; one at the right depth
// sits where the hands close.
void PlaceInBoneFrame(Mesh& mesh, const VehiclePlan::SlotFrame& frame) {
    const float cx = std::cos(frame.r[0]), sx = std::sin(frame.r[0]);
    const float cy = std::cos(frame.r[1]), sy = std::sin(frame.r[1]);
    const float cz = std::cos(frame.r[2]), sz = std::sin(frame.r[2]);
    // R = Rz * Ry * Rx, row-major.
    const float r[3][3] = {
        {cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx},
        {sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx},
        {-sy, cy * sx, cy * cx},
    };
    auto inverse = [&](float x, float y, float z, float out[3]) {
        for (int i = 0; i < 3; ++i) out[i] = r[0][i] * x + r[1][i] * y + r[2][i] * z;
    };
    for (MeshVertex& vertex : mesh.vertices) {
        float p[3], n[3];
        inverse(vertex.px - frame.t[0], vertex.py - frame.t[1], vertex.pz - frame.t[2], p);
        inverse(vertex.nx, vertex.ny, vertex.nz, n);
        vertex.px = p[0];
        vertex.py = p[1];
        vertex.pz = p[2];
        vertex.nx = n[0];
        vertex.ny = n[1];
        vertex.nz = n[2];
    }
    if (mesh.vertices.empty() || frame.rigid) return;

    float min[3], max[3];
    mesh.Bounds(min, max);
    const float mid_x = (min[0] + max[0]) * 0.5f, mid_y = (min[1] + max[1]) * 0.5f;
    float radius = 0.0f;
    for (const MeshVertex& vertex : mesh.vertices) {
        radius = std::max(radius, std::hypot(vertex.px - mid_x, vertex.py - mid_y));
    }
    double rim_z = 0.0;
    size_t rim = 0;
    for (const MeshVertex& vertex : mesh.vertices) {
        if (std::hypot(vertex.px - mid_x, vertex.py - mid_y) < 0.8f * radius) continue;
        rim_z += vertex.pz;
        ++rim;
    }
    const float depth = rim ? static_cast<float>(rim_z / static_cast<double>(rim)) : 0.0f;
    for (MeshVertex& vertex : mesh.vertices) {
        vertex.px = (vertex.px - mid_x) * frame.scale;
        vertex.py = (vertex.py - mid_y) * frame.scale;
        vertex.pz = (vertex.pz - depth) * frame.scale;
    }
}

// Pulls the reserved keys out of a parts.txt and leaves the rest as slots.
//
// The grammar is the one that was already there -- `key = value` -- so the new
// directives are only reserved keys, and `shader.<material>` carries its second
// operand in the key. No existing parts.txt changes meaning.
//
//   donor          = vp_chv_police_96
//   driver         = vp_chv_impala_96   (whose driver animations; default the donor)
//   scale          = 1.0735
//   offset         = 0 0.7557 0.111
//   yaw            = 0
//   pitch          = -90        (a model whose file is Z-up)
//   roll           = 0
//   verbatim       = 1          (a control: clone the donor, rewrite nothing)
//   tune           = rename     (rewrite the tune's name; see rename_tune)
//   silence        = hood0, skirts0
//   keep           = LicensePlate
//   weight.CarPaintCustomizable = 2.5
//   shader.MAT_21  = CarPaintCustomizable
//   shader.*       = BumpSpecAlpha
//   shader.bumper_f0.MAT_21 = CarPaintCustomizable#1   (only in that part)
//   bumper_f0      = bumper_f   (a slot line: which of the model's groups fill it)
//   body           = admiral_high
//   frame.steer_whl0 = -0.428 0.847 -0.376 -0.2928 0 0 1.10  (bone rest pose [scale])
//   frame.bumper_f0  = 0 0.404 -2.137 0 0 0 rigid           (a body panel: no centring)
//   license.body     = TLx TLy TLz TRx .. BRz               (a game plate, 4 corners)
//   template.bumper_f5 = bumper_f4    (a variant the car lacks, built on that file; indices 0..9)
//   extend         = 1          (add to the game's own car the folder is named after:
//                                nothing else is rebuilt, parts come in car space)
//   garage.bumper_front = my_key 0 1450 5   (a line in the car's Parts.gtun: key brand price variant)
//   bone.str       = tx ty tz rx ry rz      (a body skeleton bone's rest pose)
//   driver_offset  = dx dy dz   (the driver's animation packs moved, shipped as the car's own)
//   body_m0          = trunk   (groups written into model 0 of the body; needs a
//                               rigid frame.body_m0 -- see WriteBodyModel)
//   tune.cFrontBumperMovement = NoMovement                   (see ApplyTuneOverrides)
//   paint_shade      = F4000000   (one colour word for all paint; see VehiclePlan)
//   atlas_cell       = 1024       (textured shaders keep up to 1024 texels; see VehiclePlan)
VehiclePlan ReadVehiclePlan(const std::vector<PartMapping>& mappings) {
    VehiclePlan plan;
    for (const PartMapping& mapping : mappings) {
        const std::string& key = mapping.slot;
        std::string lower = key;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        if (lower.rfind("shader.", 0) == 0) {
            // "shader.<material>" or "shader.<slot>.<material>". A material name
            // never holds a dot, so the second dot is unambiguous.
            std::string rest = key.substr(7);
            std::string slot;
            const size_t dot = rest.find('.');
            if (dot != std::string::npos) {
                slot = rest.substr(0, dot);
                rest = rest.substr(dot + 1);
            }
            plan.shaders.push_back(
                ShaderRule{std::move(rest), mapping.groups.front(), std::move(slot)});
            continue;
        }
        if (lower == "lamp_box") {
            LampBox box;
            std::istringstream stream(mapping.groups.front());
            stream >> box.index >> box.material >> box.min[0] >> box.max[0] >> box.min[1] >>
                box.max[1] >> box.min[2] >> box.max[2];
            if (stream) plan.lamp_boxes.push_back(box);
            continue;
        }
        if (lower == "lamp_from") {
            for (const std::string& slot : mapping.groups) plan.lamp_from.push_back(slot);
            continue;
        }
        if (lower.rfind("frame.", 0) == 0) {
            VehiclePlan::SlotFrame frame;
            std::istringstream stream(mapping.groups.front());
            stream >> frame.t[0] >> frame.t[1] >> frame.t[2] >> frame.r[0] >> frame.r[1] >>
                frame.r[2];
            if (!(stream >> frame.scale)) {
                frame.scale = 1.0f;
                stream.clear();
            }
            std::string mode;
            if (stream >> mode) frame.rigid = mode == "rigid";
            plan.frames[key.substr(6)] = frame;
            continue;
        }
        if (lower.rfind("license.", 0) == 0) {
            std::array<float, 12> corners{};
            std::istringstream stream(mapping.groups.front());
            bool complete = true;
            for (float& value : corners) complete = complete && static_cast<bool>(stream >> value);
            if (complete) plan.licenses[key.substr(8)] = corners;
            continue;
        }
        if (lower.rfind("exhaust.", 0) == 0) {
            std::array<float, 3> at{};
            std::istringstream stream(mapping.groups.front());
            if (stream >> at[0] >> at[1] >> at[2]) {
                plan.exhausts[key.substr(8)] = at;
                std::string word;
                if (stream >> word && (word == "single" || word == "SINGLE")) {
                    plan.exhaust_single.insert(key.substr(8));
                }
            } else {
                LARECOMP_APP_ERROR("[mods] parts.txt: {} wants 'x y z [single]'", key);
            }
            continue;
        }
        if (lower.rfind("locator.", 0) == 0) {
            const std::string rest = key.substr(8);
            const size_t dot = rest.find('.');
            std::array<float, 3> at{};
            std::istringstream stream(mapping.groups.front());
            if (dot == std::string::npos || dot == 0 || dot + 1 >= rest.size() ||
                !(stream >> at[0] >> at[1] >> at[2])) {
                LARECOMP_APP_ERROR("[mods] parts.txt: {} wants 'locator.<slot>.<bone prefix> = x y z'", key);
            } else {
                plan.locators[rest.substr(0, dot)].emplace_back(rest.substr(dot + 1), at);
            }
            continue;
        }
        if (lower.rfind("band.", 0) == 0) {
            plan.bands[key.substr(5)] = std::strtof(mapping.groups.front().c_str(), nullptr);
            continue;
        }
        if (lower.rfind("light.", 0) == 0) {
            if (mapping.groups.front() == "vertex") {
                plan.lights.insert(key.substr(6));
            } else {
                LARECOMP_APP_ERROR("[mods] parts.txt: {} wants 'vertex'", key);
            }
            continue;
        }
        if (lower.rfind("zone.", 0) == 0) {
            const std::string rest = key.substr(5);
            const size_t dot = rest.find('.');
            char* end = nullptr;
            const long zone = std::strtol(mapping.groups.front().c_str(), &end, 10);
            if (dot == std::string::npos || dot == 0 || dot + 1 >= rest.size() ||
                end == mapping.groups.front().c_str() || zone < 0 || zone > 24) {
                LARECOMP_APP_ERROR("[mods] parts.txt: {} wants 'zone.<slot>.<material> = 0..24'", key);
            } else {
                plan.zones[rest.substr(0, dot)][rest.substr(dot + 1)] = static_cast<int8_t>(zone);
            }
            continue;
        }
        if (lower.rfind("bone.", 0) == 0) {
            std::array<float, 6> pose{};
            std::istringstream stream(mapping.groups.front());
            if (stream >> pose[0] >> pose[1] >> pose[2] >> pose[3] >> pose[4] >> pose[5]) {
                plan.bone_poses[key.substr(5)] = pose;
            } else {
                LARECOMP_APP_ERROR("[mods] parts.txt: {} wants 'tx ty tz rx ry rz'", key);
            }
            continue;
        }
        if (lower.rfind("template.", 0) == 0) {
            plan.part_template[key.substr(9)] = mapping.groups.front();
            continue;
        }
        if (lower == "extend") {
            plan.extend = mapping.groups.front() != "0";
            continue;
        }
        if (lower.rfind("garage.", 0) == 0) {
            std::array<std::string, 4> line;
            std::istringstream stream(mapping.groups.front());
            if (stream >> line[0] >> line[1] >> line[2] >> line[3]) {
                plan.garage_lines[key.substr(7)].push_back(line);
            } else {
                LARECOMP_APP_ERROR("[mods] parts.txt: {} wants 'key brand price variant'", key);
            }
            continue;
        }
        if (lower == "driver_offset") {
            std::istringstream stream(mapping.groups.front());
            plan.driver_offset_set = static_cast<bool>(stream >> plan.driver_offset[0] >>
                                                       plan.driver_offset[1] >> plan.driver_offset[2]);
            if (!plan.driver_offset_set) {
                LARECOMP_APP_ERROR("[mods] parts.txt: driver_offset wants 'dx dy dz'");
            }
            continue;
        }
        if (lower.rfind("dial.", 0) == 0) {
            DialClip dial;
            dial.clip = key.substr(5);
            std::istringstream pose(mapping.groups.front());
            bool ok = static_cast<bool>(pose >> dial.translation[0] >> dial.translation[1] >>
                                        dial.translation[2] >> dial.rotation[0] >>
                                        dial.rotation[1] >> dial.rotation[2]);
            for (size_t i = 1; i < mapping.groups.size() && ok; ++i) {
                std::istringstream knot(mapping.groups[i]);
                float frame = 0.0f, degrees = 0.0f;
                ok = static_cast<bool>(knot >> frame >> degrees);
                if (ok) dial.sweep.emplace_back(frame, degrees);
            }
            if (ok && !dial.sweep.empty()) {
                plan.dials.push_back(std::move(dial));
            } else {
                LARECOMP_APP_ERROR("[mods] parts.txt: {} wants 'tx ty tz rx ry rz, frame degrees, "
                                   "...'", key);
            }
            continue;
        }
        if (lower.rfind("weight.", 0) == 0) {
            plan.effect_weight[key.substr(7)] =
                std::strtof(mapping.groups.front().c_str(), nullptr);
            continue;
        }
        if (lower == "donor") {
            plan.donor = mapping.groups.front();
            continue;
        }
        if (lower == "driver") {
            plan.driver = mapping.groups.front();
            continue;
        }
        if (lower == "verbatim") {
            plan.verbatim = mapping.groups.front() != "0";
            continue;
        }
        if (lower == "plate") {
            // Three numbers on one line arrive as ONE group, like `offset`.
            // Reading a number per group took the first and left the plate
            // at (0 0 0), which is why the log said "kept as the donor drew it".
            std::istringstream stream(mapping.groups.front());
            for (int i = 0; i < 3; ++i) stream >> plan.plate[i];
            continue;
        }
        if (lower == "tune") {
            plan.rename_tune = mapping.groups.front() == "rename";
            continue;
        }
        if (lower.rfind("tune.", 0) == 0) {
            plan.tune_overrides.emplace_back(key.substr(5), mapping.groups.front());
            continue;
        }
        if (lower == "paint_shade") {
            plan.paint_shade =
                static_cast<uint32_t>(std::strtoul(mapping.groups.front().c_str(), nullptr, 16));
            continue;
        }
        if (lower == "atlas_cell") {
            const unsigned long cell = std::strtoul(mapping.groups.front().c_str(), nullptr, 10);
            // A power of two, 256..1024: the grid only resamples cleanly in
            // powers of two (BuildMeshAtlas), and past 1024 a cabin texture
            // costs more than the rest of the pack.
            if (cell >= 256 && cell <= 1024 && (cell & (cell - 1)) == 0)
                plan.atlas_cell = static_cast<uint32_t>(cell);
            continue;
        }
        if (lower == "silence") {
            for (const std::string& slot : mapping.groups) plan.silenced.push_back(slot);
            continue;
        }
        if (lower == "flat_uv") {
            for (const std::string& effect : mapping.groups) plan.flat_uv.push_back(effect);
            continue;
        }
        if (lower == "keep") {
            for (const std::string& effect : mapping.groups) plan.kept.push_back(effect);
            continue;
        }
        if (lower == "scale") {
            plan.scale = std::strtof(mapping.groups.front().c_str(), nullptr);
            plan.placed = true;
            continue;
        }
        if (lower == "yaw") {
            plan.yaw = std::strtof(mapping.groups.front().c_str(), nullptr);
            continue;
        }
        if (lower == "pitch") {
            plan.pitch = std::strtof(mapping.groups.front().c_str(), nullptr);
            continue;
        }
        if (lower == "roll") {
            plan.roll = std::strtof(mapping.groups.front().c_str(), nullptr);
            continue;
        }
        if (lower == "offset") {
            // Three numbers on one line, so they arrive as a single "group".
            std::istringstream stream(mapping.groups.front());
            for (int i = 0; i < 3; ++i) stream >> plan.offset[i];
            plan.placed = true;
            continue;
        }
        plan.slots.push_back(mapping);
    }
    return plan;
}

// Which MCLA shader index each of the mod's materials must be drawn with, for
// one drawable of the car.
//
// `effects` is what the donor's own material pack states, one entry per shader
// index; a rule names an effect and the first shader running it wins. A rule
// naming an effect the donor does not have is dropped with a line in the log --
// sending those triangles somewhere else without saying so would be worse.
//
// `slot` is empty for the body and a part slot otherwise. Unqualified rules are
// read first and the slot's own rules are read after, so a slot rule overwrites
// the general one for that material and nothing else.
//
// `drawn` is the set of shader indices the BODY actually renders with, and it
// is not the same set as the material pack's. Measured on vp_chv_impala_96: the
// pack states 47 materials, the body draws 13, and CarPaintCustomizable appears
// at BOTH 19 and 23 with only 23 drawn. Matching by name alone takes the first
// in the pack, which is 19, and 19 has no geometry -- so the whole painted
// shell, 31,844 triangles, was silently left as the donor's and the car came
// back looking like a Chevrolet Impala. Pass it empty to match against the pack
// as before.
std::map<std::string, uint32_t> ResolveShaderMap(const VehiclePlan& plan,
                                                 const std::vector<uint32_t>& effects,
                                                 const std::vector<uint32_t>& drawn,
                                                 const std::string& mod_name,
                                                 const std::string& car, int32_t& fallback,
                                                 const std::string& slot = std::string(),
                                                 std::map<std::string, uint32_t>* borrowed =
                                                     nullptr) {
    auto has_geometry = [&](size_t index) {
        return drawn.empty() || (index < drawn.size() && drawn[index] != 0);
    };
    std::map<std::string, uint32_t> out;
    fallback = -1;

    std::vector<const ShaderRule*> ordered;
    for (const ShaderRule& rule : plan.shaders) {
        if (rule.slot.empty()) ordered.push_back(&rule);
    }
    for (const ShaderRule& rule : plan.shaders) {
        if (!rule.slot.empty() && rule.slot == slot) ordered.push_back(&rule);
    }

    for (const ShaderRule* entry : ordered) {
        const ShaderRule& rule = *entry;
        // A rich donor runs the same effect on many shaders -- the Impala has
        // fourteen InteriorTrim materials, one per surface of its cabin, each
        // reading a texture of its own -- and a name alone can only ever name
        // the first of them. "#N" says which: "InteriorTrim#3" is the fourth
        // shader running InteriorTrim, and a bare "#12" is shader twelve
        // whatever it runs. Without the suffix the first match is taken, so
        // nothing already written changes meaning.
        std::string effect_name = rule.effect;
        int32_t nth = 0;
        const size_t hash = effect_name.find('#');
        if (hash != std::string::npos) {
            const std::string digits = effect_name.substr(hash + 1);
            if (digits.empty() ||
                digits.find_first_not_of("0123456789") != std::string::npos) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: '{}' does not end in a shader number",
                                   mod_name, car, rule.effect);
                continue;
            }
            nth = std::atoi(digits.c_str());
            effect_name.erase(hash);
        }

        int32_t shader = -1;
        if (effect_name.empty()) {
            // "#12": the shader index itself, for a donor whose effect names do
            // not tell its materials apart.
            if (static_cast<size_t>(nth) >= effects.size()) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: the donor has {} shaders, so '{}' has "
                                   "nowhere to go", mod_name, car, effects.size(), rule.effect);
                continue;
            }
            shader = nth;
            if (!has_geometry(static_cast<size_t>(nth))) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: shader {} exists but the body draws "
                                   "nothing with it, so '{}' would be written into nothing",
                                   mod_name, car, nth, rule.effect);
                continue;
            }
        } else {
            const int32_t effect = CarEffectIndex(effect_name);
            if (effect < 0) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: '{}' is not one of the game's car "
                                   "shaders", mod_name, car, effect_name);
                continue;
            }
            // Only the occurrences that have geometry are counted, so "#1"
            // means the second DRAWN one rather than the second in the pack.
            int32_t seen = 0, in_pack = 0;
            for (size_t i = 0; i < effects.size(); ++i) {
                if (effects[i] != static_cast<uint32_t>(effect)) continue;
                ++in_pack;
                if (!has_geometry(i)) continue;
                if (seen++ < nth) continue;
                shader = static_cast<int32_t>(i);
                break;
            }
            if (shader < 0 && seen > 0) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: the body draws with {} {} time(s), so "
                                   "'{}' has nowhere to go", mod_name, car, effect_name, seen,
                                   rule.effect);
                continue;
            }
            if (shader < 0 && in_pack > 0 && !slot.empty() && rule.slot.empty()) {
                continue;   // a body rule, and this slot simply does not draw that shader
            }
            // A rule written for THIS slot asking for a shader the slot does
            // not draw: the donor's bumpers have no Chrome, and a bumper's
            // chrome strip still has to fall with it. Borrowed -- written into
            // a submesh the slot has spare and repointed (see WriteIntoHost).
            // The material is kept out of the ordinary passes, or the fallback
            // would take it as well.
            if (shader < 0 && in_pack > 0 && borrowed && !rule.slot.empty() &&
                rule.material != "*") {
                int32_t pack_shader = -1, occurrence = 0;
                for (size_t i = 0; i < effects.size(); ++i) {
                    if (effects[i] != static_cast<uint32_t>(effect)) continue;
                    if (occurrence++ < nth) continue;
                    pack_shader = static_cast<int32_t>(i);
                    break;
                }
                if (pack_shader >= 0) {
                    (*borrowed)[rule.material] = static_cast<uint32_t>(pack_shader);
                    out[rule.material] = 0xFFFFFFFFu;
                    continue;
                }
            }
            if (shader < 0 && in_pack > 0) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: the donor's pack states {} {} time(s) "
                                   "and the body draws NONE of them, so '{}' would be written "
                                   "into nothing -- pick a shader the body renders",
                                   mod_name, car, effect_name, in_pack, rule.material);
                continue;
            }
        }
        if (shader < 0) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: the donor draws nothing with {}, so '{}' "
                               "has nowhere to go", mod_name, car, rule.effect, rule.material);
            continue;
        }
        if (rule.material == "*") {
            fallback = shader;
        } else {
            out[rule.material] = static_cast<uint32_t>(shader);
        }
    }
    return out;
}

// The triangles of `mesh` whose material is drawn by `shader`, as a mesh of
// their own. Vertices are renumbered, so what comes back stands alone.
Mesh ExtractShader(const Mesh& mesh, const std::map<std::string, uint32_t>& shader_of,
                   int32_t fallback, uint32_t shader) {
    std::vector<uint32_t> remap(mesh.vertices.size(), 0xFFFFFFFFu);
    Mesh out;
    out.images = mesh.images;

    for (const MeshPart& part : mesh.parts) {
        const auto rule = shader_of.find(part.material);
        const int32_t target =
            rule != shader_of.end() ? static_cast<int32_t>(rule->second) : fallback;
        if (target < 0 || static_cast<uint32_t>(target) != shader) continue;

        MeshPart copy = part;
        copy.first_vertex = static_cast<uint32_t>(out.vertices.size());
        for (uint32_t i = 0; i < part.vertex_count; ++i) {
            const uint32_t source = part.first_vertex + i;
            remap[source] = static_cast<uint32_t>(out.vertices.size());
            out.vertices.push_back(mesh.vertices[source]);
        }
        out.parts.push_back(std::move(copy));
    }

    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t a = remap[mesh.indices[i]];
        const uint32_t b = remap[mesh.indices[i + 1]];
        const uint32_t c = remap[mesh.indices[i + 2]];
        if (a == 0xFFFFFFFFu || b == 0xFFFFFFFFu || c == 0xFFFFFFFFu) continue;
        out.indices.push_back(a);
        out.indices.push_back(b);
        out.indices.push_back(c);
    }
    return out;
}

// The most triangles one submesh is asked to hold.
//
// A submesh is drawn by one PM4 draw whose index count is sixteen bits, so 65535
// indices -- 21,845 triangles -- is all one can state, and a drawable carries
// as many submeshes of a shader as its donor happened to. A hi-detail shell is
// 24,000 triangles of paint and the wide-body slot has ONE paint submesh: the
// rewrite welded it down by a fifth, over and over, until it fitted, and a
// 33,000-triangle shell came back at 16,891. Everything above this limit is
// written into the drawable's spare submeshes instead (SpillIntoSpares).
constexpr size_t kSubmeshTriangles = 20000;

// A pass's mesh cut into pieces of at most `limit` triangles, in order along the
// car's length so each piece is one compact stretch of it. Vertices are copied
// per piece, grouped under the primitive they came from, so images and
// materials follow their triangles.
std::vector<Mesh> SplitByTriangles(const Mesh& mesh, size_t limit) {
    const size_t count = mesh.indices.size() / 3;
    std::vector<uint32_t> order(count);
    for (size_t i = 0; i < count; ++i) order[i] = static_cast<uint32_t>(i);
    auto depth = [&](uint32_t t) {
        float z = 0.0f;
        for (int c = 0; c < 3; ++c) z += mesh.vertices[mesh.indices[t * 3 + c]].pz;
        return z;
    };
    std::stable_sort(order.begin(), order.end(),
                     [&](uint32_t a, uint32_t b) { return depth(a) < depth(b); });

    const size_t pieces = (count + limit - 1) / limit;
    const size_t per = (count + pieces - 1) / pieces;
    std::vector<Mesh> out;
    for (size_t first = 0; first < count; first += per) {
        const size_t last = std::min(count, first + per);
        std::vector<char> used(mesh.vertices.size(), 0);
        for (size_t k = first; k < last; ++k) {
            for (int c = 0; c < 3; ++c) used[mesh.indices[order[k] * 3 + c]] = 1;
        }
        std::vector<uint32_t> remap(mesh.vertices.size(), 0xFFFFFFFFu);
        Mesh piece;
        piece.images = mesh.images;
        for (const MeshPart& part : mesh.parts) {
            MeshPart copy = part;
            copy.first_vertex = static_cast<uint32_t>(piece.vertices.size());
            uint32_t taken = 0;
            for (uint32_t i = 0; i < part.vertex_count; ++i) {
                const uint32_t source = part.first_vertex + i;
                if (!used[source]) continue;
                remap[source] = static_cast<uint32_t>(piece.vertices.size());
                piece.vertices.push_back(mesh.vertices[source]);
                ++taken;
            }
            if (taken == 0) continue;
            copy.vertex_count = taken;
            piece.parts.push_back(std::move(copy));
        }
        for (size_t k = first; k < last; ++k) {
            for (int c = 0; c < 3; ++c) piece.indices.push_back(remap[mesh.indices[order[k] * 3 + c]]);
        }
        out.push_back(std::move(piece));
    }
    return out;
}

// Moves the whole mesh into the game's space, once, before any slot sees it.
//
// The per-slot placement above centres a part on the box of the part it
// replaces, which is right when a mod is a set of parts standing in for the
// donor's. A whole-body swap wants the opposite: one measured transform for the
// entire car, so its wheels land on the axles the donor's skeleton keeps rather
// than wherever a bounding box happened to sit. The numbers come from
// measurement -- the donor states its axles in its own skeleton (`axl_0..3`),
// the mod states its wheels, and the ratio of the two wheelbases is the scale.
void PlaceCar(Mesh& mesh, const VehiclePlan& plan) {
    TransformMesh(mesh, plan.yaw, plan.pitch, plan.roll, plan.scale);
    for (MeshVertex& vertex : mesh.vertices) {
        vertex.px += plan.offset[0];
        vertex.py += plan.offset[1];
        vertex.pz += plan.offset[2];
    }
}

// Renames a donor's own name where it is written inside a resource.
//
// The tune resource states the car it belongs to a dozen times -- "<car>",
// "<car>_base", "<car>_mods", "E@<car>" -- and those are the names the tune
// objects are filed under when the vehicle is built (sub_82363990 formats
// exactly those). A clone left carrying the donor's name would have its tunes
// looked up under a name that is not its own.
//
// Strings are rewritten where they sit, so the new name has to be no longer
// than the donor's; everything after it is kept and the slack is zeroed. Any
// word in the resource holding the RAGE hash of a string that changed is
// rewritten too, which is what keeps a dictionary's parallel hash array in step
// without having to know where that array is.
size_t RenameInResource(std::vector<uint8_t>& data, const std::string& from,
                        const std::string& to) {
    if (from.empty() || to.size() > from.size()) return 0;

    std::vector<std::pair<uint32_t, uint32_t>> hashes;  // old -> new
    size_t renamed = 0;

    for (size_t at = 0; at + from.size() <= data.size();) {
        if (std::memcmp(data.data() + at, from.data(), from.size()) != 0) {
            ++at;
            continue;
        }
        // Only a whole, NUL-terminated, printable string is a name. Anything
        // else that happens to hold these bytes is left alone.
        size_t start = at;
        while (start > 0 && data[start - 1] >= 0x20 && data[start - 1] < 0x7F) --start;
        size_t end = at + from.size();
        while (end < data.size() && data[end] >= 0x20 && data[end] < 0x7F) ++end;
        if (end >= data.size() || data[end] != 0) {
            at += from.size();
            continue;
        }

        const std::string before(reinterpret_cast<const char*>(data.data() + start), end - start);
        std::string after = before;
        for (size_t found = after.find(from); found != std::string::npos;
             found = after.find(from, found + to.size())) {
            after.replace(found, from.size(), to);
        }
        hashes.emplace_back(RageHash(before), RageHash(after));

        std::memcpy(data.data() + start, after.data(), after.size());
        std::memset(data.data() + start + after.size(), 0, (end - start) - after.size());
        ++renamed;
        at = end;
    }

    for (const auto& [old_hash, new_hash] : hashes) {
        for (size_t at = 0; at + 4 <= data.size(); at += 4) {
            if (LoadBE32(data.data() + at) != old_hash) continue;
            data[at + 0] = static_cast<uint8_t>(new_hash >> 24);
            data[at + 1] = static_cast<uint8_t>(new_hash >> 16);
            data[at + 2] = static_cast<uint8_t>(new_hash >> 8);
            data[at + 3] = static_cast<uint8_t>(new_hash);
        }
    }
    return renamed;
}

// Changes named fields of a car's tune, in place, after it has been renamed.
//
// The two objects a crash reads, measured in the IDB. sub_82385948 registers
// mcCarModelTune (208 bytes) and sub_82383CE8 mcCarDamageTune (288 bytes), each
// writing its members' offsets into the parMember table as it goes. The enums
// are the name tables at 0x827E81E4 -- bumpers: NoMovement, AllowLoose,
// AllowBroken -- and 0x827E81F4 -- hood and boot: NoMovement, NormalMovement,
// ReverseMovement. In the tune resource every object starts with a word that is
// the same for its class on each car read so far (0xECEB5700 for the model
// tune, 0x20E45700 for the damage tune, on the Impala and on the Murcielago),
// then carries zero at +16 and 0x01000000 at +20.
//
// What those two ship, for the record: bumpers AllowBroken front and rear on
// both, hood NormalMovement on both, boot NormalMovement on the Impala and
// ReverseMovement on the Murcielago -- its engine cover is hinged at the back,
// model 3 of its body running forward of the bone where the Impala's boot lid,
// model 0, runs back -- and MaxDamage/MedDamage 325/250 against 400/350.
size_t ApplyTuneOverrides(std::vector<uint8_t>& data,
                          const std::vector<std::pair<std::string, std::string>>& overrides,
                          const std::string& mod_name, const std::string& car) {
    constexpr uint32_t kModelTune = 0xECEB5700u;
    constexpr uint32_t kDamageTune = 0x20E45700u;
    // 'B' bumper enum, 'P' panel enum, 'f' float, 'b' byte flag.
    struct Field {
        const char* name;
        uint32_t object;
        uint32_t offset;
        char kind;
    };
    static constexpr Field kFields[] = {
        {"cFrontBumperMovement", kModelTune, 184, 'B'},
        {"cRearBumperMovement", kModelTune, 188, 'B'},
        {"cHoodMovement", kModelTune, 192, 'P'},
        {"cTrunkMovement", kModelTune, 196, 'P'},
        {"bDoubleSidedTrunk", kModelTune, 200, 'b'},
        {"MaxDamage", kDamageTune, 24, 'f'},
        {"MedDamage", kDamageTune, 28, 'f'},
    };
    static const char* const kBumper[] = {"NoMovement", "AllowLoose", "AllowBroken"};
    static const char* const kPanel[] = {"NoMovement", "NormalMovement", "ReverseMovement"};

    auto equal = [](std::string_view a, std::string_view b) {
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) ==
                          std::tolower(static_cast<unsigned char>(y));
               });
    };
    // The one object of a class. Anything but exactly one and nothing is written:
    // a tune this does not recognise is left as it came.
    auto find_object = [&](uint32_t tag) -> int64_t {
        int64_t found = -1;
        for (size_t at = 0; at + 24 <= data.size(); at += 16) {
            if (LoadBE32(data.data() + at) != tag || LoadBE32(data.data() + at + 16) != 0 ||
                LoadBE32(data.data() + at + 20) != 0x01000000u) {
                continue;
            }
            if (found >= 0) return -2;
            found = static_cast<int64_t>(at);
        }
        return found;
    };
    auto store = [&](size_t at, uint32_t value) {
        data[at + 0] = static_cast<uint8_t>(value >> 24);
        data[at + 1] = static_cast<uint8_t>(value >> 16);
        data[at + 2] = static_cast<uint8_t>(value >> 8);
        data[at + 3] = static_cast<uint8_t>(value);
    };

    size_t applied = 0;
    for (const auto& [name, value] : overrides) {
        const Field* field = nullptr;
        for (const Field& candidate : kFields) {
            if (equal(candidate.name, name)) field = &candidate;
        }
        if (!field) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: tune.{} is not a field this can change",
                               mod_name, car, name);
            continue;
        }
        const int64_t object = find_object(field->object);
        if (object < 0 || static_cast<size_t>(object) + field->offset + 4 > data.size()) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: tune.{}: {} object of its class in the "
                               "tune, left as it came", mod_name, car, name,
                               object == -2 ? "more than one" : "no");
            continue;
        }
        const size_t at = static_cast<size_t>(object) + field->offset;

        if (field->kind == 'B' || field->kind == 'P') {
            const char* const* names = field->kind == 'B' ? kBumper : kPanel;
            int32_t wanted = -1;
            for (int32_t i = 0; i < 3; ++i) {
                if (equal(names[i], value)) wanted = i;
            }
            if (wanted < 0 && !value.empty() &&
                value.find_first_not_of("0123456789") == std::string::npos) {
                wanted = std::atoi(value.c_str());
            }
            if (wanted < 0 || wanted > 2) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: tune.{} = {}: expected {}, {} or {}",
                                   mod_name, car, name, value, names[0], names[1], names[2]);
                continue;
            }
            const uint32_t was = LoadBE32(data.data() + at);
            store(at, static_cast<uint32_t>(wanted));
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: tune {} {} -> {}", mod_name, car,
                              field->name, was <= 2 ? names[was] : std::to_string(was).c_str(),
                              names[wanted]);
        } else if (field->kind == 'b') {
            const bool on = value == "1" || equal(value, "true");
            const uint8_t was = data[at];
            data[at] = on ? 1 : 0;
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: tune {} {} -> {}", mod_name, car,
                              field->name, was, on ? 1 : 0);
        } else {
            const float wanted = std::strtof(value.c_str(), nullptr);
            uint32_t bits = 0, was_bits = LoadBE32(data.data() + at);
            float was = 0.0f;
            std::memcpy(&bits, &wanted, sizeof(bits));
            std::memcpy(&was, &was_bits, sizeof(was));
            store(at, bits);
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: tune {} {} -> {}", mod_name, car,
                              field->name, was, wanted);
        }
        ++applied;
    }
    return applied;
}

// The 55 part slots a player vehicle can carry, in the order the loader walks
// them (the table at 0x827E9608, read by sub_823723C8). It asks for
// `<slot><index>_lod_<lod>` with index 0..9 and lod 0..2 for every one of them,
// so these names plus that shape are the whole vocabulary of a car's folder --
// which is what lets a donor's hash-named files be recognised and renamed.
const char* const kCarSlots[] = {
    "conv_top",    "conv_topup",  "hood",        "bumper_r",    "trunk_swap",
    "intercooler", "bumper_f",    "fenders",     "skirts",      "spoiler",
    "spoiler_b",   "headlight",   "taillight",   "taillight_b", "frontgrill",
    "wheeliebar",  "blower",      "bike_tail",   "bike_tank",   "bike_cowl",
    "door_l",      "door_r",      "conv_topdown", "exh_pipe",   "exh_side",
    "armfl",       "armfr",       "armrl",       "armrr",       "shockfl",
    "shockfr",     "shockrl",     "shockrr",     "guiderl",     "guiderr",
    "axle",        "subbumf",     "subbumr",     "widebody",    "spoiler_wide",
    "hood_wide",   "door_l_wide", "door_r_wide", "trunk_wide",  "interior",
    "seats_f",     "seats_p",     "door_l_int",  "door_r_int",  "stereo",
    "stereo_l",    "stereo_r",    "steer_whl",   "post_gauge",  "occluder_",
};

// Every file name a car's folder can hold, as hash -> name. The archive files
// them by hash and keeps no strings, so this is the only way to know what a
// donor's children are called -- and a child whose hash is not in here is
// copied under its hash instead of being guessed at.
std::map<uint32_t, std::string> CarFolderNames(const std::string& car) {
    std::map<uint32_t, std::string> out;
    auto put = [&](std::string name) { out.emplace(RageHash(name), std::move(name)); };

    for (int lod = 0; lod < 3; ++lod) put("body_lod_" + std::to_string(lod) + ".xrsc");
    for (const char* extension : {".xct", ".xspm", ".xtl", ".xtp"}) put(car + extension);
    for (const char* slot : kCarSlots) {
        for (int index = 0; index < 10; ++index) {
            for (int lod = 0; lod < 3; ++lod) {
                put(std::string(slot) + std::to_string(index) + "_lod_" + std::to_string(lod) +
                    ".xrsc");
            }
        }
    }
    return out;
}

// "<slot><index>" (bumper_f5, occluder_0) -> the slot's place in kCarSlots and
// the index. The index is one digit: the loader asks for 0..9.
bool SplitPartName(const std::string& name, int& slot, int& index) {
    if (name.size() < 2 || !std::isdigit(static_cast<unsigned char>(name.back()))) return false;
    const std::string family = name.substr(0, name.size() - 1);
    for (int s = 0; s < static_cast<int>(std::size(kCarSlots)); ++s) {
        if (family == kCarSlots[s]) {
            slot = s;
            index = name.back() - '0';
            return true;
        }
    }
    return false;
}

// The donor file a slot is built from: its own, unless `template.` names another.
std::string TemplateSlot(const VehiclePlan& plan, const std::string& slot) {
    const auto it = plan.part_template.find(slot);
    return it != plan.part_template.end() ? it->second : slot;
}

// The quad a licence plate is drawn on, from its corners as seen from outside:
// top-left, top-right, bottom-left, bottom-right. UV (0,0) is the top-left of
// the plate picture, as on the donor's own quad (bumper_r0: TEX0 (0,0) at the
// top of its -x edge seen from behind), and the two triangles wind
// counter-clockwise seen from outside, like the rest of the model.
Mesh LicenseQuad(const std::array<float, 12>& corner) {
    const float* tl = &corner[0];
    const float* tr = &corner[3];
    const float* bl = &corner[6];
    const float* br = &corner[9];
    float down[3], right[3];
    for (int i = 0; i < 3; ++i) {
        down[i] = bl[i] - tl[i];
        right[i] = tr[i] - tl[i];
    }
    float normal[3] = {down[1] * right[2] - down[2] * right[1],
                       down[2] * right[0] - down[0] * right[2],
                       down[0] * right[1] - down[1] * right[0]};
    const float length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] +
                                   normal[2] * normal[2]);
    if (length > 0.0f) {
        for (float& value : normal) value /= length;
    }

    Mesh quad;
    const float* points[4] = {tl, tr, bl, br};
    const float uv[4][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}};
    for (int i = 0; i < 4; ++i) {
        MeshVertex vertex;
        vertex.px = points[i][0];
        vertex.py = points[i][1];
        vertex.pz = points[i][2];
        vertex.nx = normal[0];
        vertex.ny = normal[1];
        vertex.nz = normal[2];
        vertex.u = uv[i][0];
        vertex.v = uv[i][1];
        quad.vertices.push_back(vertex);
    }
    quad.indices = {0, 2, 1, 1, 2, 3};
    MeshPart part;
    part.vertex_count = 4;
    quad.parts.push_back(part);
    return quad;
}

// Draws `mesh` with a shader this drawable has no submesh of, by taking over a
// submesh it has spare -- one no pass claimed, whose layout carries normals and
// UVs (stride 24 and up; the BlackMatte blockers are position-only at 12) --
// and repointing it at `wanted`. A host named `preferred` is taken first. Host
// and wanted are both marked claimed, so the silencing that follows leaves the
// repointed submesh alone. Returns the host's shader index, or -1.
//
// With `only_model` set the host is that model's submesh and no other model's,
// and `drawn`/`claimed` have to describe that model alone. A model the shell
// pass already silenced gets the host's shipped counts back from `pristine`
// first, since the colour word is flooded from the vertices the host still has.
//
// With `host_semantics` (ShaderVertexSemantics of the same model) the host is
// the one whose layout serves `wanted_semantics` best (LayoutFitScore), the
// preferred name still first; without it, the first spare in index order.
int32_t WriteIntoHost(Rsc5Resource& resource, const Mesh& mesh, uint32_t wanted,
                      std::string_view preferred, const std::vector<uint32_t>& effects,
                      const std::vector<uint32_t>& drawn, std::vector<bool>& claimed,
                      std::string& error, uint32_t fixed_shade = 0, int32_t only_model = -1,
                      const Rsc5Resource* pristine = nullptr,
                      const std::vector<uint32_t>* host_semantics = nullptr,
                      uint32_t wanted_semantics = 0) {
    int32_t host = -1;
    if (host_semantics) {
        int best = std::numeric_limits<int>::max();
        for (uint32_t shader = 0; shader < effects.size(); ++shader) {
            if (shader == wanted || shader >= claimed.size() || claimed[shader]) continue;
            if (shader >= drawn.size() || drawn[shader] < 24) continue;
            const uint32_t mask =
                shader < host_semantics->size() ? (*host_semantics)[shader] : 0u;
            int score = LayoutFitScore(mask, wanted_semantics);
            if (!preferred.empty() && CarEffectName(effects[shader]) == preferred) score -= 1000;
            if (score < best) {
                best = score;
                host = static_cast<int32_t>(shader);
            }
        }
    }
    for (int pass = 0; pass < 2 && host < 0 && !host_semantics; ++pass) {
        for (uint32_t shader = 0; shader < effects.size(); ++shader) {
            if (shader == wanted || shader >= claimed.size() || claimed[shader]) continue;
            if (shader >= drawn.size() || drawn[shader] < 24) continue;
            if (pass == 0 && CarEffectName(effects[shader]) != preferred) continue;
            host = static_cast<int32_t>(shader);
            break;
        }
    }
    if (host < 0) {
        error = "this drawable has no spare submesh with normals and UVs to draw it in";
        return -1;
    }
    if (pristine && only_model >= 0) RestoreModelGeometry(resource, *pristine, only_model, host);

    MeshOffset offset;
    offset.pre_fitted = true;
    offset.uniform_shade = true;
    offset.fixed_shade = fixed_shade;
    offset.submeshes = true;
    offset.allow_untextured = true;
    offset.keep_unused = false;
    offset.only_shader = host;
    offset.only_model = only_model;
    offset.force_shader = static_cast<int32_t>(wanted);
    offset.block_align = VirtualBlockSize(resource);
    offset.grow_buffers = true;
    offset.grow_slack = 4096;
    RewriteStats stats;
    if (!RewriteDrawableGeometry(resource, mesh, 0, offset, error, &stats)) return -1;
    claimed[static_cast<size_t>(host)] = true;
    claimed[wanted] = true;
    return host;
}

// A plate quad, in this drawable's Underbody submesh (see VehiclePlan::licenses).
bool WriteLicensePlate(Rsc5Resource& resource, const Mesh& quad,
                       const std::vector<uint32_t>& effects, const std::vector<uint32_t>& drawn,
                       std::vector<bool>& claimed, std::string& error, int32_t only_model = -1,
                       const Rsc5Resource* pristine = nullptr,
                       const std::vector<uint32_t>* host_semantics = nullptr) {
    int32_t plate = -1;
    for (uint32_t shader = 0; shader < effects.size() && plate < 0; ++shader) {
        if (std::string_view(CarEffectName(effects[shader])) == "LicensePlate") {
            plate = static_cast<int32_t>(shader);
        }
    }
    if (plate < 0) {
        error = "the donor's pack has no LicensePlate shader";
        return false;
    }
    // The donor's own plate quad (bumper_r0) is shaded 0x7C020000..0x7D020000 on
    // its open edge and 0x55030000 under the boot lip; the open value is used
    // for the whole quad, front and back alike.
    constexpr uint32_t kPlateShade = 0x7D020000u;
    return WriteIntoHost(resource, quad, static_cast<uint32_t>(plate), "Underbody", effects,
                         drawn, claimed, error, kPlateShade, only_model, pristine, host_semantics,
                         CarVertexSemantics()) >= 0;
}

// The colour word a pass of this effect is flooded with, or 0 for the flood of
// the drawable's own donor submesh. See VehiclePlan::paint_shade.
uint32_t PaintShade(const VehiclePlan& plan, uint32_t effect) {
    return plan.paint_shade &&
                   std::string_view(CarEffectName(effect)) == "CarPaintCustomizable"
               ? plan.paint_shade
               : 0u;
}

// `body_m<N> = <groups>`: which model of the body drawable a line fills, or -1
// when the line is an ordinary part slot.
int32_t BodyModelSlot(const std::string& slot) {
    constexpr std::string_view kPrefix = "body_m";
    if (slot.size() <= kPrefix.size() || slot.compare(0, kPrefix.size(), kPrefix) != 0) return -1;
    const std::string digits = slot.substr(kPrefix.size());
    if (digits.find_first_not_of("0123456789") != std::string::npos) return -1;
    return std::atoi(digits.c_str());
}

// Writes groups of the model into one model of the body drawable, in the space
// of the bone that model hangs from.
//
// Not every panel the game moves is a part slot. vp_chv_impala_96 has no boot
// slot -- none of the 55 kinds sub_823723C8 walks is a boot lid on this car,
// nor on the Murcielago -- because the lid is model 0 of body_lod_0 itself,
// authored around the `tk` bone: x +-0.77, y -0.27..0.02, z 0..0.93 from the
// hinge. The skeleton agrees: `tk` sits at (0, 1.040, 1.848) off the root, and
// `splr`, which the spoilers hang from, is its child at zero offset. The tune's
// cTrunkMovement swings or drops that bone. A car-space shell never reaches the
// model -- the car_space_only guard silences it as bone-local, which is right
// for everything else in the body -- so the BMW's lid stayed welded to the
// shell whatever the tune said.
//
// The line works like a part slot: `frame.body_m<N>` (rigid: the bone's rest
// pose) moves the groups into the bone's space, `shader.body_m<N>.<MAT>` rules
// apply to them alone, a rule naming an effect the model does not draw borrows
// a spare submesh of that model, and `license.body_m<N>` puts the game's plate
// on it. It runs after the shell and the silencing, so each submesh it fills
// first gets its shipped counts back (the colour word is flooded from them),
// and whatever it leaves unfilled stays silenced. Hosts are picked by layout:
// a borrowed shader is drawn through the host's vertex declaration.
size_t WriteBodyModel(Rsc5Resource& resource, const Rsc5Resource& pristine, const Mesh& mesh,
                      const PartMapping& mapping, int32_t model, const VehiclePlan& plan,
                      const std::vector<uint32_t>& effects, const std::string& mod_name,
                      const std::string& car, int lod) {
    const auto frame = plan.frames.find(mapping.slot);
    if (frame == plan.frames.end() || !frame->second.rigid) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} needs a rigid frame.{} -- the rest pose of "
                           "the bone model {} hangs from", mod_name, car, mapping.slot,
                           mapping.slot, model);
        return 0;
    }
    Mesh source = ExtractGroups(mesh, mapping.groups);
    if (source.vertices.empty() || source.indices.size() < 3) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} names no geometry in the model", mod_name,
                           car, mapping.slot);
        return 0;
    }
    PlaceInBoneFrame(source, frame->second);

    // What this model draws, and how each of its submeshes is laid out -- read
    // off the template as it shipped, since the shell pass has zeroed the counts.
    std::vector<uint32_t> drawn, semantics, whole_semantics;
    ShaderVertexStrides(pristine, drawn, model);
    ShaderVertexSemantics(pristine, semantics, model);
    ShaderVertexSemantics(pristine, whole_semantics);
    if (drawn.empty()) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: the body has no model {}", mod_name, car,
                           mapping.slot, model);
        return 0;
    }
    drawn.resize(effects.size(), 0);

    int32_t fallback = -1;
    std::map<std::string, uint32_t> borrowed;
    const std::map<std::string, uint32_t> shader_of =
        ResolveShaderMap(plan, effects, drawn, mod_name, car, fallback, mapping.slot, &borrowed);

    std::vector<bool> claimed(effects.size(), false);
    size_t filled = 0;
    for (uint32_t shader = 0; shader < effects.size(); ++shader) {
        if (drawn[shader] == 0) continue;
        const Mesh part = ExtractShader(source, shader_of, fallback, shader);
        if (part.vertices.empty() || part.indices.size() < 3) continue;
        RestoreModelGeometry(resource, pristine, model, static_cast<int32_t>(shader));

        MeshOffset offset;
        offset.pre_fitted = true;
        offset.uniform_shade = true;
        offset.fixed_shade = PaintShade(plan, effects[shader]);
        offset.submeshes = true;
        offset.decimate = true;
        offset.allow_untextured = true;
        offset.keep_unused = false;
        offset.only_shader = static_cast<int32_t>(shader);
        offset.force_shader = static_cast<int32_t>(shader);
        offset.only_model = model;
        offset.block_align = VirtualBlockSize(resource);
        offset.grow_buffers = true;
        offset.grow_slack = 4096;

        RewriteStats stats;
        std::string error;
        if (!RewriteDrawableGeometry(resource, part, 0, offset, error, &stats)) {
            SilenceShaderGeometry(resource, static_cast<int32_t>(shader), model);
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{} body_lod_{} {} {}: {}", mod_name, car, lod,
                               mapping.slot, CarEffectName(effects[shader]), error);
            continue;
        }
        claimed[shader] = true;
        ++filled;
        if (lod == 0) {
            LARECOMP_APP_INFO("[mods]   {} {} <- {} of {} tris in {} submesh(es){}", mapping.slot,
                              CarEffectName(effects[shader]), stats.triangles,
                              part.indices.size() / 3, stats.submeshes,
                              stats.decimated ? ", decimated" : "");
        }
    }

    // Shaders the model does not draw, each into a spare submesh of it.
    std::set<uint32_t> borrowed_shaders;
    for (const auto& entry : borrowed) borrowed_shaders.insert(entry.second);
    for (const uint32_t wanted : borrowed_shaders) {
        std::map<std::string, uint32_t> only_these;
        for (const auto& entry : borrowed) {
            if (entry.second == wanted) only_these[entry.first] = wanted;
        }
        const Mesh part = ExtractShader(source, only_these, -1, wanted);
        if (part.vertices.empty() || part.indices.size() < 3) continue;
        const uint32_t wanted_semantics =
            wanted < whole_semantics.size() && whole_semantics[wanted] ? whole_semantics[wanted]
                                                                       : CarVertexSemantics();
        std::string error;
        const int32_t host = WriteIntoHost(resource, part, wanted, "", effects, drawn, claimed,
                                           error, 0, model, &pristine, &semantics,
                                           wanted_semantics);
        if (host < 0) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{} body_lod_{} {} {}: {}", mod_name, car, lod,
                               mapping.slot, CarEffectName(effects[wanted]), error);
            continue;
        }
        ++filled;
        if (lod == 0) {
            LARECOMP_APP_INFO("[mods]   {} {} <- {} tris, borrowing the {} submesh", mapping.slot,
                              CarEffectName(effects[wanted]), part.indices.size() / 3,
                              CarEffectName(effects[static_cast<size_t>(host)]));
        }
    }

    // The game's plate, which goes wherever the model goes.
    if (const auto license = plan.licenses.find(mapping.slot); license != plan.licenses.end()) {
        Mesh quad = LicenseQuad(license->second);
        PlaceInBoneFrame(quad, frame->second);
        std::string error;
        if (WriteLicensePlate(resource, quad, effects, drawn, claimed, error, model, &pristine,
                              &semantics)) {
            ++filled;
            if (lod == 0) {
                LARECOMP_APP_INFO("[mods]   {} LicensePlate <- the game's plate", mapping.slot);
            }
        } else {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{} body_lod_{} {} licence plate: {}", mod_name,
                               car, lod, mapping.slot, error);
        }
    }
    return filled;
}

// ---------------------------------------------------------------------------
// TEMPORARY diagnostic (25/09): which part a car is waiting for.
//
// The game draws none of a car -- body, parts, wheels -- while it is waiting to
// reattach its parts: sub_8235FB78 skips the whole draw while car+6467 is set,
// and only sub_8235CBD0 clears it, once sub_823537C8 says every selected part
// is resident. So one part that never finishes loading is a car that vanishes
// the moment it is picked in the garage and comes back when another is (the
// S15's front bumper 1, twice). sub_823537C8, read off the IDB:
//
//   data = *(*(car+20)+80), config = *(*(car+20)+132), table = *(data+32)
//   for slot < (data+41 ? 55 : 44):  state = config[2144+slot], v = 10*slot+state
//     exists  table[3v + (data+40 == 0)]                      (sub_82360E68)
//     ready   sub_82371A38(table, slot, state, data+40 == 0) -- lod clamped
//             to 1..3 unless table+6652; object table[3v+lod] != 0,
//             refcount table[3314+v] > 0, state table[1664+3v+lod] == 3,
//             object[2] & 0x30000000 == 0x30000000              (sub_82371678)
//
// Every second, for the player's car (dword_8288DCF8), this repeats that walk
// and logs every part that exists and is not ready, with the whole state of its
// stream, whenever the list changes. Read-only.
uint32_t ProbeU32(const uint8_t* base, uint32_t address) {
    const uint8_t* p = base + address;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

uint8_t ProbeU8(const uint8_t* base, uint32_t address) { return base[address]; }

// The player car sat at 0xBF5120F0 (seen 25/09), in the 0xA0000000+ heap.
bool ProbeAddress(uint32_t address) { return address >= 0x40000000u && address < 0xFFF00000u; }

void PartProbeLoop() {
    std::string last;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!larecomp::settings::model_mods_part_probe.Get()) continue;
        const auto* memory = larecomp::guest::AddressSpace();
        if (!memory) continue;
        const rex::kernel::MemoryView view(*memory);
        const uint8_t* base = view.GetVirtualMembase();
        if (!base) continue;

        // CHECK: boot with the parts probe enabled and verify its first in-game report.
        const auto player_car = view.TryLoad<uint32_t>(0x8288DCF8u);
        if (!player_car) continue;
        const uint32_t car = *player_car;
        if (!ProbeAddress(car)) {
            const std::string report = std::format("no player car (0x{:08X})", car);
            if (report != last) {
                last = report;
                LARECOMP_APP_INFO("[mods-probe] {}", report);
            }
            continue;
        }
        const uint32_t owner = ProbeU32(base, car + 20);
        if (!ProbeAddress(owner)) continue;
        const uint32_t data = ProbeU32(base, owner + 80);
        const uint32_t config = ProbeU32(base, owner + 132);
        if (!ProbeAddress(data) || !ProbeAddress(config)) continue;
        const uint32_t table = ProbeU32(base, data + 32);
        if (!ProbeAddress(table)) continue;

        const uint8_t pending = ProbeU8(base, car + 6467);
        const uint8_t all_ready = ProbeU8(base, car + 6487);
        const uint32_t blocked = ProbeU32(base, car + 6472);
        const bool detail = ProbeU8(base, data + 40) != 0;
        const uint32_t slots = ProbeU8(base, data + 41) ? 55u : 44u;
        const uint32_t exists_lod = detail ? 0u : 1u;
        uint32_t lod = exists_lod;
        const bool any_lod = ProbeU8(base, table + 6652) != 0;
        if (!any_lod) lod = std::clamp<uint32_t>(lod, 1u, 3u);

        std::string waiting;
        for (uint32_t slot = 0; slot < slots; ++slot) {
            const uint32_t state = ProbeU8(base, config + 2144 + slot);
            const uint32_t v = 10 * slot + state;
            if (ProbeU32(base, table + 4 * (3 * v + exists_lod)) == 0) continue;
            const uint32_t object = ProbeU32(base, table + 4 * (3 * v + lod));
            const int32_t refs = static_cast<int32_t>(ProbeU32(base, table + 4 * (3314 + v)));
            const uint32_t stream = ProbeU32(base, table + 4 * (1664 + 3 * v + lod));
            uint32_t resource = 0, handle = 0, flags = 0;
            if (ProbeAddress(object)) {
                resource = ProbeU32(base, object);
                handle = ProbeU32(base, object + 4);
                flags = ProbeU32(base, object + 8);
            }
            const bool ready = object != 0 && refs > 0 && stream == 3 &&
                               (flags & 0x30000000u) == 0x30000000u;
            if (ready) continue;
            waiting += std::format(
                "\n  {}{} lod {}: object 0x{:08X} resource 0x{:08X} handle 0x{:08X} "
                "flags 0x{:08X} (resident bits {}) state {} refs {}",
                slot < std::size(kCarSlots) ? kCarSlots[slot] : "?", state, lod, object, resource,
                handle, flags, (flags >> 28) & 3u, stream, refs);
        }
        // pgStreamable's "Unable to allocate %dK memory for streaming operation"
        // (sub_821E2820) prints to nothing and sets this byte on the streaming
        // manager (dword_8286CE50 + 6212) -- the one sign a part waits because
        // the heap had no room for it.
        const uint32_t streamer = view.TryLoad<uint32_t>(0x8286CE50u).value_or(0);
        const int alloc_failed = ProbeAddress(streamer) ? std::atomic_ref<uint8_t>(const_cast<uint8_t&>(base[streamer + 6212])).load() : -1;
        const std::string report =
            std::format("car 0x{:08X} reattach pending {} all-ready {} blocked 0x{:08X} "
                        "detail {} lod {}{} front bumper {} streamer alloc-failed {} -- {}",
                        car, pending, all_ready, blocked, detail ? 1 : 0, lod,
                        any_lod ? " (any lod)" : "", ProbeU8(base, config + 2144 + 6),
                        alloc_failed,
                        waiting.empty() ? "every selected part resident" : "waiting on:" + waiting);
        if (report == last) continue;
        last = report;
        LARECOMP_APP_INFO("[mods-probe] {}", report);
    }
}

void StartPartProbe() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread(PartProbeLoop).detach();
        LARECOMP_APP_INFO("[mods-probe] started (thread up)");
    });
}

// Builds one car the game does not ship, from a donor that it does.
size_t BuildDonorCar(const VehicleMod& vehicle, const VehiclePlan& plan, Mesh mesh,
                     const Rpf3Reader& archive, Rpf3Writer& writer) {
    StartPartProbe();
    const std::string& car = vehicle.car;
    const std::string& donor = plan.donor;
    const std::string donor_dir = "resources/vehicle/" + donor;
    const std::string car_dir = "resources/vehicle/" + car;
    std::string error;

    if (car.size() > donor.size()) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: the name is longer than the donor's ({}), and "
                           "the donor's tune states its own name in strings that are rewritten "
                           "where they sit -- pick a name of at most {} characters",
                           vehicle.mod_name, car, donor, donor.size());
        return 0;
    }

    // A file the mod ships under files/ at a path this car would build is the
    // mod's own answer for that file, and it wins. Raw files go into the writer
    // before any car is built, so it already holds them; building the same path
    // again would put it in the archive twice, and Rpf3Writer::Write refuses
    // the whole archive over one repeated path -- every mod gone, not just this
    // car. A built LOD is skipped outright; a donor file the car rewrites (its
    // tune, packs and manifest) is rewritten from the mod's copy instead of the
    // donor's, further down.
    auto shipped_by_files = [&](const std::string& name) {
        std::vector<uint8_t> shipped;
        if (!writer.Read(car_dir + "/" + name, shipped)) return false;
        LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} comes from the mod's files/, not built",
                          vehicle.mod_name, car, name);
        return true;
    };

    // What the donor draws with, one effect per shader index. Its material pack
    // is the only place a vehicle says this: the drawable's own shader group is
    // a class with no names in it at all.
    Rsc5Resource pack;
    if (!ExtractTemplate(archive, donor_dir + "/" + donor + ".xtl", pack, error)) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: donor {}: {}", vehicle.mod_name, car, donor,
                           error);
        return 0;
    }
    std::vector<uint32_t> effects;
    if (!ReadPackEffects(pack, effects) || effects.empty()) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: cannot read the donor's material pack",
                           vehicle.mod_name, car);
        return 0;
    }
    {
        std::string list;
        for (size_t i = 0; i < effects.size(); ++i) {
            list += (i ? ", " : "") + std::to_string(i) + "=" + CarEffectName(effects[i]);
        }
        LARECOMP_APP_INFO("[mods] {}/vehicles/{}: donor {} draws with {}", vehicle.mod_name, car,
                          donor, list);
    }

    // Which of those shaders the BODY renders with. Read off body_lod_0 rather
    // than off the pack, because the two disagree and it is the drawable that
    // decides: a shader index the pack states and the drawable never names has
    // no geometry to write into, and a pass aimed at one is dropped in silence.
    std::vector<uint32_t> drawn;
    {
        Rsc5Resource body;
        std::string body_error;
        if (ExtractTemplate(archive, donor_dir + "/body_lod_0.xrsc", body, body_error)) {
            ShaderVertexStrides(body, drawn);
        }
        if (drawn.empty()) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: cannot read what donor {} draws with; "
                               "shader names will be matched against its pack instead, which "
                               "can land a pass on a shader that has no geometry",
                               vehicle.mod_name, car, donor);
        } else {
            std::string list;
            size_t count = 0;
            for (size_t i = 0; i < drawn.size(); ++i) {
                if (!drawn[i]) continue;
                list += (count++ ? ", " : "") + std::to_string(i) + "=" +
                        CarEffectName(i < effects.size() ? effects[i] : 0);
            }
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: body_lod_0 renders {} of them: {}",
                              vehicle.mod_name, car, count, list);
        }
    }

    int32_t fallback = -1;
    const std::map<std::string, uint32_t> shader_of =
        ResolveShaderMap(plan, effects, drawn, vehicle.mod_name, car, fallback);

    if (plan.placed) {
        PlaceCar(mesh, plan);   // once, on the whole model: see the caller
        float min[3], max[3];
        mesh.Bounds(min, max);
        LARECOMP_APP_INFO("[mods] {}/vehicles/{}: placed at scale {:.4f}, box ({:.2f} {:.2f} "
                          "{:.2f}) to ({:.2f} {:.2f} {:.2f})", vehicle.mod_name, car, plan.scale,
                          min[0], min[1], min[2], max[0], max[1], max[2]);
    }

    // Which of the donor's shaders can be given a picture at all.
    //
    // The effect decides it, and the data cannot argue: CarPaintCustomizable,
    // CarGlass, BlackMatte and Chrome declare no texture parameter, so there is
    // nowhere to put one and nothing would sample it if there were. That also
    // makes them the shaders whose UVs must be left alone -- paint reads its
    // own set to place vinyls, and folding it into an atlas cell would move
    // every decal on the car.
    //
    // What is left is the donor's textured shaders, and how many of them there
    // are is the whole ceiling on a replacement's artwork. The police Caprice
    // has three: BumpSpecAlpha, CarLight and LicensePlate. A modifiable car has
    // fifteen or more, with real InteriorTrim slots for the cabin.
    std::vector<PackMaterial> pack_materials;
    // A car extended in place keeps every picture it has: its packs are shared by
    // the parts it already draws, and an atlas written for a new part would
    // replace the texture under the old ones.
    const bool want_car_textures =
        larecomp::settings::model_mods_car_textures.Get() && !plan.verbatim && !plan.extend &&
        !mesh.images.empty() && ReadPackMaterials(pack, pack_materials);
    // CarLight still gets an atlas, but not as a colour map -- it has none. The
    // texture PackMaterialDiffuse picks for it is the lens NORMAL map (+16,
    // purple facets; the Impala's other CarLight binds swatch_flatnormal there)
    // and its companion is the glow mask (+20, _light_i, grey, R = G).
    // ReplacePackMaterialDiffuse turns the photos into relief and glow for those
    // two; the colour comes from the lamp index (MeshOffset::nearest_band).
    if (want_car_textures) {
        std::string list;
        size_t writable = 0;
        for (size_t i = 0; i < pack_materials.size(); ++i) {
            if (!pack_materials[i].writable) continue;
            ++writable;
            list += (list.empty() ? "" : ", ") + std::to_string(i) + "=" +
                    pack_materials[i].diffuse_name + " " +
                    std::to_string(pack_materials[i].width) + "x" +
                    std::to_string(pack_materials[i].height);
        }
        LARECOMP_APP_INFO("[mods] {}/vehicles/{}: donor {} offers {} writable texture slot(s): {}",
                          vehicle.mod_name, car, donor, writable,
                          list.empty() ? "none" : list);
    }

    // One atlas for every lamp, shared by every drawable that draws CarLight.
    //
    // The pack holds one picture per shader for the whole car, and
    // BuildMeshAtlas crops each cell to the UV range the drawable it is given
    // uses. Lamps split across headlight0 and taillight0 -- which is where the
    // light halo comes from: with those slots silenced the car drew no glow
    // at all -- crop the same photographs differently, and the second slot
    // would read the first one's layout. So the lamps are atlased once, as a
    // union, before any drawable is cut, and every CarLight pass takes this.
    Image lamp_atlas;
    bool lamp_atlas_ready = false;
    if (want_car_textures) {
        std::vector<std::string> lamp_materials;
        for (const ShaderRule& rule : plan.shaders) {
            if (rule.material != "*" && rule.effect.rfind("CarLight", 0) == 0)
                lamp_materials.push_back(rule.material);
        }
        Mesh lamps;
        lamps.images = mesh.images;
        std::vector<uint32_t> source;
        for (const MeshPart& part : mesh.parts) {
            if (std::find(lamp_materials.begin(), lamp_materials.end(), part.material) ==
                lamp_materials.end()) {
                continue;
            }
            MeshPart copy = part;
            copy.first_vertex = static_cast<uint32_t>(lamps.vertices.size());
            for (uint32_t i = 0; i < part.vertex_count; ++i) {
                lamps.vertices.push_back(mesh.vertices[part.first_vertex + i]);
                source.push_back(part.first_vertex + i);
            }
            lamps.parts.push_back(copy);
        }
        uint32_t cells = 0;
        std::string lamp_error;
        if (!lamps.vertices.empty() &&
            BuildMeshAtlas(lamps, kAtlasCell, lamp_atlas, lamp_error, &cells)) {
            for (size_t i = 0; i < source.size(); ++i) {
                mesh.vertices[source[i]].u = lamps.vertices[i].u;
                mesh.vertices[source[i]].v = lamps.vertices[i].v;
            }
            lamp_atlas_ready = true;
            if (!lamp_error.empty()) {
                LARECOMP_APP_WARN("[mods] {}/vehicles/{}: lamps: {}", vehicle.mod_name, car, lamp_error);
            }
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: lamps share one {}x{} atlas of {} image(s) "
                              "across every CarLight drawable", vehicle.mod_name, car,
                              lamp_atlas.width, lamp_atlas.height, cells);
        } else if (!lamps.vertices.empty()) {
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: lamps share no atlas: {}", vehicle.mod_name, car, lamp_error);
        }
    }

    // The shell. Every group the `body` line names, which is the whole model
    // when it names none -- the shape a mod that ships one lump arrives in.
    const auto body_line = std::find_if(plan.slots.begin(), plan.slots.end(),
                                        [](const PartMapping& m) { return m.slot == "body"; });
    Mesh body_mesh = body_line != plan.slots.end() && !body_line->groups.empty()
                         ? ExtractGroups(mesh, body_line->groups)
                         : mesh;

    // Whatever a part slot claimed leaves the body. Without this the cabin is
    // built twice -- once in the body it was never removed from and once in the
    // slot it was routed to -- which both z-fights and spends the body's budget
    // on geometry that is already somewhere else, so the shell gets decimated
    // to pay for a copy of a cabin nobody can see.
    {
        std::vector<std::string> claimed;
        for (const PartMapping& mapping : plan.slots) {
            if (mapping.slot == "body") continue;   // widebody0 is an ordinary slot of a donor car
            claimed.insert(claimed.end(), mapping.groups.begin(), mapping.groups.end());
        }
        if (!claimed.empty()) {
            const size_t before = body_mesh.indices.size() / 3;
            body_mesh = ExcludeGroups(body_mesh, claimed);
            const size_t after = body_mesh.indices.size() / 3;
            if (after != before) {
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} of {} triangles moved out of the "
                                  "body into part slot(s)", vehicle.mod_name, car,
                                  before - after, before);
            }
        }
    }
    if (!plan.verbatim && !plan.extend &&
        (body_mesh.vertices.empty() || body_mesh.indices.size() < 3)) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: the 'body' line names no geometry in the model",
                           vehicle.mod_name, car);
        return 0;
    }

    // One atlas per shader, built while the body is, kept for the packs below.
    // The packs store one picture per shader for every LOD, so only the atlas
    // LOD 0 produced is kept -- the other two are built solely to carry the same
    // UV rewrite into their own copy of the mesh.
    std::map<uint32_t, Image> atlas_of;

    // Which of the donor's own files a slot line claims, so the clone below
    // knows not to copy over what was just built.
    std::vector<std::string> built;
    size_t written = 0;

    // The body, three LODs. The near two are grown to hold the mesh whole and
    // the far one is welded down into the buffers the donor already had, which
    // is both smaller and what that LOD is for.
    //
    // LOD 1 is not rebuilt at all by default: it is LOD 0 again, byte for byte.
    // See model_mods_car_lod1_copy.
    // Lamp indices from the donor's own lamp slots. See MeshOffset::extra_bands.
    std::vector<BandSample> lamp_samples;
    for (const std::string& slot : plan.lamp_from) {
        Rsc5Resource lamp;
        std::string lamp_error;
        if (!ExtractTemplate(archive, donor_dir + "/" + slot + "_lod_0.xrsc", lamp, lamp_error)) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: lamp_from {}: {}", vehicle.mod_name, car,
                               slot, lamp_error);
            continue;
        }
        size_t read = 0;
        for (uint32_t shader = 0; shader < effects.size(); ++shader) {
            if (std::string_view(CarEffectName(effects[shader])) != "CarLight") continue;
            read += ShaderBandSamples(lamp, static_cast<int32_t>(shader), lamp_samples);
        }
        LARECOMP_APP_INFO("[mods] {}/vehicles/{}: lamp_from {}: {} lamp vertices", vehicle.mod_name,
                          car, slot, read);
    }

    std::vector<uint8_t> body_lod0_file;
    uint32_t body_lod0_flag = 0, body_lod0_type = 0;
    // An extended car keeps its own body: its LODs are copied below as shipped.
    for (int lod = 0; lod < 3 && !plan.verbatim && !plan.extend; ++lod) {
        const std::string name = "body_lod_" + std::to_string(lod) + ".xrsc";
        if (shipped_by_files(name)) {
            built.push_back(name);
            continue;
        }
        Rsc5Resource resource;
        if (!ExtractTemplate(archive, donor_dir + "/" + name, resource, error)) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: donor {}/{}: {}", vehicle.mod_name, car,
                               donor, name, error);
            continue;
        }
        if (lod == 1 && !body_lod0_file.empty() && larecomp::settings::model_mods_car_lod1_copy.Get()) {
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: body_lod_1 is a copy of body_lod_0 "
                              "({} bytes)", vehicle.mod_name, car, body_lod0_file.size());
            writer.Add(car_dir + "/" + name, body_lod0_file, body_lod0_flag, body_lod0_type);
            built.push_back(name);
            ++written;
            continue;
        }

        // Coarsen the page class before a single buffer is placed.
        //
        // The blocks a resource is split into are 4096 << page_shift, and a
        // buffer has to fit inside one. The donor ships an 8192 page, so a block
        // is 131072 -- and the replacement's paint alone wants 622272 bytes of
        // vertices. A 65536 page makes the block a megabyte, which covers
        // everything measured. The cost is that the segment rounds up to whole
        // 64 KB pages; the alternative is geometry read across two allocations.
        if (lod <= 1) {
            std::string shift_error;
            if (!SetVirtualPageShift(resource, kCarPageShift, shift_error)) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: body_lod_{}: {}", vehicle.mod_name,
                                   car, lod, shift_error);
            }
        }
        // The template before any pass touches it, for the `body_m<N>` panels
        // written at the end. See WriteBodyModel.
        const bool has_body_models =
            std::any_of(plan.slots.begin(), plan.slots.end(),
                        [](const PartMapping& m) { return BodyModelSlot(m.slot) >= 0; });
        const Rsc5Resource pristine = has_body_models ? resource : Rsc5Resource{};

        const uint32_t shipped_size = resource.virtual_size;
        size_t filled = 0;
        std::vector<bool> claimed(effects.size(), false);

        // How the room a body may grow into is divided between the shaders.
        //
        // The passes run in order and the segment only ever grows, so a ceiling
        // applied flat would be first-come-first-served: paint asks for a
        // megabyte, takes everything, and the glass behind it gets the fifteen
        // hundred vertices the donor shipped. Each pass is given a cumulative
        // ceiling instead -- the base plus its share of the room, weighted by
        // how many triangles it actually brought -- so every shader comes out
        // reduced by roughly the same fraction and the car stays in proportion.
        size_t all_triangles = 0;
        std::vector<size_t> triangles(effects.size(), 0);
        for (uint32_t shader = 0; shader < effects.size(); ++shader) {
            const Mesh part = ExtractShader(body_mesh, shader_of, fallback, shader);
            triangles[shader] = part.indices.size() / 3;
            all_triangles += triangles[shader];
        }
        // Weighted by triangles, but with a floor under every shader that has
        // any. Strict proportion is fair by volume and wrong by eye: the glass
        // on this car is one percent of its triangles, so a strict share left
        // the windscreen with a hundred triangles while the cabin blocker,
        // which nobody looks at, kept sixteen thousand. A shader that brought
        // anything gets at least a thirty-second of the room.
        const size_t floor_weight = all_triangles / 32;
        size_t all_weight = 0;
        std::vector<size_t> weight(effects.size(), 0);
        for (uint32_t shader = 0; shader < effects.size(); ++shader) {
            if (triangles[shader] == 0) continue;
            const auto tuned = plan.effect_weight.find(CarEffectName(effects[shader]));
            const float scale = tuned != plan.effect_weight.end() ? tuned->second : 1.0f;
            weight[shader] =
                static_cast<size_t>((double(triangles[shader]) + double(floor_weight)) *
                                    double(scale > 0.0f ? scale : 0.01f));
            if (weight[shader] == 0) weight[shader] = 1;
            all_weight += weight[shader];
        }
        // The budget is per LOD, and LOD 1 was being handed the same as LOD 0 --
        // the whole mesh twice. The donor ships both at one size because its own
        // mesh is small enough not to care; a mod's is not. A quarter is still
        // four times the donor's entire body, and nothing that far away shows
        // the difference.
        //
        // LOD 2 keeps the buffers it already had, and it has to.
        //
        // It looks wrong on paper: the police Caprice's body_lod_2 is ONE model
        // of three submeshes, 92 vertices and 52 triangles in total, 44 of them
        // on the paint, so a 31,844-triangle shell welded into it comes out as
        // 28 triangles with a median edge of a metre. Letting it grow at an
        // eighth of the budget fixed that on its own terms -- 6431 triangles,
        // 10 cm edges, 448 KB -- and broke the game: the car came back as slabs
        // and the city with it.
        //
        // The pair that says so is body_lod_2 and nothing else. Run 993 drew
        // this car whole at a four-megabyte budget with LOD 2 at its shipped
        // 53,248 bytes; run 997, same budget, same 3,555,328-byte LOD 0 and
        // 1,114,112-byte LOD 1, with LOD 2 grown to 458,752, was in pieces.
        // Whatever the far LOD of a vehicle is allowed to be, it is not that.
        const uint32_t full = larecomp::settings::model_mods_car_budget.Get();
        const uint32_t budget = lod == 0 ? full : full / 4;
        const uint32_t room = budget > shipped_size ? budget - shipped_size : 0;
        // What each shader is actually being given, in the unit the ceiling is
        // in. The weight is per triangle and the room is bytes, so a share only
        // means something once the stride is beside it -- 12 bytes a vertex on
        // BlackMatte against 28 on everything else, measured, which is nearly a
        // factor of two in what the same triangle count costs.
        //
        // The order matters as much as the share, and that is the part with no
        // sign of itself in the game: a ceiling is cumulative, so the FIRST pass
        // is handed its own slice and nothing more, while the last may use
        // whatever every pass before it left. Moving a material from a late
        // shader to an early one cuts its allowance even at the same weight.
        // Both numbers are printed here so the next car mod can be read off the
        // log instead of off the screen.
        if (lod == 0) {
            std::vector<uint32_t> stride_of;
            ShaderVertexStrides(resource, stride_of);
            size_t running = 0;
            for (uint32_t shader = 0; shader < effects.size(); ++shader) {
                if (triangles[shader] == 0) continue;
                running += weight[shader];
                const uint32_t ceiling =
                    all_weight == 0 ? 0
                                    : shipped_size + static_cast<uint32_t>(
                                                         uint64_t(room) * running / all_weight);
                LARECOMP_APP_INFO("[mods]   budget {} : {} tris, stride {}, {:.1f}% of the room, "
                                  "ceiling {} bytes", CarEffectName(effects[shader]),
                                  triangles[shader],
                                  shader < stride_of.size() ? stride_of[shader] : 0,
                                  all_weight == 0 ? 0.0
                                                  : 100.0 * double(weight[shader]) /
                                                        double(all_weight),
                                  ceiling);
            }
        }
        size_t dealt = 0;
        for (uint32_t shader = 0; shader < effects.size(); ++shader) {
            Mesh part = ExtractShader(body_mesh, shader_of, fallback, shader);
            if (part.vertices.empty() || part.indices.size() < 3) continue;

            // The mod's own picture for this shader, and the UVs that reach it.
            //
            // Everything one MCLA car shader draws samples one image, and a mod
            // arrives with one image per material -- leather, wood, dial, badge,
            // lamp. Packing the ones that landed on this shader into a grid and
            // sending each part's UVs to its own cell is what lets a single
            // texture slot carry all of them, and it is the same answer the
            // character and wheel paths already give.
            //
            // Only for a shader that samples anything: see the note on
            // pack_materials for why a paint or glass shader must keep the UVs
            // it came with.
            const bool shared_lamp =
                lamp_atlas_ready && std::string_view(CarEffectName(effects[shader])) == "CarLight";
            if (shared_lamp) {
                if (lod == 0 && !atlas_of.count(shader) && shader < pack_materials.size() &&
                    pack_materials[shader].writable) {
                    atlas_of[shader] = lamp_atlas;
                }
            } else if (want_car_textures && shader < pack_materials.size() &&
                pack_materials[shader].writable) {
                Image shader_atlas;
                uint32_t cells = 0;
                std::string atlas_error;
                if (BuildMeshAtlas(part, kAtlasCell, shader_atlas, atlas_error, &cells, plan.atlas_cell)) {
                    if (lod == 0) {
                        if (!atlas_error.empty()) {
                            LARECOMP_APP_WARN("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car,
                                              CarEffectName(effects[shader]), atlas_error);
                        }
                        LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} -> {}: {} image(s) in a "
                                          "{}x{} atlas", vehicle.mod_name, car,
                                          CarEffectName(effects[shader]),
                                          pack_materials[shader].diffuse_name, cells,
                                          shader_atlas.width, shader_atlas.height);
                        atlas_of[shader] = std::move(shader_atlas);
                    }
                } else if (lod == 0) {
                    // Not an error: a shader may legitimately have drawn only
                    // materials the mod gave no picture to. The donor's own
                    // texture then stays, which is the old behaviour.
                    LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} keeps the donor's {}: {}",
                                      vehicle.mod_name, car, CarEffectName(effects[shader]),
                                      pack_materials[shader].diffuse_name, atlas_error);
                }
            }

            MeshOffset offset;
            offset.pre_fitted = true;
            // Flood the band, do not carry it over. Tried the other way and it
            // is worse in game: holes through the doors, a grey shell, panels
            // lit as if they were something else.
            //
            // The reason is the one already written on the wheel path -- the
            // second UV set selects which material band a vertex belongs to,
            // and scattering bands by proximity across a shape that does not
            // share them lights it in patches. A car body fitted into the
            // donor's box looked like the exception, because the donor is a
            // saloon of the same size; it is not. Panel boundaries do not line
            // up, so "the nearest shipped vertex" crosses from a door to a
            // window often enough to break the surface.
            //
            // So the colour blocks -- red roof, red glass -- are NOT this. They
            // survive with either setting.
            offset.uniform_shade = true;
            offset.fixed_shade = PaintShade(plan, effects[shader]);
            offset.submeshes = true;
            offset.decimate = true;
            offset.allow_untextured = true;
            // The pass owns one shader, and with only_shader set the candidate
            // list holds that shader's slots and nothing else -- so the slots it
            // does not fill are the donor's leftovers within that shader, and
            // clearing them cannot touch a slot another pass is about to use.
            // That is where the police light bar and siren were surviving on the
            // roof of the replacement: silencing a whole unclaimed shader was
            // never enough, because CarLight was claimed and only partly filled.
            offset.keep_unused = false;
            // A lamp's texcoord1 says which lamp it is: take it from the nearest
            // donor lamp. Its UVs stay the mod's, pointing into the relief and
            // glow built from the mod's own photos. See MeshOffset::nearest_band.
            offset.nearest_band =
                std::string_view(CarEffectName(effects[shader])) == "CarLight";
            if (offset.nearest_band) {
                offset.extra_bands = lamp_samples;
                offset.lamp_boxes = plan.lamp_boxes;
            }
            // Glass: the pane number, by the donor pane nearest each piece --
            // what lets the window film reach a replacement's rear and quarter
            // windows. See MeshOffset::band_by_piece.
            if (std::string_view(CarEffectName(effects[shader])) == "CarGlass" &&
                larecomp::settings::model_mods_glass_band.Get()) {
                offset.nearest_band = true;
                offset.band_by_piece = true;
            }
            offset.uniform_uv =
                std::find(plan.flat_uv.begin(), plan.flat_uv.end(),
                          CarEffectName(effects[shader])) != plan.flat_uv.end();
            offset.only_shader = static_cast<int32_t>(shader);
            offset.force_shader = static_cast<int32_t>(shader);
            // The model arrives in car space, so it only goes into models that
            // are in car space too. See MeshOffset::car_space_only.
            offset.car_space_only = larecomp::settings::model_mods_car_space_only.Get();
            offset.block_align = VirtualBlockSize(resource);
            // LOD 0 and 1 hold the mesh whole; the donor ships them as the same
            // file, so that is what it meant by them. LOD 2 is welded down into
            // the buffers it already had -- see the note above the budget for
            // what happens when it is not.
            offset.grow_buffers = lod <= 1;
            dealt += weight[shader];
            offset.grow_ceiling =
                budget == 0 || all_weight == 0
                    ? 0
                    : shipped_size + static_cast<uint32_t>(uint64_t(room) * dealt / all_weight);
            // A pass is not the last one, and only the last buffer in the
            // segment needs to stop short of its end -- so the slack that
            // matters is added once, after every shader has had its turn,
            // rather than seven times over in the middle of the resource where
            // it is nothing but dead space.
            offset.grow_slack = 4096;

            RewriteStats stats;
            std::string shader_error;
            if (!RewriteDrawableGeometry(resource, part, 0, offset, shader_error, &stats)) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{} body_lod_{} {}: {}", vehicle.mod_name,
                                   car, lod, CarEffectName(effects[shader]), shader_error);
                continue;
            }
            claimed[shader] = true;
            ++filled;
            if (lod == 0) {
                LARECOMP_APP_INFO("[mods]   {} <- {} of {} tris in {} submesh(es){}{}{}",
                                  CarEffectName(effects[shader]), stats.triangles,
                                  part.indices.size() / 3, stats.submeshes,
                                  stats.decimated ? ", decimated" : "",
                                  stats.local_silenced
                                      ? std::format(", {} bone-local submesh(es) silenced",
                                                    stats.local_silenced)
                                      : std::string(),
                                  stats.band_summary.empty()
                                      ? std::string()
                                      : " -- panes by nearest donor glass: " + stats.band_summary);
            }
        }

        // The game's own licence plate, where the mod asked for one on the body.
        // See VehiclePlan::licenses. LOD 2 has no Underbody to draw it in, and is
        // too far away to read a plate on anyway.
        if (const auto license = plan.licenses.find("body");
            license != plan.licenses.end() && lod <= 1) {
            std::string plate_error;
            if (WriteLicensePlate(resource, LicenseQuad(license->second), effects, drawn, claimed,
                                  plate_error)) {
                ++filled;
                if (lod == 0) {
                    LARECOMP_APP_INFO("[mods]   LicensePlate <- the game's plate, drawn in the "
                                      "Underbody submesh");
                }
            } else {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: body_lod_{} licence plate: {}",
                                   vehicle.mod_name, car, lod, plate_error);
            }
        }

        // A shader the mod brought no material for would otherwise keep drawing
        // the donor's own geometry through the replacement -- a police light bar
        // standing on a BMW.
        for (uint32_t shader = 0; shader < effects.size(); ++shader) {
            if (claimed[shader]) continue;
            // Some of the donor's own geometry is worth keeping: its licence
            // plate is a four-vertex quad in the right place on any car of the
            // same shape, and no mod is going to bring one.
            const char* const name = CarEffectName(effects[shader]);
            if (std::find(plan.kept.begin(), plan.kept.end(), name) != plan.kept.end()) {
                const bool move = plan.plate[0] != 0.0f || plan.plate[1] != 0.0f ||
                                  plan.plate[2] != 0.0f;
                size_t moved = 0;
                if (move) {
                    moved = TranslateShaderGeometry(resource, static_cast<int32_t>(shader),
                                                    plan.plate[0], plan.plate[1], plan.plate[2]);
                }
                if (lod == 0) {
                    if (move) {
                        LARECOMP_APP_INFO("[mods]   {} kept, {} submesh(es) moved by "
                                          "({} {} {})", name, moved, plan.plate[0],
                                          plan.plate[1], plan.plate[2]);
                    } else {
                        LARECOMP_APP_INFO("[mods]   {} kept as the donor drew it", name);
                    }
                }
                continue;
            }
            const size_t gone = SilenceShaderGeometry(resource, static_cast<int32_t>(shader));
            if (gone && lod == 0) {
                LARECOMP_APP_INFO("[mods]   {} silenced ({} submesh(es) the mod has no material "
                                  "for)", name, gone);
            }
        }

        // Panels that are models of the body itself, after everything above has
        // silenced them. See WriteBodyModel. LOD 2 has no such model to fill.
        if (has_body_models && lod <= 1) {
            for (const PartMapping& local : plan.slots) {
                const int32_t model = BodyModelSlot(local.slot);
                if (model < 0 || local.groups.empty()) continue;
                filled += WriteBodyModel(resource, pristine, mesh, local, model, plan, effects,
                                         vehicle.mod_name, car, lod);
            }
        }
        if (filled == 0) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: body_lod_{} took no geometry at all",
                               vehicle.mod_name, car, lod);
            continue;
        }

        // Gauges: the clips that turn the needles, and the dial bones they
        // pose. Every LOD carries its own copy of the clips.
        for (const DialClip& dial : plan.dials) {
            std::string dial_error, dial_summary;
            if (RewriteDialClip(resource, dial, dial_error, &dial_summary)) {
                if (lod == 0) LARECOMP_APP_INFO("[mods]   dial {}", dial_summary);
            } else {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: body_lod_{} dial.{}: {}",
                                   vehicle.mod_name, car, lod, dial.clip, dial_error);
            }
        }

        // Bones moved to this car's own places (the steering wheel's column).
        for (const auto& [bone, pose] : plan.bone_poses) {
            const float translation[3] = {pose[0], pose[1], pose[2]};
            const float rotation[3] = {pose[3], pose[4], pose[5]};
            if (SetBonePoseByName(resource, bone, translation, rotation)) {
                if (lod == 0) {
                    LARECOMP_APP_INFO("[mods]   bone {} to ({} {} {}), rotation ({} {} {})", bone,
                                      pose[0], pose[1], pose[2], pose[3], pose[4], pose[5]);
                }
            } else {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: body_lod_{} bone.{}: the body has no "
                                   "bone of that name, or it is a bone at the origin whose matrix "
                                   "copies are not laid out where they are read (left as shipped)",
                                   vehicle.mod_name, car, lod, bone);
            }
        }

        // The end of a resource does not arrive intact, so whichever buffer
        // ended up last has to stop short of it. See PadResourceTail.
        uint32_t tail = 0;
        {
            std::string pad_error;
            if (!PadResourceTail(resource, kResourceTailSlack, pad_error, &tail) ||
                !RoundVirtualToBlock(resource, pad_error)) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: body_lod_{}: {}", vehicle.mod_name,
                                   car, lod, pad_error);
            }
        }

        std::vector<uint8_t> file;
        uint32_t flag = 0;
        if (!BuildRsc5File(resource, file, flag, error)) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: body_lod_{}: {}", vehicle.mod_name, car,
                               lod, error);
            continue;
        }
        LARECOMP_APP_INFO("[mods] {}/vehicles/{}: body_lod_{} is {} bytes ({} on disk), "
                          "{} free after the last buffer", vehicle.mod_name, car, lod,
                          resource.virtual_size, file.size(), tail);
        if (lod == 0) {
            body_lod0_file = file;
            body_lod0_flag = flag;
            body_lod0_type = resource.type;
        }
        writer.Add(car_dir + "/" + name, std::move(file), flag, resource.type);
        built.push_back(name);
        ++written;
    }

    // ---------------------------------------------------------------------
    // The parts a car sheds.
    //
    // Everything above writes the shell. A modifiable car is not only a shell:
    // the same folder holds bumper_f0_lod_N.xrsc, interior0, steer_whl0 and
    // forty more, each its own drawable, and those are the pieces MCLA can
    // knock off, open, or let the player swap. A donor that ships them is what
    // makes them reachable -- the police Caprice ships two, a modifiable car
    // ships sixty.
    //
    // They all index the SAME material pack as the body, which is what makes
    // this worth doing at all. Measured on the Impala: interior0_lod_0 draws
    // with shaders 3..22, and those include the cabin's real textures --
    // tmp_plasticbump_c, tmp_carpet_c, perf_leather_c, tmp_leather_c,
    // tmp_cloth_c, every one of them 256 square -- none of which appears
    // anywhere in the body. bumper_r0_lod_0 is where LicensePlate lives, so a
    // plate follows the bumper it is bolted to rather than having to be moved.
    //
    // No budget games here. A part is small -- the Impala's front bumper is
    // 1731 vertices against the body's three thousand-odd -- and the ceiling is
    // a plain multiple of what the donor shipped, so a replacement may be a good
    // deal heavier than the original and still nothing like a body.
    // The bone frame each part is written in: the parts.txt's frame. lines, and
    // on an extended car one for every other listed slot, read off the car's own
    // skeleton -- the bone the slot's file hangs from (its +0x34), its rest pose
    // composed down the parent chain -- so a part authored in the car's space
    // lands on any car without measuring a bone by hand. A slot hanging from the
    // root (cabin, seats, lamps on most cars) gets the identity: car space.
    std::map<std::string, VehiclePlan::SlotFrame> frames = plan.frames;
    if (plan.extend) {
        Rsc5Resource own_body;
        std::string body_error;
        if (!ExtractTemplate(archive, donor_dir + "/body_lod_0.xrsc", own_body, body_error)) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: cannot read the car's skeleton ({}); parts "
                               "without a frame. line are centred on their slot instead",
                               vehicle.mod_name, car, body_error);
        } else {
            for (const PartMapping& mapping : plan.slots) {
                if (mapping.groups.empty() || frames.count(mapping.slot) ||
                    mapping.slot == "body") {
                    continue;
                }
                Rsc5Resource first;
                std::string part_error;
                uint32_t bone = 0;
                VehiclePlan::SlotFrame frame;
                std::string bone_name;
                if (!ExtractTemplate(archive,
                                     donor_dir + "/" + TemplateSlot(plan, mapping.slot) + "_lod_0.xrsc",
                                     first, part_error) ||
                    !PartAttachBone(first, bone) ||
                    !BoneRestPose(own_body, bone, frame.t, frame.r, &bone_name)) {
                    continue;
                }
                frame.rigid = true;
                frames[mapping.slot] = frame;
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} hangs from bone {} ({}) at ({:.4f} {:.4f} "
                                  "{:.4f}), rotation ({:.4f} {:.4f} {:.4f})", vehicle.mod_name, car,
                                  mapping.slot, bone, bone_name, frame.t[0], frame.t[1], frame.t[2],
                                  frame.r[0], frame.r[1], frame.r[2]);
            }
        }
    }

    for (const PartMapping& mapping : plan.slots) {
        if (plan.verbatim || mapping.slot == "body" || mapping.groups.empty()) continue;
        // Written into the body above, not a file of the donor's.
        if (BodyModelSlot(mapping.slot) >= 0) {
            if (plan.extend) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} is a model of the body, which an "
                                   "extended car keeps as shipped -- left out",
                                   vehicle.mod_name, car, mapping.slot);
            }
            continue;
        }

        // A NODE another slot line names belongs to that slot, even when this
        // one asks for its material. interior0 takes MAT_1 and MAT_6 by
        // material, and the steering wheel is MAT_1 and MAT_6 too: without
        // this the wheel would be drawn twice, once turning in steer_whl0 and
        // once frozen in the cabin. Only node names count -- a material another
        // slot names is shared on purpose.
        std::vector<std::string> other_nodes;
        for (const PartMapping& other : plan.slots) {
            if (&other == &mapping) continue;
            // The body line names the node everything else is cut FROM. Counted
            // here it took the whole model away from interior0 (run 157: "slot
            // interior0 names no geometry").
            if (other.slot == "body") continue;
            for (const std::string& name : other.groups) {
                const bool is_node =
                    std::any_of(mesh.parts.begin(), mesh.parts.end(),
                                [&](const MeshPart& part) { return part.group == name; });
                if (is_node) other_nodes.push_back(name);
            }
        }
        Mesh source = ExtractGroups(
            other_nodes.empty() ? mesh : ExcludeGroups(mesh, other_nodes), mapping.groups);
        if (source.vertices.empty() || source.indices.size() < 3) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: slot {} names no geometry in the model",
                               vehicle.mod_name, car, mapping.slot);
            continue;
        }

        // A part is its own drawable and renders with its own handful of the
        // donor's shaders -- the impala's steer_whl0 is not going to draw with
        // CarPaintCustomizable -- so the set of shaders that have geometry is
        // read off THIS slot rather than off the body.
        std::vector<uint32_t> part_drawn;
        // A variant the donor lacks is moulded on the one `template.` names.
        const std::string mould = TemplateSlot(plan, mapping.slot);
        {
            Rsc5Resource first;
            std::string part_error;
            if (ExtractTemplate(archive, donor_dir + "/" + mould + "_lod_0.xrsc", first,
                                part_error)) {
                ShaderVertexStrides(first, part_drawn);
            }
        }

        int32_t part_fallback = -1;
        std::map<std::string, uint32_t> part_borrowed;
        const std::map<std::string, uint32_t> part_shader_of =
            ResolveShaderMap(plan, effects, part_drawn, vehicle.mod_name, car, part_fallback,
                             mapping.slot, &part_borrowed);

        size_t lods = 0;
        std::vector<uint8_t> lod0_file;
        uint32_t lod0_flag = 0, lod0_type = 0;
        for (int lod = 0; lod < 3; ++lod) {
            const std::string name = mapping.slot + "_lod_" + std::to_string(lod) + ".xrsc";
            if (shipped_by_files(name)) {
                built.push_back(name);
                ++lods;
                continue;
            }
            Rsc5Resource resource;
            // A part need not have every LOD -- the donor's own hood has no LOD
            // two -- so a missing template is the file simply not existing
            // rather than a failure.
            if (!ExtractTemplate(archive,
                                 donor_dir + "/" + mould + "_lod_" + std::to_string(lod) + ".xrsc",
                                 resource, error)) {
                continue;
            }

            // Same as the body: LOD 1 is LOD 0 again. For interior0 this is not
            // only quality -- the donor's interior0_lod_1 draws no paint, so the
            // 10,138 triangles of shell that live in this slot had nowhere to go.
            if (lod == 1 && !lod0_file.empty() && larecomp::settings::model_mods_car_lod1_copy.Get()) {
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} is a copy of LOD 0 ({} bytes)",
                                  vehicle.mod_name, car, name, lod0_file.size());
                writer.Add(car_dir + "/" + name, lod0_file, lod0_flag, lod0_type);
                built.push_back(name);
                ++written;
                ++lods;
                continue;
            }

            // A part does NOT live in the car's space, and this is where that
            // was got wrong first. Measured on the Impala: steer_whl0_lod_0 is a
            // disc on the ORIGIN (x -0.220..0.220, y -0.220..0.220,
            // z -0.078..0.025) and bumper_f0_lod_0 is centred there too --
            // every one of them is authored relative to the bone that places
            // it, not to the car. Only seats_f0 is in car space, because its
            // bone sits at the origin.
            //
            // So the piece cut out of the model, which IS in car space, has to
            // be moved onto the template's own box before it is written. The
            // scale is already applied -- PlaceCar ran over the whole model
            // before any of this -- so only the translation is wanted, which is
            // what a scale of one asks PlacePart for.
            //
            // Shipping it pre-fitted instead is what leaves a steering wheel a
            // metre from the driver's hands.
            float slot_min[3], slot_max[3];
            if (!ReadDrawableBounds(resource, slot_min, slot_max)) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} states no bounds to place on",
                                   vehicle.mod_name, car, name);
                continue;
            }
            // Two kinds of slot, told apart by where the donor's own part sits.
            //
            // A part authored in its OWN space is centred on its bone, so its
            // box straddles the origin on every axis -- measured on the impala,
            // steer_whl0 is x +-0.22, y +-0.22, z -0.078..0.025 and bumper_f0
            // is x +-0.939, y -0.218..0.277, z -0.388..0.333. Those are
            // re-centred onto the slot, which is what puts a steering wheel in
            // the driver's hands.
            //
            // A part authored in CAR space is not: interior0 is x +-0.971,
            // y 0.235..1.414, z -1.136..2.018, the same frame as body_lod_0,
            // and seats_f0 sits wholly on the driver's side. For those the
            // model is already where it belongs -- PlaceCar put it there, in
            // the donor's frame, measured off the axles -- and re-centring it
            // onto the donor's box slides the BMW's cabin to wherever the
            // Chevrolet's cabin happened to be centred, which on this pair is
            // above and behind the BMW's own body.
            //
            // A slot given a frame is in its bone's space by definition, whatever
            // its box says. The Impala's hood0 is x +-0.81, y -0.38..0.03,
            // z -1.41..0.00 -- it hangs forward off a hinge bone, so its box
            // touches zero instead of straddling it, and read as car space the
            // hood's whole shell was thrown away as bone-local.
            const auto frame = frames.find(mapping.slot);
            const bool own_space = frame != frames.end() ||
                                   (slot_min[0] < 0.0f && slot_max[0] > 0.0f &&
                                    slot_min[1] < 0.0f && slot_max[1] > 0.0f &&
                                    slot_min[2] < 0.0f && slot_max[2] > 0.0f);
            Mesh placed = source;
            if (const auto zones = plan.zones.find(mapping.slot); zones != plan.zones.end()) {
                for (const MeshPart& piece : placed.parts) {
                    const auto zone = zones->second.find(piece.material);
                    if (zone == zones->second.end()) continue;
                    const size_t end = std::min<size_t>(placed.vertices.size(),
                                                        size_t(piece.first_vertex) + piece.vertex_count);
                    for (size_t i = piece.first_vertex; i < end; ++i)
                        placed.vertices[i].zone = zone->second;
                }
            }
            if (plan.lights.count(mapping.slot)) {
                size_t lit = 0;
                for (MeshVertex& vertex : placed.vertices) {
                    if (vertex.lit < 0) continue;
                    vertex.lit = 1;
                    ++lit;
                }
                if (lod == 0) {
                    LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} wears its own light on {} of {} "
                                      "vertices", vehicle.mod_name, car, name, lit,
                                      placed.vertices.size());
                }
            }
            if (frame != frames.end()) {
                PlaceInBoneFrame(placed, frame->second);
                if (lod == 0) {
                    float pmin[3], pmax[3];
                    placed.Bounds(pmin, pmax);
                    LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} written in its bone's frame, box "
                                      "({:.3f} {:.3f} {:.3f}) to ({:.3f} {:.3f} {:.3f})",
                                      vehicle.mod_name, car, name, pmin[0], pmin[1], pmin[2],
                                      pmax[0], pmax[1], pmax[2]);
                }
            } else if (own_space) {
                PlacePart(placed, 0.0f, 1.0f, slot_min, slot_max);
            }
            if (lod == 0) {
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} is authored in {} space, box "
                                  "({:.2f} {:.2f} {:.2f}) to ({:.2f} {:.2f} {:.2f})",
                                  vehicle.mod_name, car, name, own_space ? "its own" : "car",
                                  slot_min[0], slot_min[1], slot_min[2], slot_max[0],
                                  slot_max[1], slot_max[2]);
            }

            // A page coarse enough that one block holds the part's biggest
            // buffer, and no coarser.
            //
            // A slot that takes a whole cabin holds buffers of hundreds of
            // kilobytes, and a block of 131072 cannot hold one -- which is why
            // this used to be kCarPageShift for every part. But the segment is
            // then rounded to whole blocks (RoundVirtualToBlock), so every part
            // came out a megabyte: a bumper of 270 KB, a taillight of 150. The
            // streamer allocates each block on its own, contiguous, from a heap
            // a stock car barely touches (its parts are 30-130 KB), and the
            // S15's selected parts alone asked for twenty megabytes. When the
            // next one found no free megabyte, pgStreamable failed to allocate
            // (sub_821E2820, "Unable to allocate %dK memory for streaming
            // operation", printed to nothing), the part sat in stream state 2
            // for good, and the game -- which draws none of a car until every
            // selected part is resident -- showed no car at all, and would not
            // leave the garage with it (log 224: taillight1 and bumper_f1).
            //
            // Never finer than the donor's own page, which its structures were
            // laid out to fit.
            {
                size_t biggest = 0;
                for (uint32_t shader = 0; shader < effects.size(); ++shader) {
                    const Mesh part = ExtractShader(placed, part_shader_of, part_fallback, shader);
                    // 40 bytes a vertex: the widest car layout seen is 32
                    // (position, normal, colour, two UV sets, tangent).
                    biggest = std::max({biggest, part.vertices.size() * 40, part.indices.size() * 2});
                }
                uint32_t shift = (resource.flag >> 11) & 0xFu;
                while (shift < kCarPageShift && (size_t(4096) << shift) < biggest + 8192) ++shift;
                std::string shift_error;
                if (!SetVirtualPageShift(resource, shift, shift_error)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car,
                                       name, shift_error);
                }
            }

            const uint32_t shipped_size = resource.virtual_size;
            // The room a part may grow into is what it was when every part sat
            // on the megabyte page (8 x a 128 KB template): the finer page only
            // stops the part being rounded up to that, it must not cut into
            // what the mesh may take.
            // The multiple of the shipped size is only a floor on how much a part
            // may bring: the donor's own hood is 48 KB, and a hood modelled at
            // 11,000 triangles is 300 KB -- six times that, and the shell of a
            // car modelled finely enough to want 3 MB is sixty. The ceiling used
            // to be that product alone (1 MB at the very least), the passes of a
            // part were handed what was left of it one after another, and the
            // last of them -- the paint -- came back decimated by half with room
            // on every other count. A part may now always grow to kPartRoom;
            // what stays out of reach is only the cost of a block that cannot be
            // placed, which is the page size's business and not this number's.
            constexpr uint32_t kPartRoom = 8u << 20;
            const uint32_t ceiling = std::max<uint32_t>(
                shipped_size * larecomp::settings::model_mods_part_growth.Get(), kPartRoom);
            size_t filled = 0;
            std::vector<bool> claimed(effects.size(), false);
            // The passes with more than one submesh holds, written after the others.
            struct HeavyPass {
                uint32_t shader;
                Mesh mesh;
                MeshOffset offset;
            };
            std::vector<HeavyPass> heavy;
            std::vector<uint32_t> spill_semantics;
            ShaderVertexSemantics(resource, spill_semantics);

            // One pass into its own submesh.
            const auto write_pass = [&](Rsc5Resource& into, std::vector<bool>& taken,
                                        const Mesh& part, const MeshOffset& offset,
                                        uint32_t shader) {
                RewriteStats stats;
                std::string shader_error;
                if (!RewriteDrawableGeometry(into, part, 0, offset, shader_error, &stats)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{} {} {}: {}", vehicle.mod_name, car,
                                       name, CarEffectName(effects[shader]), shader_error);
                    return false;
                }
                taken[shader] = true;
                if (lod == 0) {
                    LARECOMP_APP_INFO("[mods]   {} {} <- {} of {} tris in {} submesh(es){}{}",
                                      name, CarEffectName(effects[shader]), stats.triangles,
                                      part.indices.size() / 3, stats.submeshes,
                                      stats.decimated ? ", decimated" : "",
                                      stats.local_silenced
                                          ? std::format(", {} bone-local submesh(es) silenced",
                                                        stats.local_silenced)
                                          : std::string());
                }
                return true;
            };

            for (uint32_t shader = 0; shader < effects.size(); ++shader) {
                Mesh part = ExtractShader(placed, part_shader_of, part_fallback, shader);
                if (part.vertices.empty() || part.indices.size() < 3) continue;

                const bool shared_lamp = lamp_atlas_ready &&
                                         std::string_view(CarEffectName(effects[shader])) ==
                                             "CarLight";
                if (shared_lamp) {
                    if (lod == 0 && !atlas_of.count(shader) && shader < pack_materials.size() &&
                        pack_materials[shader].writable) {
                        atlas_of[shader] = lamp_atlas;
                    }
                } else if (want_car_textures && shader < pack_materials.size() &&
                    pack_materials[shader].writable) {
                    Image shader_atlas;
                    uint32_t cells = 0;
                    std::string atlas_error;
                    if (BuildMeshAtlas(part, kAtlasCell, shader_atlas, atlas_error, &cells, plan.atlas_cell) &&
                        lod == 0) {
                        // The pack holds one picture per shader for the whole
                        // car, so the first drawable to claim a shader is the
                        // one whose atlas it gets. With a shader mapped in only
                        // one drawable -- which is what the per-slot rules are
                        // for -- that never comes up; say so when it does,
                        // because the answer is a parts.txt change.
                        if (atlas_of.count(shader)) {
                            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} and an earlier drawable "
                                               "both draw with {}, which stores one picture -- "
                                               "give one of them a shader of its own",
                                               vehicle.mod_name, car, name,
                                               CarEffectName(effects[shader]));
                        } else {
                            if (!atlas_error.empty()) {
                                LARECOMP_APP_WARN("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car,
                                                  CarEffectName(effects[shader]), atlas_error);
                            }
                            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} -> {}: {} image(s) in a "
                                              "{}x{} atlas", vehicle.mod_name, car,
                                              CarEffectName(effects[shader]),
                                              pack_materials[shader].diffuse_name, cells,
                                              shader_atlas.width, shader_atlas.height);
                            atlas_of[shader] = std::move(shader_atlas);
                        }
                    }
                }

                MeshOffset offset;
                offset.pre_fitted = true;
                offset.uniform_shade = true;
                offset.fixed_shade = PaintShade(plan, effects[shader]);
                offset.submeshes = true;
                offset.decimate = true;
                offset.allow_untextured = true;
                offset.keep_unused = false;
                offset.only_shader = static_cast<int32_t>(shader);
                offset.force_shader = static_cast<int32_t>(shader);
                // Same lamp rule as the body (MeshOffset::nearest_band).
                offset.nearest_band =
                    std::string_view(CarEffectName(effects[shader])) == "CarLight";
                if (offset.nearest_band) {
                offset.extra_bands = lamp_samples;
                offset.lamp_boxes = plan.lamp_boxes;
            }
                // A car-space slot has car-space models that need the same guard
                // as the body; an own-space slot is ALL bone-local by definition,
                // and the part has already been moved into that frame.
                offset.car_space_only = !own_space && larecomp::settings::model_mods_car_space_only.Get();
                // A car-space slot is the cabin, and there the colour word is how
                // much of each interior light reaches a vertex -- read it off the
                // donor's cabin where this one sits. See MeshOffset::nearest_shade.
                // Paint given a shade of its own keeps it: the cabin's light is
                // not what an exterior panel routed through here should wear.
                offset.nearest_shade = !own_space && !offset.nearest_band &&
                                       offset.fixed_shade == 0 &&
                                       larecomp::settings::model_mods_cabin_light.Get();
                if (const auto stated = plan.bands.find(mapping.slot);
                    stated != plan.bands.end() && !offset.nearest_band) {
                    offset.fixed_band = stated->second;
                }
                offset.block_align = VirtualBlockSize(resource);
                offset.grow_buffers = lod <= 1;
                offset.grow_ceiling = ceiling;
                offset.grow_slack = 4096;

                // More than one submesh can hold goes to the spare ones, once
                // every pass has taken its own: only then is it known how many are
                // left. The submesh is this pass's meanwhile.
                if (lod <= 1 && part.indices.size() / 3 > kSubmeshTriangles) {
                    claimed[shader] = true;
                    heavy.push_back({shader, std::move(part), offset});
                    continue;
                }

                if (write_pass(resource, claimed, part, offset, shader)) ++filled;
            }

            // A pass over the limit goes into its own submesh and spare ones
            // repointed at its shader (the same borrowing the plate and a slot's
            // foreign shaders use). Hosts are picked by vertex layout, so a paint
            // piece lands in a submesh that can carry its normals and UVs. Without
            // a host for every piece the pass stays whole and is decimated to fit:
            // none of the car is left out. Run before the silencing below, which
            // is what would otherwise empty every host.
            for (HeavyPass& pass : heavy) {
                const uint32_t wanted = pass.shader;
                const uint32_t wanted_semantics =
                    wanted < spill_semantics.size() && spill_semantics[wanted]
                        ? spill_semantics[wanted]
                        : CarVertexSemantics();
                const std::vector<Mesh> pieces = SplitByTriangles(pass.mesh, kSubmeshTriangles);
                pass.offset.block_align = VirtualBlockSize(resource);
                struct Written {
                    Rsc5Resource resource;
                    std::vector<bool> claimed;
                } written{resource, claimed};
                std::vector<int32_t> hosts;
                const bool split = rules::AllOrNothing(
                    written, pieces.size(), [&](Written& into, size_t i) {
                        if (i == 0) {
                            return write_pass(into.resource, into.claimed, pieces[0], pass.offset,
                                              wanted);
                        }
                        std::string spill_error;
                        const int32_t host = WriteIntoHost(
                            into.resource, pieces[i], wanted, "", effects, part_drawn,
                            into.claimed, spill_error, PaintShade(plan, effects[wanted]), -1,
                            nullptr, &spill_semantics, wanted_semantics);
                        if (host < 0) {
                            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} {}: not split: {}",
                                              vehicle.mod_name, car, name,
                                              CarEffectName(effects[wanted]), spill_error);
                            return false;
                        }
                        hosts.push_back(host);
                        return true;
                    });
                if (split) {
                    resource = std::move(written.resource);
                    claimed = std::move(written.claimed);
                    ++filled;
                    for (size_t i = 0; lod == 0 && i < hosts.size(); ++i) {
                        LARECOMP_APP_INFO("[mods]   {} {} <- {} more tris, in the spare {} submesh",
                                          name, CarEffectName(effects[wanted]),
                                          pieces[i + 1].indices.size() / 3,
                                          CarEffectName(effects[static_cast<size_t>(hosts[i])]));
                    }
                } else if (write_pass(resource, claimed, pass.mesh, pass.offset, wanted)) {
                    ++filled;
                } else {
                    claimed[wanted] = false;
                }
            }

            // The game's plate on this part, so it goes wherever the part goes.
            // The corners are in car space, so they take the same move into the
            // bone's space as the part -- which only holds for a rigid frame.
            if (const auto license = plan.licenses.find(mapping.slot);
                license != plan.licenses.end()) {
                std::string plate_error;
                Mesh quad = LicenseQuad(license->second);
                if (frame == frames.end() || !frame->second.rigid) {
                    plate_error = "the slot needs a rigid frame for car-space corners to land on";
                } else {
                    PlaceInBoneFrame(quad, frame->second);
                }
                if (plate_error.empty() && WriteLicensePlate(resource, quad, effects, part_drawn,
                                                             claimed, plate_error)) {
                    ++filled;
                    if (lod == 0) {
                        LARECOMP_APP_INFO("[mods]   {} LicensePlate <- the game's plate, drawn in "
                                          "the Underbody submesh", name);
                    }
                } else {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} licence plate: {}",
                                       vehicle.mod_name, car, name, plate_error);
                }
            }

            // Materials this slot's rules send to a shader it does not draw,
            // each shader's worth into a submesh the slot has spare. After the
            // plate, which needs the Underbody in particular.
            std::set<uint32_t> borrowed_shaders;
            for (const auto& entry : part_borrowed) borrowed_shaders.insert(entry.second);
            for (const uint32_t wanted : borrowed_shaders) {
                std::map<std::string, uint32_t> only_these;
                for (const auto& entry : part_borrowed) {
                    if (entry.second == wanted) only_these[entry.first] = wanted;
                }
                const Mesh borrowed = ExtractShader(placed, only_these, -1, wanted);
                if (borrowed.vertices.empty() || borrowed.indices.size() < 3) continue;
                std::string borrow_error;
                const int32_t host = WriteIntoHost(resource, borrowed, wanted, "", effects,
                                                   part_drawn, claimed, borrow_error);
                if (host < 0) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} {}: {}", vehicle.mod_name, car,
                                       name, CarEffectName(effects[wanted]), borrow_error);
                    continue;
                }
                ++filled;
                if (lod == 0) {
                    LARECOMP_APP_INFO("[mods]   {} {} <- {} tris, borrowing the {} submesh",
                                      name, CarEffectName(effects[wanted]),
                                      borrowed.indices.size() / 3,
                                      CarEffectName(effects[static_cast<size_t>(host)]));
                }
            }

            // The tail pipe bones this bumper carries, moved onto the car's own
            // pipes (VehiclePlan::exhausts). Like the plate, the car-space point
            // takes the part's move into its bone's space, so a rigid frame.
            if (const auto exhaust = plan.exhausts.find(mapping.slot);
                exhaust != plan.exhausts.end() && filled != 0) {
                if (frame == frames.end() || !frame->second.rigid) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} exhaust: the slot needs a rigid "
                                       "frame", vehicle.mod_name, car, name);
                } else {
                    const bool single = plan.exhaust_single.count(mapping.slot) != 0;
                    Mesh pipes;
                    for (const float side : {-1.0f, 1.0f}) {
                        MeshVertex vertex;
                        vertex.px = single ? exhaust->second[0] : side * std::fabs(exhaust->second[0]);
                        vertex.py = exhaust->second[1];
                        vertex.pz = exhaust->second[2];
                        pipes.vertices.push_back(vertex);
                    }
                    PlaceInBoneFrame(pipes, frame->second);
                    // (pi, 0, pi) = a half turn about y, what the Impala's
                    // bumpers 1-4 use (probe of the running game 25/09:
                    // rows -1 0 0 / 0 1 0 / 0 0 -1), so smoke and nitro still
                    // point back. Earlier boots only failed because the
                    // skeleton's matrices were never rewritten (see SetBonePose).
                    const float rotation[3] = {3.14159265f, 0.0f, 3.14159265f};
                    const float left[3] = {pipes.vertices[0].px, pipes.vertices[0].py,
                                           pipes.vertices[0].pz};
                    const float right[3] = {pipes.vertices[1].px, pipes.vertices[1].py,
                                            pipes.vertices[1].pz};
                    // The bones' names differ by car: the Impala's bumpers carry
                    // extPrimary<i>/extSecondary<i>, the R34's exst_primary_<i>/
                    // exst_secondary_<i> (its stock bumper_r0 only the primary).
                    size_t moved = SetBonePose(resource, "extPrimary", left, rotation) +
                                   SetBonePose(resource, "extSecondary", right, rotation);
                    if (moved == 0) {
                        moved = SetBonePose(resource, "exst_primary_", left, rotation) +
                                SetBonePose(resource, "exst_secondary_", right, rotation);
                    }
                    if (lod == 0) {
                        LARECOMP_APP_INFO("[mods]   {} exhaust bones moved: {} ({} pipe at "
                                          "{:.3f} {:.3f} {:.3f} in the bone's space)",
                                          name, moved, single ? "the one" : "left", left[0],
                                          left[1], left[2]);
                    }
                    if (moved == 0 || (!single && moved != 2)) {
                        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} exhaust: found {} of the 2 "
                                           "smoke bones (extPrimary/extSecondary or "
                                           "exst_primary_/exst_secondary_)", vehicle.mod_name,
                                           car, name, moved);
                    }
                }
            }

            // The part's light-source bones moved onto this car's lamps
            // (VehiclePlan::locators): car space, through the slot's frame for
            // a part authored in its bone's space.
            if (const auto lights = plan.locators.find(mapping.slot);
                lights != plan.locators.end() && filled != 0) {
                const bool framed = frame != frames.end() && frame->second.rigid;
                if (own_space && !framed) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} locators: the slot is in its bone's "
                                       "space and needs a rigid frame", vehicle.mod_name, car, name);
                } else {
                    for (const auto& [prefix, point] : lights->second) {
                        Mesh points;
                        for (const float side : {-1.0f, 1.0f}) {
                            MeshVertex vertex;
                            vertex.px = side * std::fabs(point[0]);
                            vertex.py = point[1];
                            vertex.pz = point[2];
                            points.vertices.push_back(vertex);
                        }
                        if (framed) PlaceInBoneFrame(points, frame->second);
                        const float left[3] = {points.vertices[0].px, points.vertices[0].py,
                                               points.vertices[0].pz};
                        const float right[3] = {points.vertices[1].px, points.vertices[1].py,
                                                points.vertices[1].pz};
                        const size_t moved = SetMirroredBonePose(resource, prefix, left, right);
                        if (moved == 0) {
                            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} locator {}: no bone of "
                                               "that name", vehicle.mod_name, car, name, prefix);
                        } else if (lod == 0) {
                            LARECOMP_APP_INFO("[mods]   {} locator {}* -> {} bone(s) at +-{:.3f} {:.3f} "
                                              "{:.3f} (in the part's space)", name, prefix, moved,
                                              std::fabs(right[0]), right[1], right[2]);
                        }
                    }
                }
            }

            if (filled == 0) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} took no geometry, shipped as the "
                                   "donor holds it", vehicle.mod_name, car, name);
                continue;
            }

            // Whatever the mod brought no material for keeps drawing the donor's
            // part through the replacement, exactly as on the body.
            for (uint32_t shader = 0; shader < effects.size(); ++shader) {
                if (claimed[shader]) continue;
                const char* const effect = CarEffectName(effects[shader]);
                if (std::find(plan.kept.begin(), plan.kept.end(), effect) != plan.kept.end())
                    continue;
                const size_t gone = SilenceShaderGeometry(resource, static_cast<int32_t>(shader));
                if (gone && lod == 0) {
                    LARECOMP_APP_INFO("[mods]   {} {} silenced ({} submesh(es))", name, effect,
                                      gone);
                }
            }

            // The same tail pad the body gets, and for the same reason: this is
            // the path that shipped interior0_lod_0 with its last buffer 4,452
            // bytes from the end and put 10,138 triangles of paint on screen as
            // slabs. See PadResourceTail.
            uint32_t tail = 0;
            {
                std::string pad_error;
                if (!PadResourceTail(resource, kResourceTailSlack, pad_error, &tail) ||
                    !RoundVirtualToBlock(resource, pad_error)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car,
                                       name, pad_error);
                }
            }

            std::vector<uint8_t> file;
            uint32_t flag = 0;
            if (!BuildRsc5File(resource, file, flag, error)) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car, name,
                                   error);
                continue;
            }
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} is {} bytes (was {}), {} free after the "
                              "last buffer", vehicle.mod_name, car, name, resource.virtual_size,
                              shipped_size, tail);
            if (lod == 0) {
                lod0_file = file;
                lod0_flag = flag;
                lod0_type = resource.type;
            }
            writer.Add(car_dir + "/" + name, std::move(file), flag, resource.type);
            built.push_back(name);
            ++written;
            ++lods;
        }

        if (lods == 0) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: donor {} ships no {} to build on",
                               vehicle.mod_name, car, donor, mapping.slot);
        }
    }

    // Everything else the donor's folder holds, under the new car's name.
    //
    // The archive files children by hash and keeps no strings, so a child is
    // matched against every name a car folder can have. What matches is written
    // under that name -- with the donor's own name swapped for this car's in the
    // four files named after it -- and what does not is written under the hash
    // it already had, which addresses it exactly as the original was addressed.
    std::vector<Rpf3Entry> children;
    if (!archive.ListDirectory(donor_dir, children)) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: cannot list the donor's folder",
                           vehicle.mod_name, car);
        return written;
    }

    const std::map<uint32_t, std::string> donor_names = CarFolderNames(donor);
    for (const std::string& slot_name : plan.silenced) {
        int slot = 0, index = 0;
        if (!SplitPartName(slot_name, slot, index)) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: silence: {} is not a part name",
                               vehicle.mod_name, car, slot_name);
        }
    }
    if (!plan.tune_overrides.empty() && !plan.rename_tune) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} tune.<field> line(s) ignored -- only a "
                           "renamed tune is rewritten, add `tune = rename`",
                           vehicle.mod_name, car, plan.tune_overrides.size());
    }
    for (const Rpf3Entry& child : children) {
        if (child.is_directory()) continue;

        const auto known = donor_names.find(child.hash);
        std::string name = known != donor_names.end() ? known->second : std::string();
        // The game ships the GT-R's tune as a placeholder; gtr_restore makes the real one, but only while
        // no mod's archive holds that file. Copying the placeholder here would keep the restored car from
        // ever getting its tune (a car that crawls), so it stays out of the folder.
        if (rules::SkipsGtrPlaceholder(name, car, donor, larecomp::settings::restore_gtr_r35.Get())) {
            continue;
        }
        if (!name.empty() &&
            std::find(built.begin(), built.end(), name) != built.end()) {
            continue;
        }

        std::vector<uint8_t> raw;
        if (!archive.ReadFile(child, raw) || raw.empty()) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: cannot read donor entry {:#010x}",
                               vehicle.mod_name, car, child.hash);
            continue;
        }

        // The tune is the one file whose contents name the car, so it is the one
        // rewritten rather than copied. BuildRsc5File picks its shape: stored LZX
        // for a single frame or less, uncompressed past that.
        const bool is_tune = plan.rename_tune && !name.empty() && name == donor + ".xct";
        // The two material packs, which is where a car's textures live. The
        // drawable has none of its own: its shader group is thirty-two byte
        // objects picked by vtable with nothing embedded, and the pack beside
        // it holds both the dictionary and the materials that read it. They
        // come in a pair, the same five-or-fifty pictures at two sizes -- .xtl
        // at half of .xtp -- and both are written, because the game picks
        // between them by distance and writing one leaves the car changing
        // skin as you drive away from it.
        const bool is_pack = !atlas_of.empty() && larecomp::settings::model_mods_car_pack_write.Get() &&
                             !name.empty() &&
                             (name == donor + ".xtl" || name == donor + ".xtp");
        // The manifest, when the mod adds variants the donor never had: each
        // LOD built for them is switched on, or the loader never asks for it.
        std::vector<ManifestPart> new_parts;
        if (!name.empty() && name == donor + ".xspm") {
            for (const auto& [slot_name, mould] : plan.part_template) {
                int slot = 0, index = 0;
                if (!SplitPartName(slot_name, slot, index)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: template.{}: not a part name",
                                       vehicle.mod_name, car, slot_name);
                    continue;
                }
                for (int lod = 0; lod < 3; ++lod) {
                    const std::string file = slot_name + "_lod_" + std::to_string(lod) + ".xrsc";
                    if (std::find(built.begin(), built.end(), file) != built.end()) {
                        new_parts.push_back(ManifestPart{slot, index, lod});
                    }
                }
            }
        }
        // An extended car keeps its name, so the game's own archive still holds a
        // file left out here. Its manifest is what hides a silenced part.
        std::vector<ManifestPart> off_parts;
        if (plan.extend && !name.empty() && name == donor + ".xspm") {
            for (const std::string& slot_name : plan.silenced) {
                int slot = 0, index = 0;
                if (!SplitPartName(slot_name, slot, index)) continue;  // reported above
                for (int lod = 0; lod < 3; ++lod) off_parts.push_back(ManifestPart{slot, index, lod});
            }
        }
        const bool is_manifest = !new_parts.empty() || !off_parts.empty();
        // A slot the mod ships empty: the manifest still promises it, so the
        // resource has to load, and it simply draws nothing.
        bool silence = false;
        for (const std::string& slot : plan.silenced) {
            for (int lod = 0; lod < 3 && !silence; ++lod) {
                if (name == slot + "_lod_" + std::to_string(lod) + ".xrsc") silence = true;
            }
            if (silence) break;
        }

        std::string target = name.empty() ? std::string() : name;
        if (!target.empty() && target.rfind(donor + ".", 0) == 0) {
            target = car + target.substr(donor.size());
        }

        // A part the mod does not want is left out of the archive entirely. On an
        // extended car that alone hides nothing; see off_parts above.
        //
        // Two ways of shipping it empty were tried first and both brought the
        // loader down on "Invalid fixup, address is neither virtual nor
        // physical", with an address that differed between runs of the same
        // build -- uninitialised memory. Emptying every geometry leaves their
        // vertex and index buffer pointers for mcCarDrawableChunk's placer to
        // follow; zeroing the model count above them, which changed exactly one
        // byte of the donor's file, failed the same way. The placer wants a LOD
        // with something in it.
        //
        // Absence is what the game itself uses: the donor's own hood has a LOD
        // zero and one and no LOD two at all, and the loader opens every part
        // path unconditionally -- sub_82130008 is a stub returning one, not a
        // test -- so a part that is not there simply leaves a null pointer.
        if (silence) {
            if (plan.extend) {
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} switched off in {}.xspm (silence)",
                                  vehicle.mod_name, car, target, car);
            } else {
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} left out (silence)",
                                  vehicle.mod_name, car, target);
            }
            continue;
        }

        // The mod's files/ copy of this file, if it ships one, is what the car
        // gets (see shipped_by_files). A file this pass would rewrite is
        // rewritten from that copy rather than from the donor's, so an edited
        // tune still takes its rename and its tune.<field> lines -- and a tune
        // that was already renamed renames nothing, since no string in it
        // carries the donor's name any more. Anything else simply stays as the
        // mod shipped it. Either way the entry is replaced, never added twice.
        const std::string entry_path = target.empty() ? std::string() : car_dir + "/" + target;
        bool from_files = false;
        if (!entry_path.empty()) {
            std::vector<uint8_t> shipped;
            if (writer.Read(entry_path, shipped)) {
                from_files = true;
                std::string probe_error;
                const bool rewrite = is_tune || is_pack || is_manifest;
                if (rewrite && !CheckRsc5File(shipped, probe_error)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {} from files/ kept as shipped, "
                                       "not rewritten ({}): it has to be an archive resource "
                                       "with its RSC5 header",
                                       vehicle.mod_name, car, target, probe_error);
                    continue;
                }
                if (!rewrite) {
                    LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} comes from the mod's files/, "
                                      "not the donor", vehicle.mod_name, car, target);
                    continue;
                }
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} is rewritten from the mod's "
                                  "files/ copy, not the donor's", vehicle.mod_name, car, target);
                raw = std::move(shipped);
            }
        }
        // Adds the finished file, or puts it in place of the files/ copy.
        auto ship = [&](std::vector<uint8_t> bytes, uint32_t flag, uint32_t resource_type) {
            if (from_files) {
                writer.Replace(entry_path, std::move(bytes), flag);
            } else {
                writer.Add(car_dir + "/" + target, std::move(bytes), flag, resource_type);
            }
        };

        if (is_tune || is_pack || is_manifest) {
            // With model_mods_repair_placement off nothing here refuses a flag the game maps
            // short either: the file goes in as it would have before the setting existed.
            const bool require_placeable = larecomp::settings::model_mods_repair_placement.Get();
            // Either shape an archive entry has: a repaired or packed file above one
            // LZX frame is in the 12-byte one.
            Rsc5Resource resource;
            if (!ReadRsc5File(raw, resource, error)) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: cannot read {}: {}", vehicle.mod_name,
                                   car, target, error);
                continue;
            }

            if (is_manifest) {
                if ((!new_parts.empty() &&
                     !EnableManifestParts(resource.data, new_parts, error)) ||
                    (!off_parts.empty() &&
                     !DisableManifestParts(resource.data, off_parts, error))) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car,
                                       target, error);
                    continue;
                }
                std::vector<uint8_t> file;
                uint32_t flag = 0;
                if (!BuildRsc5File(resource, file, flag, error, require_placeable)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car,
                                       target, error);
                    continue;
                }
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} lists {} new part file(s) and "
                                  "switches off {} part(s)",
                                  vehicle.mod_name, car, target, new_parts.size(),
                                  off_parts.size() / 3);
                ship(std::move(file), flag, resource.type);
                ++written;
                continue;
            }

            if (is_pack) {
                // One atlas per shader, over the colour map that shader reads.
                //
                // The two packs are written from the same atlases and each
                // resamples them to whatever it stores, so nothing here has to
                // know that .xtl is the half-size copy.
                //
                // A texture shared between materials is written once, by the
                // first shader that claims it. That is not a case to work
                // around quietly: on a rich donor several InteriorTrim
                // materials point at the same tmp_leather_c, so two of the
                // mod's shaders can be asking for the same bytes, and the
                // second would silently overwrite the first. It is named in the
                // log instead, because the answer is a parts.txt change -- pick
                // a different "Effect#N" -- and not something this can guess.
                std::vector<uint32_t> claimed;
                size_t replaced = 0;
                // The near pack may grow a texture to the atlas; the far one
                // keeps its sizes. See VehiclePlan::atlas_cell.
                const bool near_pack =
                    plan.atlas_cell > kAtlasCell && target.size() > 4 &&
                    target.compare(target.size() - 4, 4, ".xtp") == 0;
                PackGrowth growth;
                for (const auto& entry : atlas_of) {
                    const uint32_t shader = entry.first;
                    if (shader >= pack_materials.size()) continue;
                    const uint32_t texture = pack_materials[shader].diffuse;

                    if (std::find(claimed.begin(), claimed.end(), texture) != claimed.end()) {
                        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: shader {} ({}) shares {} "
                                           "with a shader already written -- name the material "
                                           "'<effect>#N' in parts.txt to pick another",
                                           vehicle.mod_name, car, target, shader,
                                           CarEffectName(effects[shader]),
                                           pack_materials[shader].diffuse_name);
                        continue;
                    }
                    claimed.push_back(texture);

                    TextureStats written_texture;
                    if (!ReplacePackMaterialDiffuse(resource, shader, entry.second, error,
                                                    &written_texture,
                                                    near_pack ? &growth : nullptr)) {
                        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: shader {}: {}",
                                           vehicle.mod_name, car, target, shader, error);
                        continue;
                    }
                    ++replaced;
                    LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {}: {} -> {} {}x{}, {} mip level(s)",
                                      vehicle.mod_name, car, target,
                                      CarEffectName(effects[shader]), written_texture.name,
                                      written_texture.width, written_texture.height,
                                      written_texture.levels);
                }

                if (replaced == 0) {
                    // Nothing was written, so the donor's file travels as it
                    // came rather than being repacked for no reason -- or the
                    // mod's files/ copy, already in the writer, stays put.
                    if (!from_files) {
                        writer.Add(car_dir + "/" + target, std::move(raw), child.flag,
                                   child.resource_type());
                    }
                    ++written;
                    continue;
                }
                if (growth.textures) {
                    if (!FinishPackGrowth(resource, growth, error)) {
                        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car,
                                           target, error);
                        continue;
                    }
                    LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {}: {} texture(s) grown, {} bytes; "
                                      "pack now {} bytes in blocks of {}",
                                      vehicle.mod_name, car, target, growth.textures,
                                      growth.bytes, resource.virtual_size,
                                      VirtualBlockSize(resource));
                }

                std::vector<uint8_t> file;
                uint32_t flag = 0;
                if (!BuildRsc5File(resource, file, flag, error, require_placeable)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car,
                                       target, error);
                    continue;
                }
                ship(std::move(file), flag, resource.type);
                ++written;
                continue;
            }

            if (is_tune) {
                const size_t renamed = RenameInResource(resource.data, donor, car);
                if (!plan.tune_overrides.empty()) {
                    ApplyTuneOverrides(resource.data, plan.tune_overrides, vehicle.mod_name, car);
                }
                std::vector<uint8_t> file;
                uint32_t flag = 0;
                if (!BuildRsc5File(resource, file, flag, error, require_placeable)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, car,
                                       target, error);
                    continue;
                }
                // The shape (stored LZX or uncompressed) is BuildRsc5File's call,
                // made on the payload size; see the comment there.
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} renamed {} string(s) from {}, "
                                  "{} bytes packed{}", vehicle.mod_name, car, target, renamed,
                                  donor, resource.virtual_size,
                                  from_files ? " (the mod's files/ copy)" : "");
                ship(std::move(file), flag, resource.type);
            }
            ++written;
            continue;
        }

        // Everything else travels exactly as the shipped archive holds it.
        if (target.empty()) {
            char label[16] = {};
            std::snprintf(label, sizeof label, "%08X", child.hash);
            writer.AddHashed(car_dir + "/" + label, child.hash, std::move(raw), child.flag,
                             child.resource_type());
        } else {
            writer.Add(car_dir + "/" + target, std::move(raw), child.flag,
                       child.resource_type());
        }
        ++written;
    }

    LARECOMP_APP_INFO("[mods] {} -> {}: {} file(s) from donor {}", vehicle.mod_name, car, written,
                      donor);
    return written;
}

// Adds a car's garage lines (VehiclePlan::garage_lines) to its Parts.gtun.
//
// The file is sections of "<!-- name -->", an entry count, and four lines an
// entry (string key, brand, price, variant). Each new line goes after the
// section's last entry and the count is raised; a section the car lacks is
// appended. The text amended is the one a mod already shipped under files/ if
// there is one, else the car's own from the archive, else its donor's.
bool ReadArchiveText(const Rpf3Reader& archive, std::string_view path, std::string& out);

size_t ShipGarageLines(const Rpf3Reader& archive, Rpf3Writer& writer, const VehicleMod& vehicle,
                       const VehiclePlan& plan) {
    if (plan.garage_lines.empty()) return 0;
    const std::string path = "tune/garage/" + vehicle.car + "_Parts.gtun";
    std::string text;
    std::vector<uint8_t> shipped_bytes;
    const bool shipped = writer.Read(path, shipped_bytes);
    if (shipped) {
        text.assign(shipped_bytes.begin(), shipped_bytes.end());
    } else if (!ReadArchiveText(archive, path, text) &&
               !ReadArchiveText(archive, "tune/garage/" + plan.donor + "_Parts.gtun", text)) {
        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: no {} to add garage lines to", vehicle.mod_name,
                           vehicle.car, path);
        return 0;
    }
    const std::string newline = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::vector<std::string> lines;
    for (size_t at = 0; at <= text.size();) {
        const size_t end = text.find('\n', at);
        std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (end == std::string::npos) break;
        at = end + 1;
    }
    auto trimmed = [](const std::string& s) {
        const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    size_t added = 0;
    // The part list has part_menu::kRows lines; one past it stops the game, so
    // the lines that do not fit are left out.
    auto fit = [&](const std::string& section, std::vector<std::array<std::string, 4>> entries,
                   int count) {
        const int room = std::max(0, static_cast<int>(part_menu::kRows) - count);
        if (static_cast<int>(entries.size()) > room) {
            LARECOMP_APP_WARN("[mods] {}/vehicles/{}: the {} list holds {} lines, {} left out",
                              vehicle.mod_name, vehicle.car, section, part_menu::kRows,
                              static_cast<int>(entries.size()) - room);
            entries.resize(static_cast<size_t>(room));
        }
        for (const auto& entry : entries) {
            if (std::atoi(entry[3].c_str()) >= static_cast<int>(part_menu::kRememberedVariants) &&
                std::atoi(entry[2].c_str()) > 0)
                LARECOMP_APP_WARN("[mods] {}/vehicles/{}: the save does not remember a bought {} "
                                  "variant {}; give that line price 0",
                                  vehicle.mod_name, vehicle.car, section, entry[3]);
        }
        return entries;
    };
    for (const auto& [section, wanted] : plan.garage_lines) {
        const std::string header = "<!-- " + section + " -->";
        size_t at = 0;
        while (at < lines.size() && trimmed(lines[at]) != header) ++at;
        std::vector<std::string> fresh;
        auto flatten = [&](const std::vector<std::array<std::string, 4>>& entries) {
            for (const auto& entry : entries) fresh.insert(fresh.end(), entry.begin(), entry.end());
        };
        if (at == lines.size()) {
            const auto entries = fit(section, wanted, 0);
            flatten(entries);
            if (!lines.empty() && !trimmed(lines.back()).empty()) lines.push_back("");
            lines.push_back(header);
            lines.push_back(std::to_string(entries.size()));
            lines.insert(lines.end(), fresh.begin(), fresh.end());
            lines.push_back("");
            added += entries.size();
            continue;
        }
        size_t count_at = at + 1;
        while (count_at < lines.size() && trimmed(lines[count_at]).empty()) ++count_at;
        if (count_at == lines.size()) continue;
        const int count = std::atoi(trimmed(lines[count_at]).c_str());
        const auto entries = fit(section, wanted, count);
        flatten(entries);
        size_t after = count_at + 1;
        for (int seen = 0; after < lines.size() && seen < count * 4; ++after) {
            if (!trimmed(lines[after]).empty()) ++seen;
        }
        lines[count_at] = std::to_string(count + static_cast<int>(entries.size()));
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(after), fresh.begin(), fresh.end());
        added += entries.size();
    }
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) out += lines[i] + (i + 1 < lines.size() ? newline : "");
    std::vector<uint8_t> bytes(out.begin(), out.end());
    const uint32_t flag = static_cast<uint32_t>(bytes.size());
    if (!writer.Replace(path, bytes, flag)) writer.Add(path, std::move(bytes), flag, 0);
    LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} garage line(s) added to {} ({})", vehicle.mod_name,
                      vehicle.car, added, path, shipped ? "the mod's own file" : "the game's file");
    return 1;
}

// Built wheels, cars and characters are kept between boots (build_cache.h).
constexpr const char* kBuiltFolder = "built";

// What every one of those builds depends on besides its own files: the code of
// this folder (LARECOMP_MODLOADER_HASH, from CMakeLists.txt), the settings it
// reads and the game's archive the templates and donors come out of. A
// model_mods_* setting added to this file has to be added to the list.
BuildCacheKey ModBuildKey(const Rpf3Reader& archive) {
    namespace s = larecomp::settings;
    BuildCacheKey key;
    key.Add(std::string_view(LARECOMP_MODLOADER_HASH));
    for (const std::string& value : {
          std::format("{}", s::model_mods_anchor_bones.Get()),
          std::format("{}", s::model_mods_bone.Get()),
          std::format("{}", s::model_mods_cabin_light.Get()),
          std::format("{}", s::model_mods_car_budget.Get()),
          std::format("{}", s::model_mods_car_lod1_copy.Get()),
          std::format("{}", s::model_mods_car_pack_write.Get()),
          std::format("{}", s::model_mods_car_scale.Get()),
          std::format("{}", s::model_mods_car_space_only.Get()),
          std::format("{}", s::model_mods_car_textures.Get()),
          std::format("{}", s::model_mods_car_verbatim.Get()),
          std::format("{}", s::model_mods_car_yaw.Get()),
          std::format("{}", s::model_mods_compact_wheels.Get()),
          std::format("{}", s::model_mods_decimate.Get()),
          std::format("{}", s::model_mods_diag.Get()),
          std::format("{}", s::model_mods_glass_band.Get()),
          std::format("{}", s::model_mods_grow.Get()),
          std::format("{}", s::model_mods_grow_probe.Get()),
          std::format("{}", s::model_mods_grow_slack.Get()),
          std::format("{}", s::model_mods_offset_x.Get()),
          std::format("{}", s::model_mods_offset_y.Get()),
          std::format("{}", s::model_mods_offset_z.Get()),
          std::format("{}", s::model_mods_part_growth.Get()),
          std::format("{}", s::model_mods_part_probe.Get()),
          std::format("{}", s::model_mods_passthrough.Get()),
          std::format("{}", s::model_mods_pitch.Get()),
          std::format("{}", s::model_mods_proportions.Get()),
          std::format("{}", s::model_mods_repair_placement.Get()),
          std::format("{}", s::model_mods_rim_autoalign.Get()),
          std::format("{}", s::model_mods_rim_band_profile.Get()),
          std::format("{}", s::model_mods_rim_inherit_shade.Get()),
          std::format("{}", s::model_mods_rim_keep_badge.Get()),
          std::format("{}", s::model_mods_rim_offset_x.Get()),
          std::format("{}", s::model_mods_rim_pitch.Get()),
          std::format("{}", s::model_mods_rim_roll.Get()),
          std::format("{}", s::model_mods_rim_scale.Get()),
          std::format("{}", s::model_mods_rim_shade_occlusion.Get()),
          std::format("{}", s::model_mods_rim_shade_profile.Get()),
          std::format("{}", s::model_mods_rim_texture_mode.Get()),
          std::format("{}", s::model_mods_rim_yaw.Get()),
          std::format("{}", s::model_mods_roll.Get()),
          std::format("{}", s::model_mods_scale.Get()),
          std::format("{}", s::model_mods_share_images.Get()),
          std::format("{}", s::model_mods_submeshes.Get()),
          std::format("{}", s::model_mods_textures.Get()),
          std::format("{}", s::model_mods_weight_smoothing.Get()),
          std::format("{}", s::model_mods_yaw.Get()),
         }) {
        key.Add(std::string_view(value));
    }
    std::error_code ec;
    key.Add(static_cast<uint64_t>(std::filesystem::file_size(archive.path(), ec)));
    key.Add(static_cast<uint64_t>(
        std::filesystem::last_write_time(archive.path(), ec).time_since_epoch().count()));
    return key;
}

// The diagnostics are made by a build itself, so a start that asks for them, or
// that tests the packing alone, builds everything.
bool UseBuildCache(bool passthrough) {
    return larecomp::settings::model_mods_cache.Get() && !passthrough &&
           !larecomp::settings::model_mods_diag.Get();
}

// A .glb or .obj holds all of its geometry; a .gltf names other files that a
// key made of this one would not see.
bool IsWholeModel(const std::filesystem::path& model) {
    std::string suffix = model.extension().string();
    std::transform(suffix.begin(), suffix.end(), suffix.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return suffix == ".glb" || suffix == ".obj";
}

// A model on its own (a wheel, a character): the file and the loose pictures in
// the textures folder beside it. False when part of that cannot be read.
bool AddModelFiles(const std::filesystem::path& model, BuildCacheKey& key) {
    return IsWholeModel(model) && key.AddFile(model) &&
           key.AddFolder(model.parent_path() / kTextureFolder);
}

std::filesystem::path BuiltFile(const std::filesystem::path& cache_dir, const char* kind,
                                const std::string& mod_name, const std::string& asset) {
    return cache_dir / kBuiltFolder / (std::string(kind) + "__" + mod_name + "__" + asset + ".bin");
}

// What happens when an item's build met a read that failed: a line in the log
// for each file and one warning on screen.
CachedStep::FailureReport ReadWarning(const std::string& mod_name, const std::string& item) {
    return [mod_name, item](std::span<const std::string> failed) {
        for (const std::string& what : failed) {
            LARECOMP_APP_WARN("[mods] WARNING: {} -> {}: could not read {}", mod_name, item, what);
        }
        LARECOMP_APP_WARN("[mods] WARNING: {} -> {} may be missing or look wrong this time. It was "
                          "not cached and is built again at the next start.",
                          mod_name, item);
        const std::u8string name = std::filesystem::path(failed.front()).filename().u8string();
        mcla::ui::ReportModReadFailure(mod_name,
                                       item + " (" + std::string(name.begin(), name.end()) + ")",
                                       "Could not read a file while building:");
    };
}

// Builds every car part replacement into `writer`, and reports how many landed.
size_t BuildVehicleMods(const std::vector<VehicleMod>& vehicles, const Rpf3Reader& archive,
                        const std::filesystem::path& cache_dir, bool passthrough,
                        Rpf3Writer& writer) {
    // The note a built car keeps of its donor; every other note is a driver alias, named after a car.
    constexpr const char* kDonorNote = "=donor";
    const bool use_cache = UseBuildCache(passthrough);
    const BuildCacheKey build_key = use_cache ? ModBuildKey(archive) : BuildCacheKey{};
    size_t from_cache = 0;
    const auto started = std::chrono::steady_clock::now();

    size_t built = 0;

    boot::BeginPhase("Cars", static_cast<int>(vehicles.size()));
    for (const VehicleMod& vehicle : vehicles) {
        const ModOrigin origin(writer, vehicle.mod_name);
        boot::Step(vehicle.car);
        std::error_code ec;

        // A car is its whole folder: the model, parts.txt and every picture.
        BuildCacheKey key = build_key;
        bool cacheable = use_cache;
        if (cacheable) {
            for (const auto& file : std::filesystem::directory_iterator(vehicle.folder, ec)) {
                if (ec) break;
                if (file.is_regular_file() && IsMeshFile(file.path()))
                    cacheable &= IsWholeModel(file.path());
            }
            ec.clear();
            key.Add(std::string_view(vehicle.car));
            cacheable = cacheable && key.AddFolder(vehicle.folder);
        }
        CachedStep step(writer, BuiltFile(cache_dir, "car", vehicle.mod_name, vehicle.car),
                        key.value(), cacheable, ReadWarning(vehicle.mod_name, vehicle.car));
        CachedBuild cached;
        if (step.Take(cached)) {
            built += cached.count;
            for (const auto& [from, to] : cached.notes) {
                if (from == kDonorNote) {
                    NoteCarDonor(vehicle.car, to);
                    continue;
                }
                std::lock_guard<std::mutex> lock(g_driver_alias_mutex);
                g_driver_alias[from] = to;
            }
            ++from_cache;
            LARECOMP_APP_INFO("[mods] {} -> {}: {} file(s) from cache (what its build had to say "
                              "is in the log of the start that built it)",
                              vehicle.mod_name, vehicle.car, cached.count);
            continue;
        }
        step.Record(built);

        std::filesystem::path source;
        for (const auto& file : std::filesystem::directory_iterator(vehicle.folder, ec)) {
            if (ec) break;
            // The first by name, whatever order the folder is listed in.
            if (file.is_regular_file() && IsMeshFile(file.path()) &&
                (source.empty() || rules::NameLess(file.path().filename().string(),
                                                   source.filename().string()))) {
                source = file.path();
            }
        }

        std::string error;
        const std::vector<PartMapping> mappings =
            ReadPartsFile(vehicle.folder / kVehiclePartsFile, error);
        if (mappings.empty()) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}", vehicle.mod_name, vehicle.car,
                               error.empty() ? "parts.txt maps no slots" : error);
            continue;
        }

        // A parts.txt naming a donor is not asking for a car to be replaced. It
        // is asking for one to exist, built out of a car that already does --
        // a different job with a different shape, so it takes its own path.
        VehiclePlan plan = ReadVehiclePlan(mappings);
        // A car extended in place is its own donor (see VehiclePlan::extend).
        if (plan.extend) {
            if (!plan.donor.empty() && plan.donor != vehicle.car) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: extend adds to the car the folder is "
                                   "named after; the 'donor = {}' line is ignored",
                                   vehicle.mod_name, vehicle.car, plan.donor);
            }
            plan.donor = vehicle.car;
            // What only a rebuilt body or a renamed car carries does nothing here:
            // bones, dials and the plate live in the body, which is copied as
            // shipped, and moved driver packs ship under a name of the car's own.
            std::string ignored;
            if (!plan.bone_poses.empty()) ignored += " bone.";
            if (!plan.dials.empty()) ignored += " dial.";
            if (plan.plate[0] != 0.0f || plan.plate[1] != 0.0f || plan.plate[2] != 0.0f) ignored += " plate";
            if (plan.driver_offset_set) ignored += " driver_offset";
            if (!ignored.empty()) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: an extended car keeps its body and its "
                                   "name, so these lines do nothing:{}",
                                   vehicle.mod_name, vehicle.car, ignored);
            }
        }

        Mesh mesh;
        if (!plan.verbatim) {
            if (source.empty()) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: no .glb, .gltf or .obj in the folder",
                                   vehicle.mod_name, vehicle.car);
                continue;
            }
            if (!LoadMeshFile(source, mesh, error)) {
                LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}", vehicle.mod_name, vehicle.car,
                                   error);
                continue;
            }
            const size_t sidecar =
                LoadSidecarTextures(vehicle.folder / kTextureFolder, mesh);
            if (sidecar != 0) {
                LARECOMP_APP_INFO("[mods] {}/vehicles/{}: {} material(s) textured from {}/",
                                  vehicle.mod_name, vehicle.car, sidecar, kTextureFolder);
            }
        }

        if (!plan.donor.empty()) {
            // The WHOLE model goes in, not just the body's groups. A car the
            // game does not ship is several drawables -- the shell, each
            // bumper, the cabin, the wheel in front of the driver -- and they
            // have to be placed by ONE transform or they arrive at different
            // sizes. Cutting the body out here left the rest of the model
            // behind before anything could ask for it.
            NoteCarDonor(vehicle.car, plan.donor);
            step.Note(kDonorNote, plan.donor);
            const size_t car_files =
                BuildDonorCar(vehicle, plan, std::move(mesh), archive, writer);
            built += car_files;
            if (car_files != 0) built += ShipGarageLines(archive, writer, vehicle, plan);
            if (car_files != 0) {
                const std::string from = DriverAnimName(vehicle.car);
                const std::string to =
                    DriverAnimName(plan.driver.empty() ? plan.donor : plan.driver);
                // A moved driver gets packs of its own, under this car's name, so
                // nothing is borrowed: the donor's own car keeps its driver.
                const size_t own_packs =
                    plan.driver_offset_set && from != to
                        ? ShipMovedDriverPacks(archive, writer, to, from, plan.driver_offset,
                                               vehicle.mod_name, vehicle.car)
                        : 0;
                built += own_packs;
                if (own_packs != 0) {
                    LARECOMP_APP_INFO("[mods] {}/vehicles/{}: driver animations of its own, {} "
                                      "pack(s) from {} moved", vehicle.mod_name, vehicle.car,
                                      own_packs, to);
                } else {
                    if (from != to) {
                        std::lock_guard<std::mutex> lock(g_driver_alias_mutex);
                        g_driver_alias[from] = to;
                        step.Note(from, to);
                    }
                    LARECOMP_APP_INFO("[mods] {}/vehicles/{}: driver animations from {}",
                                      vehicle.mod_name, vehicle.car, to);
                }
            }
            continue;
        }

        // One scale for the whole car, taken along its length: the body slot of
        // the game's car against the same groups in the mod. Every part is then
        // moved by that factor and no other, which is what keeps them fitting
        // each other once they are back on the vehicle.
        const auto body = std::find_if(mappings.begin(), mappings.end(),
                                       [](const PartMapping& m) {
                                           return m.slot == kVehicleBodySlot;
                                       });
        if (body == mappings.end()) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: parts.txt has no '{}' line, and without it "
                               "there is nothing to size the car against",
                               vehicle.mod_name, vehicle.car, kVehicleBodySlot);
            continue;
        }

        Rsc5Resource body_template;
        const std::string body_path = "resources/vehicle/" + vehicle.car + "/" +
                                      kVehicleBodySlot + "_lod_0.xrsc";
        if (!ExtractTemplate(archive, body_path, body_template, error)) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name, vehicle.car,
                               body_path, error);
            continue;
        }
        float car_min[3], car_max[3], src_min[3], src_max[3];
        if (!ReadDrawableBounds(body_template, car_min, car_max) ||
            !GroupBounds(mesh, body->groups, src_min, src_max)) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: cannot measure the car body",
                               vehicle.mod_name, vehicle.car);
            continue;
        }

        const float yaw = static_cast<float>(larecomp::settings::model_mods_car_yaw.Get());
        const float source_length = src_max[2] - src_min[2];
        if (source_length <= 1e-4f) {
            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: the body groups have no length",
                               vehicle.mod_name, vehicle.car);
            continue;
        }
        const float scale = (car_max[2] - car_min[2]) / source_length *
                            static_cast<float>(larecomp::settings::model_mods_car_scale.Get());
        LARECOMP_APP_INFO("[mods] {}/vehicles/{}: car is {:.2f} long against the game's {:.2f}, "
                          "scale {:.3f}", vehicle.mod_name, vehicle.car, source_length,
                          car_max[2] - car_min[2], scale);

        const bool verbatim = larecomp::settings::model_mods_car_verbatim.Get();
        if (verbatim) {
            LARECOMP_APP_INFO("[mods] {}/vehicles/{}: verbatim copy, the mesh is ignored",
                              vehicle.mod_name, vehicle.car);
        }

        size_t slots = 0;
        for (const PartMapping& mapping : mappings) {
            // Both LODs of the slot get the same mesh; the low one simply has
            // less room and is welded down harder.
            for (int lod = 0; lod < 2; ++lod) {
                const std::string archive_path = "resources/vehicle/" + vehicle.car + "/" +
                                                 mapping.slot + "_lod_" + std::to_string(lod) +
                                                 ".xrsc";
                const std::filesystem::path cache_file =
                    cache_dir / kVehicleFolder / vehicle.car /
                    (mapping.slot + "_lod_" + std::to_string(lod) + ".tpl");

                if (verbatim) {
                    // Straight out of the shipped archive and straight into
                    // ours: never decompressed, so nothing about the resource
                    // can be blamed on this code.
                    Rpf3Entry entry;
                    std::vector<uint8_t> raw;
                    if (!archive.Find(archive_path, entry) || !archive.ReadFile(entry, raw)) {
                        if (lod == 0) {
                            LARECOMP_APP_ERROR("[mods] {}/vehicles/{} {}: cannot copy the shipped "
                                               "file", vehicle.mod_name, vehicle.car,
                                               mapping.slot);
                        }
                        continue;
                    }
                    writer.Add(archive_path, std::move(raw), entry.flag, entry.resource_type());
                    ++built;
                    if (lod == 0) ++slots;
                    continue;
                }

                Rsc5Resource resource;
                if (!LoadTemplateCache(cache_file, resource)) {
                    if (!ExtractTemplate(archive, archive_path, resource, error)) {
                        // Not every slot has a second LOD, and a mod naming a
                        // slot this car does not have is worth saying once.
                        if (lod == 0) {
                            LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: {}", vehicle.mod_name,
                                               vehicle.car, mapping.slot, error);
                        }
                        continue;
                    }
                    SaveTemplateCache(cache_file, resource);
                }

                float slot_min[3], slot_max[3];
                if (!ReadDrawableBounds(resource, slot_min, slot_max)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: cannot measure the slot",
                                       vehicle.mod_name, vehicle.car, mapping.slot);
                    continue;
                }

                Mesh part = ExtractGroups(mesh, mapping.groups);
                if (part.vertices.empty() || part.indices.empty()) {
                    if (lod == 0) {
                        LARECOMP_APP_ERROR("[mods] {}/vehicles/{}: {}: none of its groups are in "
                                           "the model", vehicle.mod_name, vehicle.car,
                                           mapping.slot);
                    }
                    continue;
                }
                const size_t part_tris = part.indices.size() / 3;
                PlacePart(part, yaw, scale, slot_min, slot_max);

                // A part that comes out far bigger than the slot it went into is
                // almost always a mapping mistake rather than a modelling one.
                // Files that carry alternatives park them off to one side --
                // this BMW keeps a second pair of tail light frames at x=+1.68
                // and x=-1.41 on a car 1.8 wide -- and naming a parked left with
                // a mounted right gives a slot whose two halves are three metres
                // apart. It still writes; it just comes out stretched across the
                // car, which is worth a line in the log rather than a silent
                // wrong result. Only checked on the high LOD, since both LODs
                // get the same mesh.
                if (lod == 0) {
                    float part_min[3], part_max[3];
                    part.Bounds(part_min, part_max);
                    for (int c = 0; c < 3; ++c) {
                        const float slot_size = slot_max[c] - slot_min[c];
                        const float part_size = part_max[c] - part_min[c];
                        if (slot_size <= 1e-4f || part_size <= slot_size * 1.75f) continue;
                        LARECOMP_APP_ERROR(
                            "[mods] {}/vehicles/{} {}: the mapped group(s) span {:.2f} on axis {} "
                            "against the slot's {:.2f} -- check parts.txt for a variant that sits "
                            "away from the car",
                            vehicle.mod_name, vehicle.car, mapping.slot, part_size, c, slot_size);
                        break;
                    }
                }

                MeshOffset offset;
                offset.pre_fitted = true;
                offset.uniform_shade = true;
                offset.whole_models = true;
                offset.grow_buffers = larecomp::settings::model_mods_grow.Get();
                offset.grow_probe = larecomp::settings::model_mods_grow_probe.Get();
                offset.grow_slack = larecomp::settings::model_mods_grow_slack.Get();
                offset.decimate = larecomp::settings::model_mods_decimate.Get();
                offset.submeshes = larecomp::settings::model_mods_submeshes.Get();
                offset.diagnose = larecomp::settings::model_mods_diag.Get();

                RewriteStats stats;
                if (!passthrough &&
                    !RewriteDrawableGeometry(resource, part, 0, offset, error, &stats)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{} {}: {}", vehicle.mod_name,
                                       vehicle.car, mapping.slot, error);
                    continue;
                }
                WriteDiagnostics(cache_dir, vehicle.mod_name,
                                 vehicle.car + "_" + mapping.slot + "_lod" +
                                     std::to_string(lod),
                                 stats);

                std::string pad_error;
                if (!passthrough && !PadResourceTail(resource, kResourceTailSlack, pad_error)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{} {}: {}", vehicle.mod_name,
                                       vehicle.car, mapping.slot, pad_error);
                }

                std::vector<uint8_t> file;
                uint32_t flag = 0;
                if (!BuildRsc5File(resource, file, flag, error)) {
                    LARECOMP_APP_ERROR("[mods] {}/vehicles/{} {}: {}", vehicle.mod_name,
                                       vehicle.car, mapping.slot, error);
                    continue;
                }

                writer.Add(archive_path, std::move(file), flag, resource.type);
                ++built;
                if (lod == 0) {
                    ++slots;
                    LARECOMP_APP_INFO("[mods]   {} <- {} ({} tris -> {}{})", mapping.slot,
                                      mapping.groups.front(), part_tris, stats.triangles,
                                      stats.decimated ? ", decimated" : "");
                }
            }
        }
        LARECOMP_APP_INFO("[mods] {} -> {}: {} slot(s) replaced", vehicle.mod_name, vehicle.car,
                          slots);
    }
    boot::EndPhase();
    LARECOMP_APP_INFO("[mods] cars: {} of {} from cache, {} ms", from_cache, vehicles.size(),
                      std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - started)
                          .count());
    return built;
}

constexpr uint32_t kRimMaxPageShift = 8;  // 1 MB blocks, as a car body's
constexpr size_t kDrawIndices = 65535;    // one submesh; the rest goes to the next
constexpr size_t kRimMaxSubmeshes = 4;    // the wheel's own, beside the donor's badge

// Makes a wheel's physical blocks big enough for the mesh's largest buffer,
// which has to sit inside one (see MeshOffset::block_align), with every buffer
// the donor shipped left inside the first. A mesh with more vertices than the
// biggest block holds is shared among the submeshes (MeshOffset::share_blocks).
bool GrowRimBlocks(Rsc5Resource& resource, const Mesh& mesh, size_t slot_vertices, std::string& error) {
    constexpr size_t kRimStride = 28;
    const size_t biggest = std::max((slot_vertices != 0 ? slot_vertices : mesh.vertices.size()) * kRimStride,
                                    std::min(mesh.indices.size(), kDrawIndices) * 2);
    uint32_t shift = (resource.flag >> 26) & 0xFu;
    while (shift < kRimMaxPageShift && (size_t(4096) << shift) < biggest + 8192) ++shift;
    return SetPhysicalPageShift(resource, shift, error) && RoundPhysicalToBlock(resource, error);
}

// Orders a wheel's triangles round its axle, the thinnest side of its box, so that a run of them shares its
// vertices, and returns the most vertices one submesh's run uses. Left in the model's order, each of three
// submeshes repeated four fifths of the wheel's vertices, and the wheel took 5 MB.
uint32_t OrderRimTriangles(Mesh& mesh) {
    float low[3], high[3];
    mesh.Bounds(low, high);
    int axle = 0;
    for (int i = 1; i < 3; ++i) {
        if (high[i] - low[i] < high[axle] - low[axle]) axle = i;
    }
    const int a = (axle + 1) % 3, b = (axle + 2) % 3;
    const float centre_a = (low[a] + high[a]) * 0.5f, centre_b = (low[b] + high[b]) * 0.5f;

    std::vector<std::pair<float, uint32_t>> order(mesh.indices.size() / 3);
    for (uint32_t t = 0; t < order.size(); ++t) {
        float along_a = 0.0f, along_b = 0.0f;
        for (int c = 0; c < 3; ++c) {
            const MeshVertex& vertex = mesh.vertices[mesh.indices[t * 3 + c]];
            const float at[3] = {vertex.px, vertex.py, vertex.pz};
            along_a += at[a] / 3.0f - centre_a / 3.0f;
            along_b += at[b] / 3.0f - centre_b / 3.0f;
        }
        order[t] = {std::atan2(along_b, along_a), t};
    }
    std::sort(order.begin(), order.end());

    decltype(mesh.indices) indices;
    indices.reserve(order.size() * 3);
    for (const auto& [angle, t] : order) {
        for (int c = 0; c < 3; ++c) indices.push_back(mesh.indices[t * 3 + c]);
    }
    mesh.indices = std::move(indices);

    uint32_t widest = 0;
    std::vector<uint32_t> seen_in(mesh.vertices.size(), 0);
    for (size_t from = 0, run = 1; from < mesh.indices.size(); from += kDrawIndices, ++run) {
        uint32_t used = 0;
        for (size_t i = from; i < std::min(from + kDrawIndices, mesh.indices.size()); ++i) {
            if (std::exchange(seen_in[mesh.indices[i]], static_cast<uint32_t>(run)) != run) ++used;
        }
        widest = std::max(widest, used);
    }
    // Vertices no triangle uses are counted against the room too.
    const size_t runs = (mesh.indices.size() + kDrawIndices - 1) / kDrawIndices;
    return std::max(widest, static_cast<uint32_t>(mesh.vertices.size() / std::max<size_t>(runs, 1) + 1));
}

// Builds every wheel replacement into `writer`, and reports how many were built.
//
// A wheel is a simpler asset than a character: one LOD, no variants, no skin.
// The mesh rides bone 0 rigidly -- the skeleton is a single bone called "root"
// sitting at the identity, which is the wheel's own hub.
//
// It is two resources, though. A wheel's textures are not in its drawable at
// all; they live in the sibling <name>.xtp, and both are rewritten here and
// added to the archive together. A mod that brings no image of its own gets
// only the mesh, and keeps the shipped wheel's paint.
// Gives each wheel that could not be built its donor's model and paint under its
// own name; see rules::StandInModel.
size_t AddUnbuiltRims(const std::vector<ModEntry>& rims, const Rpf3Reader& archive,
                      const WheelKind& kind, Rpf3Writer& writer) {
    const auto mesh_of = [&](const std::string& name) {
        return std::string(kind.archive_dir) + name + "/body_lod_0.xrsc";
    };
    const auto paint_of = [&](const std::string& name) {
        return std::string(kind.archive_dir) + name + "/" + name + ".xtp";
    };
    const auto stock = [&](const std::string& name) {
        Rpf3Entry entry;
        return archive.Find(mesh_of(name), entry);
    };
    const auto dlc = [&](const std::string& name) { return InstalledDlc().Has(mesh_of(name)); };
    size_t added = 0;
    for (const ModEntry& rim : rims) {
        std::vector<uint8_t> data;
        const std::string from =
            rules::StandInModel(rim.asset, rim.donor, "whl_am_placeholder",
                                writer.Read(mesh_of(rim.asset), data), stock, dlc);
        if (from.empty()) continue;
        Rpf3Entry mesh, paint;
        std::vector<uint8_t> paint_data;
        if (!archive.Find(mesh_of(from), mesh) || !archive.ReadFile(mesh, data) ||
            !archive.Find(paint_of(from), paint) || !archive.ReadFile(paint, paint_data)) {
            LARECOMP_APP_ERROR("[mods] {}: rims/{}: cannot read {}, the wheel has no model",
                               rim.mod_name, rim.obj.filename().string(), from);
            continue;
        }
        const ModOrigin origin(writer, rim.mod_name);
        writer.Add(mesh_of(rim.asset), std::move(data), mesh.flag, mesh.resource_type());
        writer.Add(paint_of(rim.asset), std::move(paint_data), paint.flag, paint.resource_type());
        LARECOMP_APP_WARN("[mods] {}: rims/{}: could not be built, it looks like {} in the game",
                          rim.mod_name, rim.obj.filename().string(), from);
        ++added;
    }
    return added;
}

// What one wheel's build did, kept until its turn: the wheels are built on
// several threads, and everything that reaches the archive, the build cache and
// the log goes there from one thread, in the order of the list.
class WheelRecord {
 public:
    template <class... Args>
    void Info(std::format_string<Args...> format, Args&&... args) {
        Note(Kind::kInfo, std::format(format, std::forward<Args>(args)...));
    }
    template <class... Args>
    void Warn(std::format_string<Args...> format, Args&&... args) {
        Note(Kind::kWarn, std::format(format, std::forward<Args>(args)...));
    }
    template <class... Args>
    void Error(std::format_string<Args...> format, Args&&... args) {
        Note(Kind::kError, std::format(format, std::forward<Args>(args)...));
    }
    void Add(std::string path, std::vector<uint8_t> data, uint32_t flag, uint32_t type) {
        steps_.push_back(Step{Kind::kAdd, std::move(path), std::move(data), flag, type});
    }
    void Built() { steps_.push_back(Step{Kind::kBuilt}); }
    void Spoil() { steps_.push_back(Step{Kind::kSpoil}); }
    void Summary(std::string text) { steps_.push_back(Step{Kind::kSummary, std::move(text)}); }

    void Replay(Rpf3Writer& writer, CachedStep& step, size_t& built) {
        for (Step& s : steps_) {
            switch (s.kind) {
                case Kind::kInfo: LARECOMP_APP_INFO("{}", s.text); break;
                case Kind::kWarn: LARECOMP_APP_WARN("{}", s.text); break;
                case Kind::kError: LARECOMP_APP_ERROR("{}", s.text); break;
                case Kind::kAdd: writer.Add(std::move(s.text), std::move(s.data), s.flag, s.type); break;
                case Kind::kBuilt: ++built; break;
                case Kind::kSpoil: step.Spoil(); break;
                case Kind::kSummary: step.Summary(std::move(s.text)); break;
            }
        }
        steps_.clear();
    }

 private:
    enum class Kind { kInfo, kWarn, kError, kAdd, kBuilt, kSpoil, kSummary };
    struct Step {
        Kind kind;
        std::string text;  // the line, the archive path or the summary
        std::vector<uint8_t> data;
        uint32_t flag = 0;
        uint32_t type = 0;
    };
    void Note(Kind kind, std::string text) { steps_.push_back(Step{kind, std::move(text)}); }

    std::vector<Step> steps_;
};

// The template a wheel is built from. Wheels share donors, so one thread at a
// time extracts and saves one; reading a saved one needs no turn (the file is
// replaced in one step).
bool TemplateOf(std::mutex& templates, const Rpf3Reader& archive, const std::filesystem::path& cache_file,
                const std::string& source_path, Rsc5Resource& resource, std::string& error) {
    if (LoadTemplateCache(cache_file, resource)) return true;
    std::lock_guard<std::mutex> lock(templates);
    if (LoadTemplateCache(cache_file, resource)) return true;
    if (!ExtractTemplate(archive, source_path, resource, error)) return false;
    SaveTemplateCache(cache_file, resource);
    return true;
}

// Builds one wheel into `out`. Runs on any thread: it reads the mod's files, the
// archive and the settings, and writes nothing but the template cache.
void BuildWheel(const ModEntry& mod, const Rpf3Reader& archive, const std::filesystem::path& cache_dir,
                bool passthrough, const WheelKind& kind, std::mutex& templates, WheelRecord& out) {

    const std::filesystem::path stretch_file = mod.obj.parent_path() / (mod.FileName() + ".stretch");
    if (!kind.rim && std::filesystem::exists(stretch_file)) {
        float tread = 0.0f;
        std::ifstream(stretch_file) >> tread;
        std::string error;
        if (!(tread >= 0.3f && tread <= 1.0f)) {
            out.Error("[mods] {}/{}/{}.stretch: the tread scale must be 0.3 to 1.0",
                               mod.mod_name, kind.folder, mod.asset);
            return;
        }
        const std::string source = mod.donor.empty() ? mod.asset : mod.donor;
        const std::string source_path = std::string(kind.archive_dir) + source + "/body_lod_0.xrsc";
        const std::string archive_path = std::string(kind.archive_dir) + mod.asset + "/body_lod_0.xrsc";
        const std::filesystem::path cache_file = cache_dir / kind.folder / (source + ".tpl");
        Rsc5Resource resource;
        if (!TemplateOf(templates, archive, cache_file, source_path, resource, error)) {
            out.Error("[mods] {}/{}/{}: {}: {}", mod.mod_name, kind.folder,
                               mod.asset, source_path, error);
            return;
        }
        uint32_t moved = 0;
        if (!StretchTireInPlace(resource, tread, moved, error)) {
            out.Error("[mods] {}/{}/{}: {}", mod.mod_name, kind.folder, mod.asset, error);
            return;
        }
        std::vector<uint8_t> file;
        uint32_t flag = 0;
        if (!BuildRsc5File(resource, file, flag, error)) {
            out.Error("[mods] {}/{}/{}: {}", mod.mod_name, kind.folder, mod.asset, error);
            return;
        }
        out.Add(archive_path, std::move(file), flag, resource.type);
        out.Built();
        std::string paint;
        if (!mod.donor.empty()) {
            const std::string texture_source = std::string(kind.archive_dir) + source + "/" + source + ".xtp";
            const std::string texture_path = std::string(kind.archive_dir) + mod.asset + "/" + mod.asset + ".xtp";
            Rpf3Entry entry;
            std::vector<uint8_t> raw;
            if (archive.Find(texture_source, entry) && archive.ReadFile(entry, raw)) {
                out.Add(texture_path, std::move(raw), entry.flag, entry.resource_type());
                out.Built();
                paint = ", paint copied from " + mod.donor;
            } else {
                out.Spoil();
            }
        }
        const std::string summary = std::format("{} stretched in place, tread at {:.2f} of the bead, {} vertices moved{}",
                                                source, tread, moved, paint);
        out.Info("[mods] {} -> {} {} ({})", mod.mod_name, kind.cache_tag, mod.asset, summary);
        out.Summary(summary);
        return;
    }

    Mesh mesh;
    std::string error;
    if (!LoadMeshFile(mod.obj, mesh, error)) {
        out.Error("[mods] {}/{}/{}: {}", mod.mod_name, kind.folder, mod.asset, error);
        return;
    }
    if (LoadSidecarTextures(mod.obj.parent_path() / kTextureFolder, mesh) != 0) {
        out.Info("[mods] {}/{}/{}: textured from {}/", mod.mod_name, kind.folder, mod.asset,
                          kTextureFolder);
    }

    // The atlas is built before the rewrite, as it is for a character: it
    // remaps the UVs per primitive, and the rewrite decimates and reorders
    // vertices, after which the primitive boundaries that remap needs are
    // gone.
    Image atlas;
    uint32_t atlas_cells = 0;
    const bool want_textures = larecomp::settings::model_mods_textures.Get() && !passthrough;
    if (want_textures && !mesh.images.empty()) {
        std::string atlas_error;
        if (!BuildMeshAtlas(mesh, kAtlasCell, atlas, atlas_error, &atlas_cells)) {
            out.Error("[mods] {}/{}/{}: {} -- keeping the original paint",
                               mod.mod_name, kind.folder, mod.asset, atlas_error);
            atlas = Image{};
            out.Spoil();
        } else if (!atlas_error.empty()) {
            out.Warn("[mods] {}/{}/{}: {}", mod.mod_name, kind.folder, mod.asset, atlas_error);
        }
    }

    // Where the template is read from, and where the result lands. They are
    // the same name unless the mod named a donor.
    const std::string source = mod.donor.empty() ? mod.asset : mod.donor;
    const std::string source_path = std::string(kind.archive_dir) + source + "/body_lod_0.xrsc";
    const std::string archive_path = std::string(kind.archive_dir) + mod.asset + "/body_lod_0.xrsc";
    const std::filesystem::path cache_file = cache_dir / kind.folder / (source + ".tpl");

    Rsc5Resource resource;
    if (!TemplateOf(templates, archive, cache_file, source_path, resource, error)) {
        out.Error("[mods] {}/{}/{}: {}: {}", mod.mod_name, kind.folder, mod.asset,
                           source_path, error);
        return;
    }

    // The texture pack comes first, because it decides something the
    // geometry rewrite needs: which of the wheel's materials samples a
    // texture. The wheel body ships on the one that does not.
    const std::string texture_source = std::string(kind.archive_dir) + source + "/" + source + ".xtp";
    const std::string texture_path = std::string(kind.archive_dir) + mod.asset + "/" + mod.asset + ".xtp";
    const std::filesystem::path texture_cache =
        cache_dir / kind.folder / (source + ".xtp.tpl");

    Rsc5Resource textures;
    bool have_textures = false;
    if (!atlas.empty()) {
        have_textures = TemplateOf(templates, archive, texture_cache, texture_source, textures, error);
        if (!have_textures) {
            out.Spoil();
            out.Error("[mods] {}/{}/{}: no texture pack: {}", mod.mod_name,
                               kind.folder, mod.asset, error);
        }
    }

    MeshOffset offset;
    if (kind.rim && larecomp::settings::model_mods_rim_autoalign.Get()) {
        AlignRimToAxle(mesh, offset);
        offset.align_axle = true;  // the depth half of it, done against the template
    }
    // Where the mod's image belongs, and which submesh must survive to
    // carry it. Both answers come from the texture pack, so neither can be
    // worked out until it has been read.
    bool whole_rim = false;
    bool sampled = false;
    uint32_t textured_shader = 0;
    if (have_textures && TexturePackShader(textures, textured_shader)) {
        sampled = true;
        const int32_t mode = larecomp::settings::model_mods_rim_texture_mode.Get();
        whole_rim = !kind.rim || (mode < 0 ? ImageIsOpaque(atlas, atlas_cells, kAtlasCell) : mode != 0);
        if (whole_rim) {
            offset.force_shader = static_cast<int32_t>(textured_shader);
        } else if (larecomp::settings::model_mods_rim_keep_badge.Get()) {
            // The badge survives only when the picture is a badge: over the
            // whole wheel, its quad would show the wheel's own skin on the hub.
            offset.reserve_shader = static_cast<int32_t>(textured_shader);
        }
    }
    offset.uniform_shade = !larecomp::settings::model_mods_rim_inherit_shade.Get();
    offset.shade_occlusion =
        offset.uniform_shade && larecomp::settings::model_mods_rim_shade_occlusion.Get();
    offset.band_profile =
        offset.uniform_shade && larecomp::settings::model_mods_rim_band_profile.Get();
    // The statistical guess only runs when the measurement is not: they
    // write the same lane, and the one that describes the actual mesh wins.
    offset.shade_profile = offset.uniform_shade && !offset.shade_occlusion &&
                           larecomp::settings::model_mods_rim_shade_profile.Get();
    offset.x = static_cast<float>(larecomp::settings::model_mods_rim_offset_x.Get());
    offset.yaw += static_cast<float>(larecomp::settings::model_mods_rim_yaw.Get());
    offset.pitch += static_cast<float>(larecomp::settings::model_mods_rim_pitch.Get());
    offset.roll += static_cast<float>(larecomp::settings::model_mods_rim_roll.Get());
    offset.scale = static_cast<float>(larecomp::settings::model_mods_rim_scale.Get());
    offset.decimate = !kind.rim || larecomp::settings::model_mods_decimate.Get();
    offset.submeshes = larecomp::settings::model_mods_submeshes.Get();
    offset.diagnose = larecomp::settings::model_mods_diag.Get();
    offset.grow_probe = kind.rim ? larecomp::settings::model_mods_grow_probe.Get() : 0;
    offset.grow_slack = larecomp::settings::model_mods_grow_slack.Get();

    // <asset>.overlay beside the model asks for both at once. The material
    // that takes the garage's materials samples no picture, and the one
    // that samples a picture takes no material, so the wheel is drawn
    // twice: the body on the first, then the same mesh again on the
    // textured one, whose picture is clear wherever the metal should show.
    const bool overlay =
        kind.rim && sampled && std::filesystem::exists(mod.obj.parent_path() / (mod.FileName() + ".overlay"));
    if (overlay) {
        whole_rim = false;
        offset.force_shader = -1;
        offset.reserve_shader = static_cast<int32_t>(textured_shader);
        // The garage's SPOKE A, SPOKE B and LIP: spokes, hub and outer
        // ring. Before the sizes below, since it adds vertices.
        SplitRimZones(mesh, kRimHubShare, kRimLipShare);
        // The textured material draws only the badge, a quad's worth of
        // room; the second pass borrows the body's.
        offset.lend_vertices = static_cast<uint32_t>(mesh.vertices.size());
        offset.lend_indices = static_cast<uint32_t>(mesh.indices.size());
    }
    // The first pass takes the mesh by value, so this one is still whole.
    const Mesh overlay_mesh = overlay ? mesh : Mesh{};

    RewriteStats stats;
    bool grown = false;
    uint32_t added_submeshes = 0;
    // Bone 0 explicitly: a wheel's skeleton is one bone, so there is nothing
    // to retarget onto, and asking for the automatic path would put a skinned
    // model through a landmark search that cannot describe it.
    if (!passthrough) {
        // A wheel holding more geometry than its donor gets a larger physical
        // segment. The donor's own room is tried first, so a wheel that fits
        // is built into it untouched.
        const bool may_grow = kind.rim && !overlay && !offset.decimate;
        const Rsc5Resource shipped = may_grow ? resource : Rsc5Resource{};
        bool rewritten = RewriteDrawableGeometry(resource, mesh, 0, offset, error, &stats);
        grown = may_grow && (!rewritten || stats.decimated);
        if (grown) {
            offset.grow_buffers = true;
            offset.grow_probe = 0;
            offset.grow_slack = 4096;  // the tail's own slack comes from PadResourceTail
            rewritten = false;
            // A donor with fewer submeshes than the triangles need is given more
            // of them. The dealing can still leave triangles whose vertices found
            // no room, so one more is tried after that. A donor that already has
            // more than kRimMaxSubmeshes keeps them all.
            size_t submeshes = std::clamp<size_t>((mesh.indices.size() + kDrawIndices - 1) / kDrawIndices, 1,
                                                  kRimMaxSubmeshes);
            for (; !rewritten && submeshes <= kRimMaxSubmeshes; ++submeshes) {
                resource = shipped;
                if (!AddDrawableSubmeshes(resource, offset.reserve_shader, static_cast<uint32_t>(submeshes),
                                          added_submeshes, error)) {
                    break;
                }
                if (added_submeshes != 0 && offset.slot_vertices == 0) {
                    offset.slot_vertices = OrderRimTriangles(mesh);
                }
                if (!GrowRimBlocks(resource, mesh, offset.slot_vertices, error)) break;
                offset.block_align = PhysicalBlockSize(resource);
                offset.share_blocks = offset.block_align == (4096u << kRimMaxPageShift);
                stats = RewriteStats{};
                rewritten = RewriteDrawableGeometry(resource, mesh, 0, offset, error, &stats);
            }
            if (rewritten) WidenSubmeshSpheres(resource);
        }
        if (!rewritten) {
            out.Error("[mods] {}/{}/{}: {}", mod.mod_name, kind.folder, mod.asset, error);
            return;
        }
    }
    WriteDiagnostics(cache_dir, mod.mod_name, "rim_" + mod.asset, stats);

    if (overlay && !passthrough) {
        MeshOffset layer = offset;
        layer.reserve_shader = -1;
        layer.only_shader = static_cast<int32_t>(textured_shader);
        layer.force_shader = static_cast<int32_t>(textured_shader);
        layer.inflate = 0.0004f;
        layer.lend_vertices = layer.lend_indices = 0;
        RewriteStats layer_stats;
        // A pass that fails may leave the resource half written; the wheel
        // without its picture is worth more than no wheel at all.
        const Rsc5Resource body_only = resource;
        if (!RewriteDrawableGeometry(resource, overlay_mesh, 0, layer, error, &layer_stats)) {
            out.Error("[mods] {}/{}/{}: no picture layer: {}", mod.mod_name,
                               kind.folder, mod.asset, error);
            resource = body_only;
            out.Spoil();
        } else {
            out.Info("[mods] {}/{}/{}: picture layer of {} tris on material {}{}",
                              mod.mod_name, kind.folder, mod.asset, layer_stats.triangles, textured_shader,
                              layer_stats.decimated ? ", decimated" : "");
        }
    }

    std::string rim_pad_error;
    if (!passthrough && !PadResourceTail(resource, kResourceTailSlack, rim_pad_error)) {
        out.Error("[mods] {}/{}/{}: {}", mod.mod_name, kind.folder, mod.asset, rim_pad_error);
        out.Spoil();
    }
    // A segment ending in halved blocks would leave the last buffers
    // straddling two of them.
    if (grown && !RoundPhysicalToBlock(resource, rim_pad_error)) {
        out.Error("[mods] {}/{}/{}: {}", mod.mod_name, kind.folder, mod.asset, rim_pad_error);
        return;
    }

    std::vector<uint8_t> file;
    uint32_t flag = 0;
    if (!BuildRsc5File(resource, file, flag, error)) {
        out.Error("[mods] {}/{}/{}: {}", mod.mod_name, kind.folder, mod.asset, error);
        return;
    }

    out.Add(archive_path, std::move(file), flag, resource.type);
    out.Built();

    // The paint, which is a resource of its own.
    std::string paint;
    if (have_textures) {
        TextureStats texture;
        if (!ReplaceDictionaryTexture(textures, atlas, error, &texture)) {
            out.Spoil();
            out.Error("[mods] {}/{}/{}: paint not replaced: {}", mod.mod_name,
                               kind.folder, mod.asset, error);
        } else {
            std::vector<uint8_t> texture_file;
            uint32_t texture_flag = 0;
            if (!BuildRsc5File(textures, texture_file, texture_flag, error)) {
                out.Spoil();
                out.Error("[mods] {}/{}/{}: paint not packed: {}", mod.mod_name,
                                   kind.folder, mod.asset, error);
            } else {
                out.Add(texture_path, std::move(texture_file), texture_flag, textures.type);
                paint = ", " + texture.name + " " + std::to_string(texture.width) + "x" +
                        std::to_string(texture.height) + " + " +
                        std::to_string(texture.levels) + " mip(s) replaced";
                paint += !sampled
                             ? ", but no material admits to sampling it -- it will not show"
                         : overlay ? " as a layer over the rim's materials"
                         : whole_rim ? " across the whole rim (material " +
                                           std::to_string(textured_shader) + ")"
                                     : " on the hub cap";
                if (sampled && offset.reserve_shader < 0) paint += ", badge silenced";
            }
        }
    }

    // A wheel built from a donor needs the donor's paint under its own name
    // as well, unless the mod brought an image and the block above already
    // wrote one. Without it the game asks for a texture pack that is not
    // there and the rim arrives unpainted.
    if (!mod.donor.empty() && paint.empty()) {
        Rpf3Entry entry;
        std::vector<uint8_t> raw;
        if (archive.Find(texture_source, entry) && archive.ReadFile(entry, raw)) {
            out.Add(texture_path, std::move(raw), entry.flag, entry.resource_type());
            out.Built();
            paint = ", paint copied from " + mod.donor;
        } else {
            out.Spoil();
        }
    }

    // The shade lane is reported because it is the whole of the wheel's
    // lighting and it is invisible from a screenshot: a flat lane and a
    // baked one look the same until the wheel turns. A deviation of zero
    // means the bake did not run.
    std::string shade;
    if (stats.shade_deviation >= 0.0f) {
        shade = std::format(", shade {}..{} mean {:.0f} deviation {:.0f}", stats.shade_low,
                            stats.shade_high, stats.shade_mean, stats.shade_deviation);
    } else if (offset.shade_profile) {
        shade = ", shade profiled";
    } else if (offset.uniform_shade) {
        shade = ", shade flat";
    }
    if (added_submeshes != 0) shade += std::format(", {} submesh(es) more than the donor has", added_submeshes);
    if (stats.bands) shade += std::format(", {} material band(s)", stats.bands);
    const std::string summary =
        std::format("{} tris in {} submesh(es){}{}{}", stats.triangles, stats.submeshes,
                    stats.decimated ? ", decimated" : grown ? ", grown past the donor" : "",
                    paint, shade);
    out.Info("[mods] {} -> {} {} ({})", mod.mod_name, kind.cache_tag, mod.asset, summary);
    out.Summary(summary);
}

size_t BuildRimMods(const std::vector<ModEntry>& mods, const Rpf3Reader& archive,
                    const std::filesystem::path& cache_dir, bool passthrough, Rpf3Writer& writer,
                    const WheelKind& kind) {
    // A mesh named "all" stands in for every wheel; a mesh named after one wheel
    // still wins for that wheel.
    std::vector<ModEntry> build_list;
    std::vector<const ModEntry*> wildcards;
    for (const ModEntry& mod : mods) {
        std::string stem = mod.asset;
        std::transform(stem.begin(), stem.end(), stem.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (kind.rim && stem == kEveryAsset) {
            wildcards.push_back(&mod);
        } else {
            build_list.push_back(mod);
        }
    }
    for (const ModEntry* wildcard : wildcards) {
        size_t added = 0;
        for (const char* asset : kRimAssets) {
            const bool taken = std::any_of(build_list.begin(), build_list.end(),
                                           [&](const ModEntry& e) { return e.asset == asset; });
            if (taken) continue;
            Rpf3Entry entry;
            if (!archive.Find(std::string("resources/rims/") + asset + "/body_lod_0.xrsc", entry))
                continue;
            build_list.push_back(ModEntry{asset, wildcard->obj, wildcard->mod_name});
            ++added;
        }
        LARECOMP_APP_INFO("[mods] {}: standing in for {} wheel(s)", wildcard->mod_name, added);
    }

    const bool use_cache = UseBuildCache(passthrough);
    const BuildCacheKey build_key = use_cache ? ModBuildKey(archive) : BuildCacheKey{};
    size_t from_cache = 0;
    const auto started = std::chrono::steady_clock::now();

    size_t built = 0;
    // Hundreds of wheels can take minutes the first time: without a line of
    // their own the popup stands still on the last file and looks hung.
    boot::BeginPhase("Wheels", static_cast<int>(build_list.size()));
    // The wheels are built side by side and put into the archive in the order of
    // the list. Diagnostics share their folder, so asking for them (or for the
    // packing test) builds one wheel at a time.
    const unsigned threads = passthrough || larecomp::settings::model_mods_diag.Get()
                                 ? 1u
                                 : BuildThreads(std::thread::hardware_concurrency());
    std::mutex templates;
    struct Wheel {
        BuildCacheKey key;
        bool cacheable = false;
        bool cached = false;  // an earlier start's build stands, nothing was built
        WheelRecord record;
        std::vector<std::string> read_failures;
    };
    const auto build = [&](const ModEntry& mod, Wheel& wheel) {
        std::vector<std::string>& failures = ReadFailures();
        const size_t before = failures.size();
        try {
            BuildWheel(mod, archive, cache_dir, passthrough, kind, templates, wheel.record);
        } catch (const std::exception& e) {
            // One wheel that cannot be built does not stop the others.
            wheel.record.Error("[mods] {}/{}/{}: {}", mod.mod_name, kind.folder, mod.asset, e.what());
            wheel.record.Spoil();
        }
        wheel.read_failures.assign(failures.begin() + static_cast<std::ptrdiff_t>(before), failures.end());
        failures.resize(before);
    };
    OrderedParallel(
        build_list.size(), threads,
        [&](size_t i) {
            const ModEntry& mod = build_list[i];
            Wheel wheel;
            wheel.key = build_key;
            wheel.cacheable = use_cache;
            if (wheel.cacheable) {
                std::error_code ec;
                wheel.key.Add(std::string_view(mod.asset));
                wheel.key.Add(std::string_view(mod.donor));
                wheel.key.Add(static_cast<uint64_t>(std::filesystem::exists(
                    mod.obj.parent_path() / (mod.FileName() + ".overlay"), ec)));
                if (!kind.rim) {
                    std::ifstream stretch_in(mod.obj.parent_path() / (mod.FileName() + ".stretch"));
                    wheel.key.Add(std::string(std::istreambuf_iterator<char>(stretch_in), {}));
                }
                wheel.cacheable = AddModelFiles(mod.obj, wheel.key);
            }
            CachedBuild standing;
            wheel.cached = wheel.cacheable &&
                           LoadCachedBuild(BuiltFile(cache_dir, kind.cache_tag, mod.mod_name, mod.asset),
                                           wheel.key.value(), standing);
            if (!wheel.cached) build(mod, wheel);
            return wheel;
        },
        [&](size_t i, Wheel wheel) {
            const ModEntry& mod = build_list[i];
            const ModOrigin origin(writer, mod.mod_name);
            boot::Step(mod.asset);
            CachedStep step(writer, BuiltFile(cache_dir, kind.cache_tag, mod.mod_name, mod.asset),
                            wheel.key.value(), wheel.cacheable, ReadWarning(mod.mod_name, mod.asset));
            CachedBuild cached;
            if (step.Take(cached)) {
                built += cached.count;
                ++from_cache;
                LARECOMP_APP_INFO("[mods] {} -> {} {} ({}) from cache", mod.mod_name, kind.cache_tag, mod.asset,
                                  cached.summary);
                return;
            }
            if (wheel.cached) build(mod, wheel);  // the cache file went away in between
            step.Record(built);
            for (std::string& what : wheel.read_failures) NoteReadFailure(std::move(what));
            wheel.record.Replay(writer, step, built);
        });
    if (kind.rim) built += AddUnbuiltRims(build_list, archive, kind, writer);
    boot::EndPhase();
    LARECOMP_APP_INFO("[mods] {}: {} of {} from cache, {} ms", kind.folder, from_cache, build_list.size(),
                      std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - started)
                          .count());
    return built;
}

// ---------------------------------------------------------------------------
// The rim a car config names.
//
// A CarConfig (.xcc) states its rim as a byte at +0x844: an index into the rim
// catalog, the "rims" sections of tune/vehicle/wheel_models.list and then
// wheel_models0001..0007.list, in that order (sub_8239ACA0 counts them at boot,
// sub_8239A128 fills them). A byte past the end of the catalog means "the car's
// own": sub_82390768 then builds whl_stk_<name without its first three
// characters> and looks it up by name (sub_8238F9D0), and a new car's config
// says 0xFF for exactly that, because nobody knows its index when it is written.
//
// That lookup only happens when the car is built to be driven. Buying one
// (sub_8238B6E8) copies the config into the garage as it stands, and the garage
// draws rim 255, which does not exist -- so a new BMW stood in the garage with
// no wheels at all until it had been out on the street once, and the index it
// found there is what the save then kept (0xAF in the second _98's slot). The
// catalog is fixed by the lists this archive ships, so the index is resolved
// here instead, the same way, and written into the config.

constexpr size_t kCarConfigSize = 8176;
constexpr size_t kCarConfigRim = 0x844;   // u8 index into the rim catalog
// Past 254 the index continues in two spare bytes; see hooks/rim_index.cpp.
constexpr size_t kCarConfigRimHigh = 0x842;
constexpr size_t kCarConfigRimMark = 0x843;
constexpr uint8_t kCarConfigRimMarked = 0xB1;
constexpr size_t kCarConfigName = 0x1FAD; // char[32], the vehicle's name

// A plain file out of the shipped archive. One stored compressed has bit 30 of
// its flag set and the stream length in the low thirty bits -- a raw deflate
// stream, with `size` the inflated length.
bool ReadArchiveText(const Rpf3Reader& archive, std::string_view path, std::string& out) {
    Rpf3Entry entry;
    std::vector<uint8_t> raw;
    if (!archive.Find(path, entry) || entry.is_directory() || entry.is_resource() ||
        !archive.ReadFile(entry, raw)) {
        return false;
    }
    if ((entry.flag & 0x40000000u) != 0) {
        const size_t stored = std::min<size_t>(entry.flag & 0x3FFFFFFFu, raw.size());
        std::vector<uint8_t> inflated;
        if (!InflateRaw(raw.data(), stored, entry.size, inflated)) return false;
        raw = std::move(inflated);
    }
    out.assign(raw.begin(), raw.end());
    return true;
}

namespace rim_shop = larecomp::rim_shop;

// A resource a mod ships, decompressed: an RSC5 file as an archive holds it, that
// behind a LARC wrapper, or bare segments behind the 16-byte header.
bool ReadModResource(const std::filesystem::path& path, Rsc5Resource& out, std::string& error) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const std::streamoff size = input.tellg();
    if (size <= 0 || static_cast<uint64_t>(size) > rim_shop::kMaxMovieBytes) {
        error = "cannot read garage movie or it exceeds 64 MiB";
        return false;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(raw.data()), size)) {
        error = "incomplete garage movie";
        return false;
    }
    if (raw.size() > kRsc5HeaderSize && LoadBE32(raw.data()) == kLarcMagic)
        raw.erase(raw.begin(), raw.begin() + kRsc5HeaderSize);
    if (raw.size() <= kRsc5HeaderSize || LoadBE32(raw.data()) != kRsc5Magic) {
        error = "not a resource file";
        return false;
    }
    if (!rim_shop::FitsMovie(LoadBE32(raw.data() + 8))) {
        error = "empty or oversized garage movie segments";
        return false;
    }
    if (!(LoadBE32(raw.data() + 8) & 0x40000000u)) {
        out.type = LoadBE32(raw.data() + 4);
        out.flag = LoadBE32(raw.data() + 8);
        out.virtual_size = (out.flag & 0x7FFu) << (((out.flag >> 11) & 0xFu) + 8);
        out.physical_size = ((out.flag >> 15) & 0x7FFu) << (((out.flag >> 26) & 0xFu) + 8);
        if (raw.size() != kRsc5HeaderSize + size_t(out.virtual_size) + out.physical_size) {
            error = "its size is not the one its header gives";
            return false;
        }
        out.data.assign(raw.begin() + kRsc5HeaderSize, raw.end());
        return true;
    }
    size_t payload_offset = 0, payload_size = 0;
    if (!ParseRsc5Header(raw, out, payload_offset, payload_size, error)) return false;
    const size_t total = static_cast<size_t>(out.virtual_size) + out.physical_size;
    if (!LzxDecompress(raw.data() + payload_offset, payload_size, out.data, total)) {
        error = "LZX decompression failed";
        return false;
    }
    return true;
}

// Gives every brand that has a picture a logo of its own in the garage movie and
// the number the shop draws it by. The movie is rebuilt from the player's own
// copy, so a mod carries only its picture. A mod that ships the whole movie
// under files/ keeps it as it is, and the brands keep the numbers they asked for.
void AddRimShopLogos(const Rpf3Reader& archive, const std::vector<RawFile>& raw_files,
                     const std::vector<std::string>& catalog,
                     std::vector<larecomp::rim_shop::Brand>& brands, Rpf3Writer& writer,
                     std::vector<std::string>& taken_paths,
                     std::vector<std::filesystem::path>& taken_sources) {
    const char* path = larecomp::rim_shop::kShopMoviePath;
    std::vector<Image> pictures;
    std::vector<larecomp::rim_shop::Brand*> owners;
    std::vector<std::string> origins;
    for (larecomp::rim_shop::Brand& brand : brands) {
        // A brand with no wheel in the catalog gets no tab.
        if (brand.logo.empty() ||
            std::none_of(brand.wheels.begin(), brand.wheels.end(), [&](const auto& wheel) {
                return std::find(catalog.begin(), catalog.end(), wheel.name) != catalog.end();
            }))
            continue;
        std::ifstream input(brand.logo, std::ios::binary);
        const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input),
                                         std::istreambuf_iterator<char>()};
        Image picture;
        int width = 0, height = 0;
        picture.rgba = DecodeImageRGBA(bytes.data(), bytes.size(), width, height);
        picture.width = static_cast<uint32_t>(width);
        picture.height = static_cast<uint32_t>(height);
        if (picture.empty()) {
            LARECOMP_APP_ERROR("[mods] rim shop: {}: logo of {} could not be decoded, the original stays",
                               brand.mod_name, brand.id);
            continue;
        }
        if (!rules::LogoFits(picture.width, picture.height)) {
            LARECOMP_APP_ERROR("[mods] rim shop: {}: logo of {}: {} is {}x{}. Make it {} pixels or "
                               "less on each side", brand.mod_name, brand.id,
                               brand.logo.filename().string(), picture.width, picture.height,
                               rules::kLogoSide);
            continue;
        }
        pictures.push_back(std::move(picture));
        owners.push_back(&brand);
        origins.push_back("mod:" + brand.mod_name);
    }
    if (pictures.empty()) return;

    // The logos go over a mod's own copy of the garage when one ships it.
    const auto own = std::find_if(raw_files.begin(), raw_files.end(), [&](const RawFile& file) {
        return EqualsNoCase(file.archive_path, path);
    });
    Rsc5Resource movie;
    std::vector<uint32_t> frames;
    std::vector<uint8_t> file;
    uint32_t flag = 0;
    std::string error;
    const bool have_movie = own == raw_files.end() ? ExtractTemplate(archive, path, movie, error)
                                                   : ReadModResource(own->source, movie, error);
    if (!have_movie || !AddMovieLogos(movie, pictures, frames, error) ||
        !BuildRsc5File(movie, file, flag, error)) {
        LARECOMP_APP_ERROR("[mods] rim shop: {} of {}: {}, no logo added to it", path,
                           own == raw_files.end() ? "the game" : own->mod_name, error);
        return;
    }
    if (own != raw_files.end()) {
        LARECOMP_APP_INFO("[mods] rim shop: the logos go over the {} of {}", path, own->mod_name);
        const auto more = RawOrigins(*own);
        origins.insert(origins.end(), more.begin(), more.end());
    }
    for (size_t i = 0; i < owners.size(); ++i) {
        owners[i]->manufacturer = frames[i];
        LARECOMP_APP_INFO("[mods] rim shop: {}: logo of {} added as number {}",
                          owners[i]->mod_name, owners[i]->id, frames[i]);
    }
    const ModOrigin origin(writer, std::move(origins));
    writer.Add(path, std::move(file), flag, movie.type);
    taken_paths.emplace_back(path);
    taken_sources.push_back(own == raw_files.end() ? owners.back()->logo : own->source);
}

// The tables only mods ship, ui/mc4stringtable_0004..0008, often leave the
// Portuguese block empty, and one such table keeps pt from being offered. It
// gets the English text, in a copy under the cache that `source` is changed to;
// the mod's own file stays as it is. The shipped tables are left alone: pt is
// offered only when a translation fills those. `key` is the lowercased path.
void FillModTablePortuguese(const std::filesystem::path& cache_dir, const std::string& key,
                            const std::string& mod_name, std::filesystem::path& source) {
    constexpr std::string_view kPrefix = "ui/mc4stringtable_000";
    constexpr std::string_view kSuffix = ".strtbl";
    if (key.size() != kPrefix.size() + 1 + kSuffix.size() || !key.starts_with(kPrefix) ||
        !key.ends_with(kSuffix) || key[kPrefix.size()] < '4' || key[kPrefix.size()] > '8')
        return;

    merge::Bytes table;
    {
        std::ifstream input(source, std::ios::binary);
        if (!input) return;  // the caller reports it
        table.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }
    merge::Bytes filled;
    std::string error;
    if (!merge::FillEmptyPortuguese(table, filled, error)) {
        if (!error.empty())
            LARECOMP_APP_WARN("[mods] {}/files/{}: {}", mod_name, key, error);
        return;
    }

    const std::filesystem::path folder = cache_dir / "strtbl";
    const std::filesystem::path copy = folder / std::filesystem::path(key).filename();
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    std::ofstream output(copy, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(filled.data()),
                 static_cast<std::streamsize>(filled.size()));
    output.close();
    if (!output) {
        LARECOMP_APP_WARN("[mods] {}/files/{}: cannot write {}", mod_name, key, copy.string());
        return;
    }
    source = copy;
    LARECOMP_APP_INFO("[mods] {}: {} has no Portuguese text, the English text stands in",
                      mod_name, key);
}

using RimRenames = std::map<std::string, std::map<std::string, std::string>>;

// The brands of every mod's rim_shop.txt, each wheel under the name it goes in by.
std::vector<rim_shop::Brand> ReadRimShops(const std::filesystem::path& models_dir,
                                          const RimRenames& renames,
                                          const std::set<std::string>& left_out,
                                          std::vector<std::string>& errors) {
    std::error_code ec;
    std::vector<std::filesystem::path> shops;
    for (const auto& mod_dir : std::filesystem::directory_iterator(models_dir, ec)) {
        if (ec) break;
        if (!mod_dir.is_directory()) continue;
        if (IsReservedModFolder(mod_dir.path().filename().string())) continue;
        if (left_out.contains(mod_dir.path().filename().string())) continue;
        std::error_code file_ec;
        const std::filesystem::path shop = mod_dir.path() / rim_shop::kShopFile;
        if (std::filesystem::is_regular_file(shop, file_ec)) shops.push_back(shop);
    }
    // The directory order is the file system's; the tabs keep the mods' names'.
    std::sort(shops.begin(), shops.end(), [](const auto& a, const auto& b) {
        return rules::NameLess(a.parent_path().filename().string(),
                               b.parent_path().filename().string());
    });

    std::vector<rim_shop::Brand> brands;
    for (const std::filesystem::path& shop : shops) {
        const std::string mod_name = shop.parent_path().filename().string();
        const size_t first = brands.size();
        rim_shop::Parse(shop, mod_name, brands, errors);
        const auto renamed = renames.find(mod_name);
        if (renamed == renames.end()) continue;
        for (size_t i = first; i < brands.size(); ++i)
            for (rim_shop::Wheel& wheel : brands[i].wheels)
                if (const auto to = renamed->second.find(wheel.name); to != renamed->second.end())
                    wheel.name = to->second;
    }
    return brands;
}

// Writes the shop files with every mod's rim_shop.txt added; see rim_shop.h.
void AddRimShop(std::vector<rim_shop::Brand>& brands, std::vector<std::string>& errors,
                const Rpf3Reader& archive, const std::vector<RawFile>& raw_files,
                const std::vector<std::string>& catalog, Rpf3Writer& writer,
                std::vector<std::string>& taken_paths,
                std::vector<std::filesystem::path>& taken_sources) {
    if (brands.empty()) return;
    const char* paths[2] = {rim_shop::kShopMenuPath, rim_shop::kShopTabsPath};
    std::string texts[2];
    std::filesystem::path sources[2];
    std::string owners[2] = {"the game", "the game"};
    for (int i = 0; i < 2; ++i) {
        const RawFile* own = nullptr;
        for (const RawFile& file : raw_files) {
            if (EqualsNoCase(file.archive_path, paths[i])) {
                own = &file;
                break;
            }
        }
        if (own) {
            std::ifstream input(own->source, std::ios::binary);
            texts[i].assign(std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>());
            sources[i] = own->source;
            owners[i] = own->mod_name;
        } else if (!ReadArchiveText(archive, paths[i], texts[i])) {
            LARECOMP_APP_ERROR("[mods] rim shop: cannot read {}", paths[i]);
            return;
        }
    }

    // Before the tabs, which name each logo by its number.
    AddRimShopLogos(archive, raw_files, catalog, brands, writer, taken_paths, taken_sources);

    const size_t listed = rim_shop::Merge(brands, catalog, texts[0], texts[1], errors);
    for (const std::string& error : errors) LARECOMP_APP_ERROR("[mods] rim shop: {}", error);
    if (listed == 0) return;

    std::vector<std::string> origins;
    for (const auto& brand : brands) {
        if (std::any_of(brand.wheels.begin(), brand.wheels.end(), [&](const auto& wheel) {
                return std::find(catalog.begin(), catalog.end(), wheel.name) != catalog.end();
            })) origins.push_back("mod:" + brand.mod_name);
    }
    for (int i = 0; i < 2; ++i) {
        std::string key = paths[i];
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::vector<uint8_t> data(texts[i].begin(), texts[i].end());
        const uint32_t size = static_cast<uint32_t>(data.size());
        auto file_origins = origins;
        for (const RawFile& raw : raw_files) {
            if (EqualsNoCase(raw.archive_path, paths[i])) {
                auto source_origins = RawOrigins(raw);
                file_origins.insert(file_origins.end(), source_origins.begin(), source_origins.end());
                break;
            }
        }
        const ModOrigin origin(writer, std::move(file_origins));
        writer.Add(paths[i], std::move(data), size, 0);
        taken_paths.push_back(std::move(key));
        taken_sources.push_back(sources[i]);
    }
    LARECOMP_APP_INFO("[mods] rim shop: {} brand(s), {} wheel(s) added, longest list {}; "
                      "brands over the copy of {}, tabs over the copy of {}",
                      brands.size(), listed, rim_shop::Rows(), owners[0], owners[1]);
}

// The mod's file laid over every content version of it, first to last. False,
// with the reason logged, when it cannot be merged: the mod's own copy goes in.
bool MergeWithContent(const Rpf3Reader* stock_archive, const std::string& mod_name,
                      const std::string& archive_path, const std::filesystem::path& source,
                      const std::vector<DlcContent::Version>& content,
                      std::vector<uint8_t>& out) {
    const merge::Kind kind = merge::KindOf(archive_path);
    if (kind == merge::Kind::kNone) {
        LARECOMP_APP_WARN("[mods] {}: {} is also in content '{}'; no merge for this kind of file, "
                          "the mod's copy replaces it", mod_name, archive_path,
                          content.back().package);
        return false;
    }

    std::vector<uint8_t> stock;
    bool have_stock = false;
    Rpf3Entry entry;
    if (stock_archive && stock_archive->Find(archive_path, entry))
        have_stock = stock_archive->ReadPlainFile(entry, stock);

    std::ifstream input(source, std::ios::binary);
    const std::vector<uint8_t> mine{std::istreambuf_iterator<char>(input),
                                    std::istreambuf_iterator<char>()};

    const auto lay = [&](const std::vector<uint8_t>& under, const std::vector<uint8_t>& over,
                         std::vector<uint8_t>& result, std::string& error) {
        return merge::Merge(kind, have_stock ? &stock : nullptr, under, over, result, error);
    };

    // Content over content first, then the mod over the result.
    std::vector<uint8_t> below = content.front().data;
    std::string error;
    for (size_t i = 1; i < content.size(); ++i) {
        std::vector<uint8_t> next;
        if (!lay(below, content[i].data, next, error)) {
            LARECOMP_APP_ERROR("[mods] {}: cannot merge content '{}': {}", archive_path,
                               content[i].package, error);
            return false;
        }
        below = std::move(next);
    }
    if (!lay(below, mine, out, error)) {
        LARECOMP_APP_ERROR("[mods] {}: cannot merge {} with the content's copy: {}; the mod's copy "
                           "replaces it", mod_name, archive_path, error);
        return false;
    }
    LARECOMP_APP_INFO("[mods] {}: {} merged with {} content package(s) ({} bytes)", mod_name,
                      archive_path, content.size(), out.size());
    return true;
}

// Stores a catalog index under 0xFFFF in a config: one byte under 255, the
// marked spare bytes past it (hooks/rim_index.cpp).
void WriteConfigRim(std::vector<uint8_t>& config, size_t index) {
    const bool extended = index >= 0xFF;
    config[kCarConfigRimHigh] = extended ? static_cast<uint8_t>(index >> 8) : 0;
    config[kCarConfigRimMark] = extended ? kCarConfigRimMarked : 0;
    config[kCarConfigRim] = static_cast<uint8_t>(index);
}

}  // namespace

// Writes the catalog index of the car's own rim into a config that asks for it
// by name. Returns the index written, or -1 when the config names a rim of its
// own or the rim is not in the catalog.
int ResolveConfigRim(std::vector<uint8_t>& config, const std::vector<std::string>& catalog) {
    if (config.size() != kCarConfigSize || catalog.empty()) return -1;
    if (config[kCarConfigRimMark] == kCarConfigRimMarked) return -1;
    const uint8_t asked = config[kCarConfigRim];
    if (asked != 0xFF && asked < catalog.size()) return -1;

    const char* name = reinterpret_cast<const char*>(config.data() + kCarConfigName);
    const std::string car(name, strnlen(name, 32));
    if (car.empty()) return -1;

    const auto it = std::find(catalog.begin(), catalog.end(), rules::StockRimName(car));
    if (it == catalog.end()) return -1;
    const size_t index = static_cast<size_t>(it - catalog.begin());
    if (index >= 0xFFFF) return -1;
    WriteConfigRim(config, index);
    return static_cast<int>(index);
}

namespace {

// The catalog each mod was made against, for the car configs it ships: the
// eight lists as the game reads them with that mod alone installed -- its own
// copy of a list, else the content's, else the shipped one -- each name once,
// as the game numbers them (sub_8239A128 skips a name it already has).
class NativeRimCatalogs {
 public:
    // Before CombineWheelLists and PlanRimCatalog point the raw files at their
    // rewritten lists: what is read here is what each mod itself shipped.
    NativeRimCatalogs(const std::filesystem::path& source_archive,
                      const std::vector<RawFile>& raw_files, RimRenames renames)
        : source_archive_(source_archive), renames_(std::move(renames)) {
        for (const RawFile& file : raw_files) {
            for (size_t list = 0; list < kLists; ++list) {
                if (!EqualsNoCase(file.archive_path, PathOf(list))) continue;
                std::ifstream input(file.source, std::ios::binary);
                own_[file.mod_name][list] = merge::Bytes(std::istreambuf_iterator<char>(input),
                                                         std::istreambuf_iterator<char>());
            }
        }
    }

    const std::vector<std::string>& For(const std::string& mod_name) {
        const auto cached = catalogs_.find(mod_name);
        if (cached != catalogs_.end()) return cached->second;
        if (!base_read_) ReadBase();
        const auto own = own_.find(mod_name);
        std::vector<std::string> catalog;
        std::set<std::string> seen;
        for (size_t list = 0; list < kLists; ++list) {
            const merge::Bytes* text = &base_[list];
            if (own != own_.end()) {
                const auto mine = own->second.find(list);
                if (mine != own->second.end()) text = &mine->second;
            }
            for (std::string& rim : merge::RimNames(*text))
                if (seen.insert(rim).second) catalog.push_back(std::move(rim));
        }
        if (const auto renamed = renames_.find(mod_name); renamed != renames_.end())
            for (std::string& rim : catalog)
                if (const auto to = renamed->second.find(rim); to != renamed->second.end())
                    rim = to->second;
        return catalogs_.emplace(mod_name, std::move(catalog)).first->second;
    }

 private:
    static constexpr size_t kLists = 8;

    static std::string PathOf(size_t list) {
        return list == 0 ? std::string("tune/vehicle/wheel_models.list")
                         : std::format("tune/vehicle/wheel_models{:04d}.list", list);
    }

    void ReadBase() {
        base_read_ = true;
        Rpf3Reader stock;
        const bool stock_open = stock.Open(source_archive_);
        for (size_t list = 0; list < kLists; ++list) {
            std::vector<DlcContent::Version> content = InstalledDlc().Versions(PathOf(list));
            std::string text;
            if (!content.empty()) {
                base_[list] = std::move(content.back().data);
            } else if (stock_open && ReadArchiveText(stock, PathOf(list), text)) {
                base_[list].assign(text.begin(), text.end());
            }
        }
    }

    std::filesystem::path source_archive_;
    RimRenames renames_;
    std::map<std::string, std::map<size_t, merge::Bytes>> own_;
    std::array<merge::Bytes, kLists> base_;
    bool base_read_ = false;
    std::map<std::string, std::vector<std::string>> catalogs_;
};

// Follows the rim a mod's config names by position to where that rim is in
// the catalog the game will build (merge::MoveRimIndex): a mod installed after
// the rim order was kept, or sharing a list with another mod, has its rims
// further down than its author had them, and the number in the config then
// named another mod's wheel. A rim it cannot follow becomes the car's own, by
// name, which ResolveConfigRim resolves next. Returns whether the config
// changed; `from` and `to` are the index asked for and the one written.
bool MoveConfigRim(std::vector<uint8_t>& config, const std::vector<std::string>& native,
                   const std::vector<std::string>& catalog, uint32_t& from, uint32_t& to) {
    if (config.size() != kCarConfigSize || native.empty() || catalog.empty()) return false;
    if (config[kCarConfigRimMark] == kCarConfigRimMarked) return false;  // ours already
    from = config[kCarConfigRim];
    if (from == 0xFF) return false;  // by name already
    to = merge::MoveRimIndex(native, catalog, from);
    if (to == from) return false;
    if (to == merge::kRimByName || to >= 0xFFFF) {
        to = merge::kRimByName;
        config[kCarConfigRim] = 0xFF;
        return true;
    }
    WriteConfigRim(config, to);
    return true;
}

// The game reads eight wheel lists, and two mods can pick the same file name.
// Only one copy of a path can ship, so what the later ones add is moved to the
// end of the last list, where it renumbers nothing. So is what a list past the
// eighth names, and every wheel of `rims` that no list does: the game only finds
// a wheel by its place in the catalog.
void CombineWheelLists(const std::filesystem::path& source_archive,
                       const std::filesystem::path& cache_dir,
                       const std::vector<std::string>& rims, std::vector<RawFile>& raw_files) {
    constexpr size_t kLists = 8;
    const auto path_of = [](size_t list) {
        return list == 0 ? std::string("tune/vehicle/wheel_models.list")
                         : std::format("tune/vehicle/wheel_models{:04d}.list", list);
    };
    const auto same_path = [](const std::string& a, const std::string& b) {
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) ==
                          std::tolower(static_cast<unsigned char>(y));
               });
    };
    const auto read = [](const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return merge::Bytes(std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>());
    };

    std::array<std::vector<size_t>, kLists> shipped;  // indices into raw_files
    bool clash = false;
    for (size_t i = 0; i < raw_files.size(); ++i) {
        for (size_t list = 0; list < kLists; ++list) {
            if (!same_path(raw_files[i].archive_path, path_of(list))) continue;
            shipped[list].push_back(i);
            clash = clash || shipped[list].size() > 1;
        }
    }
    std::vector<size_t> unread;
    for (size_t i = 0; i < raw_files.size(); ++i) {
        std::string path = raw_files[i].archive_path;
        std::transform(path.begin(), path.end(), path.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        constexpr std::string_view kPrefix = "tune/vehicle/wheel_models", kSuffix = ".list";
        if (path.size() != kPrefix.size() + 4 + kSuffix.size() || !path.starts_with(kPrefix) ||
            !path.ends_with(kSuffix))
            continue;
        const std::string number = path.substr(kPrefix.size(), 4);
        if (std::all_of(number.begin(), number.end(),
                        [](unsigned char c) { return std::isdigit(c) != 0; }) &&
            std::stoul(number) >= kLists)
            unread.push_back(i);
    }
    if (!clash && unread.empty() && rims.empty()) return;

    // Each list as the game would get it: the first mod's copy, else the
    // content's, else the shipped one.
    Rpf3Reader stock;
    const bool stock_open = stock.Open(source_archive);
    std::vector<merge::Bytes> catalog(kLists);
    for (size_t list = 0; list < kLists; ++list) {
        if (!shipped[list].empty()) {
            catalog[list] = read(raw_files[shipped[list].front()].source);
            continue;
        }
        std::vector<DlcContent::Version> content = InstalledDlc().Versions(path_of(list));
        std::string text;
        if (!content.empty()) {
            catalog[list] = std::move(content.back().data);
        } else if (stock_open && ReadArchiveText(stock, path_of(list), text)) {
            catalog[list].assign(text.begin(), text.end());
        }
    }

    merge::Bytes tail = catalog.back();
    size_t total = 0;
    std::vector<size_t> dropped;
    std::vector<std::string> merged_origins;
    for (size_t list = 0; list < kLists; ++list) {
        for (size_t n = 1; n < shipped[list].size(); ++n) {
            const RawFile& file = raw_files[shipped[list][n]];
            size_t added = 0;
            std::string error;
            if (!merge::AppendWheelEntries(catalog, read(file.source), tail, added, error)) {
                LARECOMP_APP_ERROR("[mods] {}/files/{}: {}, left out", file.mod_name,
                                   file.archive_path, error);
            } else {
                LARECOMP_APP_INFO("[mods] {}/files/{}: also shipped by {}; {} new name(s) added "
                                  "at the end of the catalog",
                                  file.mod_name, file.archive_path,
                                  raw_files[shipped[list].front()].mod_name, added);
                total += added;
                if (added) {
                    auto origins = RawOrigins(file);
                    merged_origins.insert(merged_origins.end(), origins.begin(), origins.end());
                }
            }
            dropped.push_back(shipped[list][n]);
        }
    }
    for (const size_t index : unread) {
        const RawFile& file = raw_files[index];
        size_t added = 0;
        std::string error;
        if (!merge::AppendWheelEntries(catalog, read(file.source), tail, added, error)) {
            LARECOMP_APP_ERROR("[mods] {}/files/{}: {}, left out", file.mod_name,
                               file.archive_path, error);
        } else {
            LARECOMP_APP_INFO("[mods] {}/files/{}: the game reads no list of that number; {} new "
                              "name(s) added at the end of the catalog",
                              file.mod_name, file.archive_path, added);
            total += added;
            if (added) {
                auto origins = RawOrigins(file);
                merged_origins.insert(merged_origins.end(), origins.begin(), origins.end());
            }
        }
        dropped.push_back(index);
    }
    if (!rims.empty()) {
        std::string text = "tires\n{\n}\nrims\n{\n";
        for (const std::string& rim : rims) text.append(rim).append("\n");
        text += "}\nbrakes\n{\n}\n";
        size_t added = 0;
        std::string error;
        if (!merge::AppendWheelEntries(catalog, merge::Bytes(text.begin(), text.end()), tail,
                                       added, error)) {
            LARECOMP_APP_ERROR("[mods] wheels no list names: {}", error);
        } else if (added != 0) {
            LARECOMP_APP_INFO("[mods] {} wheel(s) no wheel list names added at the end of the "
                              "catalog", added);
            total += added;
        }
    }
    if (total == 0 && dropped.empty()) return;

    std::filesystem::path combined;
    if (total != 0) {
        combined = cache_dir / "wheel_lists" / "wheel_models0007.list";
        std::error_code ec;
        std::filesystem::create_directories(combined.parent_path(), ec);
        if (read(combined) != tail) {
            std::ofstream output(combined, std::ios::binary | std::ios::trunc);
            output.write(reinterpret_cast<const char*>(tail.data()),
                         static_cast<std::streamsize>(tail.size()));
            if (!output.flush()) {
                LARECOMP_APP_ERROR("[mods] cannot write {}", combined.string());
                combined.clear();
            }
        }
    }
    if (!combined.empty()) {
        if (!shipped.back().empty()) {
            RawFile& file = raw_files[shipped.back().front()];
            auto origins = RawOrigins(file);
            origins.insert(origins.end(), merged_origins.begin(), merged_origins.end());
            file.origins = std::move(origins);
            file.source = combined;
        }
    }
    std::sort(dropped.rbegin(), dropped.rend());
    const bool append = !combined.empty() && shipped.back().empty();
    for (const size_t index : dropped)
        raw_files.erase(raw_files.begin() + static_cast<std::ptrdiff_t>(index));
    if (append)
        raw_files.push_back(RawFile{path_of(kLists - 1), combined, "wheel lists", std::move(merged_origins), true});
}

// ---------------------------------------------------------------------------
// The rim catalog's order across mod changes.
//
// A car keeps its rim as a position in the catalog (CarConfig+0x844, see
// hooks/rim_index.cpp), and the game numbers the rims as it reads the eight
// lists, each name once. A mod taking an earlier list, or losing a list name to
// another, used to move every rim after it, and saved cars changed wheels. The
// order of the first run with mods is kept in models/rim_order.txt; a rim new
// to it goes last. When the order the game would read differs from the one
// kept, the first list ships with every rim in the kept order and the other
// lists with an empty rims block, their tires and brakes as they were.
//
// A rim no longer installed keeps its place, so the rims after it keep theirs
// and it comes back to it when reinstalled. In the middle of the catalog the
// place is filled with a copy of the game's own placeholder wheel under the
// missing name; at the end the catalog stops before it, and a car that wore it
// gets its own rim back. Deleting the file renumbers from the lists as they
// are, as before.

constexpr const char* kRimOrderFile = "rim_order.txt";
constexpr const char* kStandInRim = "whl_am_placeholder";

struct RimPlan {
    std::vector<std::string> catalog;    // the catalog as the game will build it
    std::vector<std::string> stand_ins;  // names in it with no wheel installed
};

std::string RimResourcePath(const std::string& rim) {
    return "resources/rims/" + rim + "/body_lod_0.xrsc";
}

std::vector<std::string> ReadRimOrder(const std::filesystem::path& file) {
    std::vector<std::string> names;
    std::ifstream input(file);
    for (std::string line; std::getline(input, line);) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back())))
            line.pop_back();
        if (line.empty() || line.front() == '#') continue;
        names.push_back(std::move(line));
    }
    return names;
}

rules::RimOwners ReadRimOwners(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary);
    return rules::ParseRimOwners(std::string(std::istreambuf_iterator<char>(input),
                                             std::istreambuf_iterator<char>()));
}

// `now` are the owners after this run; see rules::KeptRimOwners.
void WriteRimOrder(const std::filesystem::path& file, const std::vector<std::string>& names,
                   const rules::RimOwners& now) {
    const rules::RimOwners held = ReadRimOwners(file);
    const rules::RimOwners owners = rules::KeptRimOwners(now, held);
    if (ReadRimOrder(file) == names && owners == held && std::filesystem::exists(file)) return;
    const std::string text = rules::FormatRimOrder(names, owners);
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!output.flush()) LARECOMP_APP_ERROR("[mods] rim order: cannot write {}", file.string());
}

// Writes `data` to `file` unless it already holds it. False when it cannot.
bool WriteIfDifferent(const std::filesystem::path& file, const merge::Bytes& data) {
    {
        std::ifstream input(file, std::ios::binary);
        if (input && merge::Bytes{std::istreambuf_iterator<char>(input),
                                  std::istreambuf_iterator<char>()} == data)
            return true;
    }
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(data.data()),
                 static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(output.flush());
}

// Whether a wheel of the rims/ folder is a new one for the catalog, rather than
// a stand-in for every wheel, one the game ships, or a car's own, which the game
// asks for by name.
bool AddsRim(const Rpf3Reader& stock, const std::string& rim) {
    Rpf3Entry entry;
    return !EqualsNoCase(rim, kEveryAsset) && !EqualsNoCase(rim.substr(0, 8), "whl_stk_") &&
           !stock.Find(RimResourcePath(rim), entry);
}

// Whether a new wheel gets a place in the catalog: its name can be written into
// a wheel list, and there is a wheel of the game to build it from.
bool ListableRim(const Rpf3Reader& stock, const ModEntry& rim) {
    Rpf3Entry entry;
    return AddsRim(stock, rim.asset) && rules::CatalogName(rim.asset) &&
           stock.Find(RimResourcePath(rim.donor.empty() ? rim.asset : rim.donor), entry);
}

// The wheels that a mod's own wheel lists name.
std::vector<std::string> OwnListedRims(const std::string& mod_name,
                                       const std::vector<RawFile>& raw_files) {
    std::vector<std::string> names;
    for (const RawFile& file : raw_files) {
        if (file.mod_name != mod_name || !rules::IsWheelList(file.archive_path)) continue;
        std::ifstream input(file.source, std::ios::binary);
        for (std::string& rim : merge::RimNames(merge::Bytes(std::istreambuf_iterator<char>(input),
                                                            std::istreambuf_iterator<char>())))
            names.push_back(std::move(rim));
    }
    return names;
}

// Gives the wheels of mods that picked the same name one name each; see
// rules::SeparateRepeated. A wheel the game ships is being replaced, not added,
// and a car's own wheel is asked for by name: both keep theirs.
RimRenames SeparateRepeatedRims(const Rpf3Reader& stock,
                                const std::filesystem::path& order_file,
                                std::vector<ModEntry>& rims, rules::RimOwners& owners) {
    const auto read = [](const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return merge::Bytes(std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>());
    };
    owners = ReadRimOwners(order_file);
    return rules::SeparateRepeated(
        rims, ReadRimOrder(order_file), owners,
        [&](const ModEntry& rim) { return ListableRim(stock, rim); },
        // A catalog name is at most 31 characters.
        [](const ModEntry& rim) {
            return std::format("{}_{:04x}", rim.asset.substr(0, 26),
                               RageHash(rim.mod_name) & 0xFFFF);
        },
        [&](const ModEntry& a, const ModEntry& b) {
            return a.donor == b.donor && read(a.obj) == read(b.obj);
        },
        [](rules::Repeated what, const ModEntry& rim, const std::string& first,
           const std::string& own) {
            if (what == rules::Repeated::kSameWheel) {
                LARECOMP_APP_INFO("[mods] {}: {} is the same wheel as in {}, used once",
                                  rim.mod_name, rim.asset, first);
            } else if (what == rules::Repeated::kNoFreeName) {
                LARECOMP_APP_ERROR("[mods] {}: {} has no free name, left out", rim.mod_name,
                                   rim.asset);
            } else {
                LARECOMP_APP_INFO("[mods] {}: {} goes in as {}, the name is another mod's",
                                  rim.mod_name, rim.asset, own);
            }
        });
}

std::string VehicleListPath(int list) {
    return list == 0 ? std::string("tune/vehicle/vehicle.lst")
                     : std::format("tune/vehicle/vehicle{:04d}.lst", list);
}

// The cars the game and its content packages list, lowercased.
std::set<std::string> ShippedVehicles(const Rpf3Reader& stock) {
    std::string error;
    std::set<std::string> shipped;
    for (int list = 0; list <= merge::kLastVehicleList; ++list) {
        Rpf3Entry entry;
        merge::Bytes data;
        std::vector<std::string> names;
        if (stock.Find(VehicleListPath(list), entry) && stock.ReadPlainFile(entry, data) &&
            merge::VehicleNames(data, names, error))
            shipped.insert(names.begin(), names.end());
        for (const DlcContent::Version& version : InstalledDlc().Versions(VehicleListPath(list)))
            if (merge::VehicleNames(version.data, names, error))
                shipped.insert(names.begin(), names.end());
    }
    return shipped;
}

// A vehicle list can name a car whose own mod is not installed, or whose body was
// refused or failed to build. The showroom sells it all the same, and the game
// then waits for its body_lod_0 for good (sub_82372C20 never leaves state 0), on
// a loading screen with no way out. Such a car is taken out of the list. Runs on
// the finished archive, when it is known which bodies are really there.
void HideCarsWithoutModel(const Rpf3Reader& stock, const std::vector<RawFile>& raw_files,
                          Rpf3Writer& writer) {
    std::set<std::string> shipped;
    bool shipped_read = false;
    for (int list = 0; list <= merge::kLastVehicleList; ++list) {
        const std::string path = VehicleListPath(list);
        merge::Bytes data, kept;
        if (!writer.Read(path, data)) continue;
        if (!shipped_read) shipped = ShippedVehicles(stock);
        shipped_read = true;

        const auto has_model = [&](const std::string& car) {
            const std::string body = "resources/vehicle/" + car + "/body_lod_0.xrsc";
            Rpf3Entry entry;
            return shipped.contains(car) || writer.Has(body) || InstalledDlc().Has(body) ||
                   (stock.Find(body, entry) && !entry.is_directory());
        };
        std::vector<std::string> removed;
        std::string error;
        if (!merge::KeepVehicles(data, has_model, kept, removed, error)) {
            LARECOMP_APP_WARN("[mods] {}: {}; not checked for cars without a model", path, error);
            continue;
        }
        if (removed.empty()) continue;

        std::string sources;
        for (const RawFile& file : raw_files) {
            if (!EqualsNoCase(file.archive_path, path)) continue;
            for (const std::string& source : RawOrigins(file))
                sources += (sources.empty() ? "" : ", ") + source;
        }
        for (const std::string& car : removed) {
            LARECOMP_APP_WARN("[mods] {}: {} has no model installed, taken out of the showroom "
                              "(list from {})", path, car, sources);
        }
        // An archive without the list leaves the game its own copy, if it has one.
        if (kept.empty()) {
            writer.Remove(path);
        } else {
            const uint32_t size = static_cast<uint32_t>(kept.size());
            writer.Replace(path, std::move(kept), size);
        }
    }
}

// Plan all nine lists together before publishing any of them. A maker in an
// earlier file can be needed even if all that file's cars were duplicates.
void PrepareVehicleLists(const Rpf3Reader& stock, const std::filesystem::path& cache_dir,
                         const std::vector<VehicleMod>& vehicles, std::vector<RawFile>& raw_files) {
    std::vector<merge::VehicleInput> mods;
    std::vector<RawFile> sources;
    size_t remaining = 16 * merge::kMaxVehicleListBytes;
    std::erase_if(raw_files, [&](RawFile& file) {
        const int n = merge::VehicleListNumber(file.archive_path);
        if (n < 0) return false;
        std::error_code ec;
        const auto size = std::filesystem::file_size(file.source, ec);
        if (!ec && size && size <= merge::kMaxVehicleListBytes && size <= remaining) {
            merge::Bytes bytes(size);
            std::ifstream input(file.source, std::ios::binary);
            if (input.read(reinterpret_cast<char*>(bytes.data()), size)) {
                remaining -= size;
                mods.push_back({n, std::move(bytes), {}});
                sources.push_back(std::move(file));
                return true;
            }
        }
        LARECOMP_APP_WARN("[mods] {}/files/{}: unreadable or too large, skipped",
                          file.mod_name, file.archive_path);
        return true;
    });
    if (mods.empty()) return;

    merge::VehicleLists game, output;
    std::string error;
    for (int n = 0; n <= merge::kLastVehicleList; ++n) {
        const auto path = VehicleListPath(n);
        Rpf3Entry entry;
        merge::Bytes disc;
        const auto content = InstalledDlc().Versions(path);
        if ((stock.Find(path, entry) && !stock.ReadPlainFile(entry, disc)) ||
            (content.empty() && (InstalledDlc().Has(path) || (n <= 2 && disc.empty())))) {
            LARECOMP_APP_ERROR("[mods] cannot read {}, keeping the game's vehicle lists", path);
            return;
        }
        game[n] = disc;
        for (const auto& version : content) {
            merge::Bytes next;
            if (!merge::MergeVehicleList(&disc, game[n], version.data, next, error)) {
                LARECOMP_APP_ERROR("[mods] cannot combine {}: {}", path, error);
                return;
            }
            game[n] = std::move(next);
        }
    }
    for (size_t i = 0; i < mods.size(); ++i) {
        merge::Bytes fit;
        std::vector<std::string> misfits;
        // A list that does not parse is BuildVehicleLists' to report.
        if (!merge::LeaveOutMisfits(mods[i].data, fit, misfits, error)) continue;
        for (const std::string& name : misfits)
            LARECOMP_APP_WARN("[mods] {}/files/{}: {} left out, its block lacks what the game reads (name, "
                              "then for a car police description, class and manufacturer)",
                              sources[i].mod_name, sources[i].archive_path, name);
        mods[i].data = std::move(fit);
    }
    std::set<std::string> provided;
    for (const auto& vehicle : vehicles) provided.insert(rules::Lower(vehicle.car));
    for (const auto& file : raw_files) provided.insert(rules::Lower(file.archive_path));
    const auto installed = [&](const std::string& car) {
        const std::string tune = "resources/vehicle/" + car + "/" + car + ".xct";
        Rpf3Entry entry;
        return provided.contains(car) || provided.contains(tune) || stock.Find(tune, entry) ||
               InstalledDlc().Has(tune);
    };
    if (!merge::BuildVehicleLists(game, mods, output, installed,
                                  larecomp::settings::restore_gtr_r35.Get(), error)) {
        LARECOMP_APP_ERROR("[mods] keeping the game's vehicle lists: {}", error);
        return;
    }

    std::vector<RawFile> ready;
    for (int n = 0; n <= merge::kLastVehicleList; ++n) {
        RawFile result;
        result.archive_path = VehicleListPath(n);
        for (size_t i = 0; i < mods.size(); ++i) {
            const auto& mod = mods[i];
            if (std::min(mod.number, merge::kLastVehicleList) != n) continue;
            const auto& file = sources[i];
            if (!mod.warning.empty())
                LARECOMP_APP_WARN("[mods] {}/files/{}: {}", file.mod_name, file.archive_path,
                                  mod.warning);
            if (mod.passthrough) {
                ready.push_back(file);
                output[n].clear();
                break;
            }
            if (result.mod_name.empty()) result.mod_name = file.mod_name;
            const auto more = RawOrigins(file);
            result.origins.insert(result.origins.end(), more.begin(), more.end());
        }
        if (output[n].empty()) continue;
        result.source = cache_dir / "vehicle_lists" /
                        std::filesystem::path(result.archive_path).filename();
        std::error_code ec;
        std::filesystem::create_directories(result.source.parent_path(), ec);
        if (!WriteIfDifferent(result.source, output[n])) {
            LARECOMP_APP_ERROR("[mods] cannot write {}", result.source.string());
            return;
        }
        LARECOMP_APP_INFO("[mods] {}: {} bytes from {} mod(s)", result.archive_path,
                          output[n].size(), result.origins.size());
        ready.push_back(std::move(result));
    }
    for (auto& file : ready) raw_files.push_back(std::move(file));
}

// Two mods can ship the same string table or sample list. The game has room
// for eight of the first and five of the second.
// What can be merged becomes one file: the first mod's text stays where both have
// a key.
void CombineTables(const Rpf3Reader& stock, const std::filesystem::path& cache_dir,
                   std::vector<RawFile>& raw_files) {
    const auto read = [](const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return merge::Bytes(std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>());
    };
    std::vector<bool> dropped(raw_files.size(), false);
    for (size_t first = 0; first < raw_files.size(); ++first) {
        const std::string path = raw_files[first].archive_path;
        const merge::Kind kind = merge::KindOf(path);
        if (dropped[first] || kind == merge::Kind::kNone || kind == merge::Kind::kVehicleList)
            continue;

        merge::Bytes shipped, result;
        Rpf3Entry entry;
        const bool have_stock = stock.Find(path, entry) && stock.ReadPlainFile(entry, shipped);
        // A table only mods ship may leave the Portuguese block empty, which is
        // seen only while it is on its own; see FillModTablePortuguese.
        const auto table = [&](const std::filesystem::path& source) {
            merge::Bytes text = read(source), filled;
            std::string ignored;
            if (kind == merge::Kind::kStringTable && !have_stock &&
                merge::FillEmptyPortuguese(text, filled, ignored))
                return filled;
            return text;
        };
        auto origins = RawOrigins(raw_files[first]);
        size_t merged = 0;
        for (size_t other = first + 1; other < raw_files.size(); ++other) {
            const RawFile& file = raw_files[other];
            if (dropped[other] || !EqualsNoCase(file.archive_path, path)) continue;
            dropped[other] = true;
            if (merged == 0) result = table(raw_files[first].source);
            merge::Bytes next;
            std::string error;
            const merge::Bytes under = table(file.source);
            if (!merge::Merge(kind, have_stock ? &shipped : nullptr, under, result, next, error)) {
                LARECOMP_APP_ERROR("[mods] {}/files/{}: cannot be merged with the one of {}: {}, "
                                   "left out", file.mod_name, path, raw_files[first].mod_name,
                                   error);
                continue;
            }
            result = std::move(next);
            ++merged;
            const auto more = RawOrigins(file);
            origins.insert(origins.end(), more.begin(), more.end());
            LARECOMP_APP_INFO("[mods] {}/files/{}: merged with the one of {}", file.mod_name, path,
                              raw_files[first].mod_name);
        }
        if (merged == 0) continue;

        const std::filesystem::path copy =
            cache_dir / "tables" / std::filesystem::path(path).filename();
        std::error_code ec;
        std::filesystem::create_directories(copy.parent_path(), ec);
        if (!WriteIfDifferent(copy, result)) {
            LARECOMP_APP_ERROR("[mods] cannot write {}, the copy of {} is used alone",
                               copy.string(), raw_files[first].mod_name);
            continue;
        }
        raw_files[first].source = copy;
        raw_files[first].origins = std::move(origins);
    }
    size_t index = 0;
    std::erase_if(raw_files, [&](const RawFile&) { return dropped[index++]; });
}

// Two mods can ship the same audio database: one its songs, another its car's
// engine. The game reads one copy, so the records each mod adds or changes go
// into a single file; where two mods changed the same one the first mod's stays.
void CombineAudioDatabases(const std::filesystem::path& source_archive,
                           const std::filesystem::path& cache_dir,
                           std::vector<RawFile>& raw_files) {
    const auto read = [](const std::filesystem::path& path) {
        std::error_code size_error;
        const auto size = std::filesystem::file_size(path, size_error);
        if (!size_error && size > (16u << 20)) return merge::Bytes{};  // refused as unreadable
        std::ifstream input(path, std::ios::binary);
        return merge::Bytes(std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>());
    };
    for (const char* name : {"game.dat", "sounds.dat"}) {
        const std::string path = std::string("audio/x360/config/") + name;
        std::vector<size_t> copies;
        for (size_t i = 0; i < raw_files.size(); ++i)
            if (EqualsNoCase(raw_files[i].archive_path, path)) copies.push_back(i);
        if (copies.size() < 2) continue;

        std::string error;
        music::AudioDat stock;
        Rpf3Reader archive;
        Rpf3Entry entry;
        merge::Bytes shipped;
        const bool have_stock = archive.Open(source_archive) && archive.Find(path, entry) &&
                                archive.ReadPlainFile(entry, shipped) && stock.Parse(shipped, error);
        if (!have_stock)
            LARECOMP_APP_WARN("[mods] {}: the game's own copy cannot be read, only the records "
                              "each mod adds are put together", path);

        // The first copy that reads is the one the others go into.
        music::AudioDat result;
        size_t base = raw_files.size();
        std::vector<std::string> origins;
        std::vector<size_t> done;
        for (const size_t index : copies) {
            const RawFile& file = raw_files[index];
            music::AudioDat dat;
            if (!dat.Parse(read(file.source), error)) {
                LARECOMP_APP_ERROR("[mods] {}/files/{}: {}, left out", file.mod_name, path, error);
                done.push_back(index);
                continue;
            }
            const auto more = RawOrigins(file);
            origins.insert(origins.end(), more.begin(), more.end());
            if (base == raw_files.size()) {
                result = std::move(dat);
                base = index;
                continue;
            }
            const auto merged = result.Merge(have_stock ? &stock : nullptr, dat);
            done.push_back(index);
            LARECOMP_APP_INFO("[mods] {}/files/{}: merged with the one of {}, {} record(s) added, "
                              "{} changed", file.mod_name, path, raw_files[base].mod_name,
                              merged.added, merged.replaced);
            if (!merged.kept.empty())
                LARECOMP_APP_WARN("[mods] {}/files/{}: {} record(s) another mod changed too stay "
                                  "as that mod has them, the first is {}", file.mod_name, path,
                                  merged.kept.size(), merged.kept.front());
        }
        if (base == raw_files.size()) continue;

        const std::filesystem::path copy = cache_dir / "audio" / name;
        std::error_code ec;
        std::filesystem::create_directories(copy.parent_path(), ec);
        if (!WriteIfDifferent(copy, result.Serialize())) {
            LARECOMP_APP_ERROR("[mods] cannot write {}, the copy of {} is used alone",
                               copy.string(), raw_files[base].mod_name);
        } else {
            raw_files[base].source = copy;
            raw_files[base].origins = std::move(origins);
        }
        for (auto it = done.rbegin(); it != done.rend(); ++it)
            raw_files.erase(raw_files.begin() + static_cast<std::ptrdiff_t>(*it));
    }
}

// UTF-8 to the UTF-16 a string table holds. A byte that is not UTF-8 is taken
// as Latin-1, which is what a text file saved without a choice often is.
std::u16string TableText(const std::string& text) {
    std::u16string out;
    for (size_t i = 0; i < text.size();) {
        const auto byte = [&](size_t at) {
            return at < text.size() ? static_cast<uint8_t>(text[at]) : uint8_t{0};
        };
        const uint8_t a = byte(i), b = byte(i + 1), c = byte(i + 2);
        if (a >= 0xC2 && a < 0xE0 && (b & 0xC0) == 0x80) {
            out.push_back(static_cast<char16_t>(((a & 0x1F) << 6) | (b & 0x3F)));
            i += 2;
        } else if (a >= 0xE0 && a < 0xF0 && (b & 0xC0) == 0x80 && (c & 0xC0) == 0x80) {
            out.push_back(static_cast<char16_t>(((a & 0x0F) << 12) | ((b & 0x3F) << 6) | (c & 0x3F)));
            i += 3;
        } else {
            out.push_back(a);
            ++i;
        }
    }
    return out;
}

// Gives a name to every wheel in the shop that no string table names: the one
// written in rim_shop.txt, else the one its mod's table has under the wheel's
// own name (a wheel renamed by SeparateRepeatedRims), else the file's name made
// readable. Without one the shop shows the bare key. They go into the last of
// the tables the game reads, with what a mod has there.
void NameShopRims(const std::vector<rim_shop::Brand>& brands, const RimRenames& renames,
                  const Rpf3Reader& stock, const std::filesystem::path& cache_dir,
                  std::vector<RawFile>& raw_files,
                  const std::vector<RawFile>& own_tables) {
    constexpr const char* kNamesTable = "ui/mc4stringtable_0008.strtbl";
    if (brands.empty()) return;
    const auto read = [](const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return merge::Bytes(std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>());
    };

    std::set<uint32_t> named;
    std::string error;
    for (int number = 0; number <= 8; ++number) {
        const std::string path = number == 0 ? std::string("ui/mc4stringtable.strtbl")
                                             : std::format("ui/mc4stringtable_{:04d}.strtbl", number);
        Rpf3Entry entry;
        merge::Bytes table;
        if (stock.Find(path, entry) && stock.ReadPlainFile(entry, table))
            merge::StringKeys(table, named, error);
        for (const DlcContent::Version& version : InstalledDlc().Versions(path))
            merge::StringKeys(version.data, named, error);
        for (const RawFile& file : raw_files)
            if (EqualsNoCase(file.archive_path, path)) merge::StringKeys(read(file.source), named, error);
    }

    std::vector<std::pair<std::string, std::u16string>> texts;
    std::vector<std::string> origins;
    for (const rim_shop::Brand& brand : brands) {
        for (const rim_shop::Wheel& wheel : brand.wheels) {
            const uint32_t hash = merge::StringKeyHash(wheel.name);
            if (wheel.label.empty() && named.contains(hash)) continue;
            std::u16string text = TableText(wheel.label);
            std::string key = wheel.name;
            if (const auto mine = renames.find(brand.mod_name); mine != renames.end())
                for (const auto& [from, to] : mine->second)
                    if (to == wheel.name) key = from;
            for (const RawFile& file : own_tables) {
                if (!text.empty()) break;
                if (file.mod_name == brand.mod_name) text = merge::StringText(read(file.source), key);
            }
            if (text.empty()) {
                if (key.starts_with("whl_am_")) key.erase(0, 7);
                for (const char c : key)
                    text.push_back(c == '_' ? u' '
                                            : static_cast<char16_t>(std::toupper(static_cast<unsigned char>(c))));
            }
            const bool again = std::any_of(texts.begin(), texts.end(),
                                           [&](const auto& have) { return have.first == wheel.name; });
            if (again) continue;
            texts.emplace_back(wheel.name, std::move(text));
            origins.push_back("mod:" + brand.mod_name);
        }
    }
    if (texts.empty()) return;

    merge::Bytes table = merge::BuildStringTable(texts);
    const auto have = std::find_if(raw_files.begin(), raw_files.end(), [&](const RawFile& file) {
        return EqualsNoCase(file.archive_path, kNamesTable);
    });
    if (have != raw_files.end()) {
        merge::Bytes merged;
        if (!merge::MergeStringTable(nullptr, read(have->source), table, merged, error)) {
            LARECOMP_APP_ERROR("[mods] rim shop: the names cannot go into {} of {}: {}", kNamesTable,
                               have->mod_name, error);
            return;
        }
        table = std::move(merged);
    }
    const std::filesystem::path file = cache_dir / "rim_names" / "mc4stringtable_0008.strtbl";
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    if (!WriteIfDifferent(file, table)) {
        LARECOMP_APP_ERROR("[mods] rim shop: cannot write {}", file.string());
        return;
    }
    if (have != raw_files.end()) {
        auto all = RawOrigins(*have);
        all.insert(all.end(), origins.begin(), origins.end());
        have->source = file;
        have->origins = std::move(all);
    } else {
        raw_files.push_back(RawFile{kNamesTable, file, "rim names", std::move(origins), true});
    }
    LARECOMP_APP_INFO("[mods] rim shop: {} wheel name(s) written into {}", texts.size(), kNamesTable);
}

// Runs after CombineWheelLists, on the lists that will ship. Returns the
// catalog the game will build; empty when the lists cannot be read.
RimPlan PlanRimCatalog(const std::filesystem::path& source_archive,
                       const std::filesystem::path& models_dir,
                       const std::filesystem::path& cache_dir, const rules::RimOwners& owners,
                       std::vector<RawFile>& raw_files) {
    constexpr size_t kLists = 8;
    const auto path_of = [](size_t list) {
        return list == 0 ? std::string("tune/vehicle/wheel_models.list")
                         : std::format("tune/vehicle/wheel_models{:04d}.list", list);
    };

    Rpf3Reader stock;
    if (!stock.Open(source_archive)) {
        LARECOMP_APP_ERROR("[mods] rim catalog: cannot open {}", source_archive.string());
        return {};
    }

    // Each list as the game will get it: a mod's, else the content's, else the
    // shipped one.
    std::array<merge::Bytes, kLists> lists;
    std::array<bool, kLists> present{};
    std::array<ptrdiff_t, kLists> from_mod;
    from_mod.fill(-1);
    for (size_t list = 0; list < kLists; ++list) {
        const std::string path = path_of(list);
        for (size_t i = 0; i < raw_files.size(); ++i) {
            if (!EqualsNoCase(raw_files[i].archive_path, path)) continue;
            std::ifstream input(raw_files[i].source, std::ios::binary);
            lists[list].assign(std::istreambuf_iterator<char>(input),
                               std::istreambuf_iterator<char>());
            from_mod[list] = static_cast<ptrdiff_t>(i);
            present[list] = true;
            break;
        }
        if (present[list]) continue;
        std::vector<DlcContent::Version> content = InstalledDlc().Versions(path);
        std::string text;
        if (!content.empty()) {
            lists[list] = std::move(content.back().data);
            present[list] = true;
        } else if (ReadArchiveText(stock, path, text)) {
            lists[list].assign(text.begin(), text.end());
            present[list] = true;
        }
    }

    std::vector<std::string> installed;
    {
        std::set<std::string> seen;
        for (size_t list = 0; list < kLists; ++list)
            for (std::string& rim : merge::RimNames(lists[list]))
                if (seen.insert(rim).second) installed.push_back(std::move(rim));
    }
    if (installed.empty()) return {};

    const std::filesystem::path order_file = models_dir / kRimOrderFile;
    const merge::RimOrder order = merge::KeepRimOrder(ReadRimOrder(order_file), installed);
    WriteRimOrder(order_file, order.remembered, owners);
    if (order.catalog == installed) return RimPlan{installed, {}};

    // Past 0xFFFE the index cannot be stored (hooks/rim_index.cpp).
    if (!present[0] || order.catalog.size() >= 0xFFFF) {
        LARECOMP_APP_ERROR("[mods] rim order: cannot be kept ({}), the rims are numbered as the "
                           "lists come", present[0] ? "too many rims" : "no first list");
        return RimPlan{installed, {}};
    }

    // Everything is written before anything changes, so a failure leaves the
    // lists as they were.
    const std::filesystem::path folder = cache_dir / "rim_order";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    std::vector<std::pair<size_t, std::filesystem::path>> rewritten;
    for (size_t list = 0; list < kLists; ++list) {
        if (!present[list]) continue;
        if (list != 0 && merge::RimNames(lists[list]).empty()) continue;
        merge::Bytes text;
        std::string error;
        if (!merge::ReplaceRims(lists[list], list == 0 ? order.catalog : std::vector<std::string>{},
                                text, error)) {
            LARECOMP_APP_ERROR("[mods] rim order: {}: {}; the rims are numbered as the lists come",
                               path_of(list), error);
            return RimPlan{installed, {}};
        }
        const std::filesystem::path file =
            folder / std::filesystem::path(path_of(list)).filename();
        if (!WriteIfDifferent(file, text)) {
            LARECOMP_APP_ERROR("[mods] rim order: cannot write {}; the rims are numbered as the "
                               "lists come", file.string());
            return RimPlan{installed, {}};
        }
        rewritten.emplace_back(list, file);
    }
    for (const auto& [list, file] : rewritten) {
        if (from_mod[list] >= 0) {
            raw_files[static_cast<size_t>(from_mod[list])].source = file;
        } else {
            raw_files.push_back(RawFile{path_of(list), file, "rim order", {}, true});
        }
    }

    RimPlan plan{order.catalog, {}};
    for (const std::string& name : order.absent) {
        const std::string resource = RimResourcePath(name);
        Rpf3Entry entry;
        const bool shipped =
            stock.Find(resource, entry) || InstalledDlc().Has(resource) ||
            std::any_of(raw_files.begin(), raw_files.end(), [&](const RawFile& file) {
                return EqualsNoCase(file.archive_path, resource);
            });
        if (!shipped) plan.stand_ins.push_back(name);
    }
    size_t moved = 0;
    for (size_t i = 0; i < installed.size(); ++i)
        if (i >= order.catalog.size() || order.catalog[i] != installed[i]) ++moved;
    LARECOMP_APP_INFO("[mods] rim order: kept from {} ({} rim(s), {} not where the lists put "
                      "them, {} no longer installed, {} of those standing in as {})",
                      order_file.string(), order.catalog.size(), moved, order.absent.size(),
                      plan.stand_ins.size(), kStandInRim);
    return plan;
}

// The game's placeholder wheel under each name in `names`: the place in the
// catalog of a rim no longer installed. A wheel built this run under one of
// the names is left alone.
void AddRimStandIns(const std::vector<std::string>& names, const std::vector<ModEntry>& rim_mods,
                    const std::filesystem::path& source_archive, Rpf3Writer& writer) {
    if (names.empty()) return;
    Rpf3Reader stock;
    Rpf3Entry mesh_entry, paint_entry;
    std::vector<uint8_t> mesh, paint;
    const std::string paint_path =
        std::string("resources/rims/") + kStandInRim + "/" + kStandInRim + ".xtp";
    if (!stock.Open(source_archive) || !stock.Find(RimResourcePath(kStandInRim), mesh_entry) ||
        !stock.ReadFile(mesh_entry, mesh) || !stock.Find(paint_path, paint_entry) ||
        !stock.ReadFile(paint_entry, paint)) {
        LARECOMP_APP_ERROR("[mods] rim order: cannot read {}, {} rim(s) no longer installed have "
                           "no wheel", kStandInRim, names.size());
        return;
    }
    size_t added = 0;
    for (const std::string& name : names) {
        const bool built = std::any_of(rim_mods.begin(), rim_mods.end(), [&](const ModEntry& mod) {
            return EqualsNoCase(mod.asset, name);
        });
        if (built) continue;
        writer.Add(RimResourcePath(name), mesh, mesh_entry.flag, mesh_entry.resource_type());
        writer.Add("resources/rims/" + name + "/" + name + ".xtp", paint, paint_entry.flag,
                   paint_entry.resource_type());
        ++added;
    }
    LARECOMP_APP_INFO("[mods] rim order: {} placeholder wheel(s) for rims no longer installed",
                      added);
}

}  // namespace

void AppendModArchiveTo(uint32_t buffer, size_t capacity) {
    if (!g_mod_archive_ready || capacity == 0) return;

    uint8_t* list = GuestPointer(buffer);
    if (!list) return;

    // The engine's copy is bounded but not guaranteed to terminate, so find the
    // terminator ourselves and give up if there is none.
    size_t length = 0;
    while (length < capacity && list[length] != 0) ++length;
    if (length >= capacity) return;

    const std::string current(reinterpret_cast<const char*>(list), length);
    std::string suffix;
    std::vector<std::vector<std::string>> appended_origins;
    for (size_t i = 0; i < g_archives_to_mount.size(); ++i) {
        const std::string& name = g_archives_to_mount[i];
        if (current.find(name) == std::string::npos) {
            suffix += ";game:/" + name;
            appended_origins.push_back(g_archive_origins[i]);
        }
    }
    if (length + suffix.size() + 1 > capacity) {
        LARECOMP_APP_ERROR("[mods] archive list is full, {} custom archive(s) will not be mounted",
                           g_archives_to_mount.size());
        return;
    }

    std::memcpy(list + length, suffix.data(), suffix.size());
    list[length + suffix.size()] = 0;
    {
        const std::lock_guard lock(g_appended_origins_mutex);
        g_appended_origins = std::move(appended_origins);
        g_appended_archives.store(static_cast<uint32_t>(g_appended_origins.size()));
    }

    LARECOMP_APP_INFO("[mods] archive list: {}",
                      reinterpret_cast<const char*>(list));
}

namespace mount {
uint8_t* GuestPointer(uint32_t address) { return mc::modloader::GuestPointer(address); }
uint32_t AppendedOrigins(std::vector<std::vector<std::string>>& origins) {
    const std::lock_guard lock(g_appended_origins_mutex);
    origins = g_appended_origins;
    return g_appended_archives.load();
}
void AcceptOrigin(std::string_view origin) { larecomp::mods::ActiveSession().Accept(origin); }
void ReportMoved(size_t moved, size_t total) {
    LARECOMP_APP_INFO("[mods] downloadable content was mounted after the mod archives; moved "
                      "{} of {} archive(s) back to the end", moved, total);
}
}  // namespace mount

void AliasDriverAnimName(uint32_t buffer, size_t capacity) {
    if (capacity == 0) return;
    std::lock_guard<std::mutex> lock(g_driver_alias_mutex);
    if (g_driver_alias.empty()) return;

    char* text = reinterpret_cast<char*>(GuestPointer(buffer));
    if (!text) return;
    size_t length = 0;
    while (length < capacity && text[length] != 0) ++length;
    if (length >= capacity) return;

    // The name is a whole path element or the head of "<name>_<anim>": it
    // starts the string or follows a '/', and ends the string or meets a '/'
    // or a '_'. Of the names that fit there, the longest wins, so a new car
    // whose name extends another's is never read as that one. Case is ignored
    // and kept: sub_823B7C68 upper-cases the name before the pack path is
    // formatted ("Drv/Player/Male/BMW_740I_E38").
    const std::string_view view(text, length);
    const auto same_at = [&](size_t at, const std::string& name) {
        if (at + name.size() > length) return false;
        for (size_t i = 0; i < name.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(view[at + i])) !=
                std::tolower(static_cast<unsigned char>(name[i]))) {
                return false;
            }
        }
        return true;
    };
    for (size_t at = 0; at < length; at = view.find('/', at) + 1) {
        const std::pair<const std::string, std::string>* best = nullptr;
        for (const auto& alias : g_driver_alias) {
            const std::string& name = alias.first;
            if (!same_at(at, name)) continue;
            const size_t end = at + name.size();
            if (end < length && view[end] != '/' && view[end] != '_') continue;
            if (!best || name.size() > best->first.size()) best = &alias;
        }
        if (best) {
            const std::string& from = best->first;
            std::string to = best->second;
            if (length - from.size() + to.size() + 1 > capacity) return;
            const bool upper = std::any_of(view.begin() + at, view.begin() + at + from.size(),
                                           [](unsigned char c) { return std::isupper(c); });
            if (upper) {
                std::transform(to.begin(), to.end(), to.begin(), [](unsigned char c) {
                    return static_cast<char>(std::toupper(c));
                });
            }
            std::memmove(text + at + to.size(), text + at + from.size(),
                         length - at - from.size() + 1);
            std::memcpy(text + at, to.data(), to.size());
            return;
        }
        if (view.find('/', at) == std::string_view::npos) break;
    }
}

namespace {

// The mod whose file the next resource added to the archive comes from, for what
// the log and the pop-up say about it. Empty for a resource the loader builds
// itself. Set by the pass over a mod's files/ folder; the build is one thread.
std::string g_resource_gate_mod;

// The pop-up's line for a file the game would stop on and that could not be padded:
// what is wrong in the file and what it would do.
constexpr const char* kUnplaceableProblem = "Wrong sizes inside the file: it would crash the game";

// How a resource is named in the log: the way files/ lines are, or by archive path.
std::string ResourceLabel(const std::string& path) {
    return g_resource_gate_mod.empty() ? path : g_resource_gate_mod + "/files/" + path;
}

// Says what VetPlacement / VetBareResource decided, in the log and the pop-up, and
// answers whether the resource goes into the archive. `new_flag` is the flag it
// carries after a repair.
bool ReportPlacement(const PlacementOutcome& outcome, const std::string& mod, const std::string& path,
                     const std::string& label, uint32_t new_flag) {
    switch (outcome.verdict) {
        case PlacementVerdict::kFine:
            return true;
        case PlacementVerdict::kRepaired:
            LARECOMP_APP_INFO("[mods] {}: padded with zeros so the game maps all of it ({}): flag "
                              "{:#010x} is now {:#010x}",
                              label, outcome.problem, outcome.old_flag, new_flag);
            return true;
        case PlacementVerdict::kLeftOut:
        case PlacementVerdict::kLetThrough:
            break;
    }
    LARECOMP_APP_ERROR("[mods] {}: REFUSED, flag {:#010x} describes sizes the game cannot place "
                       "({}) and it could not be padded ({}); loading it would stop the game in "
                       "its fixup or write past its chunk table",
                       label, outcome.old_flag, outcome.problem, outcome.reason);
    if (outcome.verdict == PlacementVerdict::kLeftOut) {
        mcla::ui::ReportRefusedModFile(mod, path, kUnplaceableProblem);
        return false;
    }
    LARECOMP_APP_WARN("[mods] WARNING: {}: loaded anyway, model_mods_load_refused is on", label);
    mcla::ui::ReportForcedModFile(mod, path, kUnplaceableProblem);
    return true;
}

// The writer's resource gate: every resource goes through it on its way into the
// archive, whichever pass added it. A flag the game places goes on as it is.
// Otherwise the segments are padded and the resource packed again, or, when that
// cannot be done, it is left out (MakePlacementGate, placement_repair.h).
// Then a wheel gives back the memory it does not use (rsc5_compact.h).
struct WheelMemory {
    std::atomic<uint32_t> wheels = 0;
    std::atomic<uint64_t> before = 0, after = 0;
};
WheelMemory g_wheel_memory;

Rpf3ResourceGate ResourceGate() {
    const Rpf3ResourceGate placement = MakePlacementGate(
        larecomp::settings::model_mods_repair_placement.Get(),
        larecomp::settings::model_mods_load_refused.Get(),
        [](const PlacementOutcome& outcome, const std::string& path, uint32_t flag) {
            ReportPlacement(outcome, g_resource_gate_mod.empty() ? "mod loader" : g_resource_gate_mod,
                            path, ResourceLabel(path), flag);
        });
    const bool compact = larecomp::settings::model_mods_compact_wheels.Get();
    return [=](const std::string& path, std::vector<uint8_t>& data, uint32_t& flag, uint32_t resource_type) {
        if (!placement(path, data, flag, resource_type)) return false;
        if (!compact) return true;
        const Rsc5Compaction done = CompactResourceFile(path, data, flag, resource_type);
        if (done.changed) {
            ++g_wheel_memory.wheels;
            g_wheel_memory.before += done.before;
            g_wheel_memory.after += done.after;
        } else if (!done.reason.empty()) {
            LARECOMP_APP_WARN("[mods] {}: keeps the memory it asks for, {} KiB: {}", ResourceLabel(path), done.before >> 10, done.reason);
        }
        return true;
    };
}

void BuildModArchivesEnabled() {
    const bool enable_models = larecomp::settings::model_mods.Get();

    const std::filesystem::path exe_dir = ExeDir();
    const std::filesystem::path models_dir = ModRootDir(exe_dir);

    std::error_code ec;
    const bool have_models = std::filesystem::is_directory(models_dir, ec);
    if (have_models) {
        larecomp::browser::download::SweepStaleModDownloads(models_dir);
        larecomp::browser::download::RestorePendingMods(models_dir);
    }
    // Only one of the three names is read; a mod left in another one would
    // otherwise just stop loading.
    for (const char* other : {"modloader", "mods", "models"}) {
        const std::filesystem::path dir = exe_dir / other;
        if (dir != models_dir && std::filesystem::is_directory(dir, ec))
            LARECOMP_APP_WARN("[mods] {}/ is ignored: mods are read from {}/ only; move its "
                              "folders there", other, models_dir.filename().string());
    }

    auto* runtime = REX_RUNTIME();
    if (!runtime) {
        LARECOMP_APP_ERROR("[mods] no runtime, model replacement disabled");
        return;
    }

    const std::filesystem::path game_root = runtime->GetTitlePaths().game_root.Get();

    std::vector<ModEntry> mods, rim_mods, tire_mods;
    std::vector<VehicleMod> car_mods;
    std::vector<RawFile> raw_files;
    std::set<std::string> left_out;
    if (enable_models && have_models) {
        ScanMods(models_dir, mods, rim_mods, tire_mods, car_mods, raw_files);
        left_out = LeaveOutModsBeyondOpenFiles(game_root / kSourceArchiveName, mods, rim_mods,
                                               tire_mods, car_mods, raw_files);
        const auto accept = [](const auto& name) { larecomp::mods::NoteActiveMod(name); };
        larecomp::mods::AcceptScannedMods(mods, accept);
        larecomp::mods::AcceptScannedMods(rim_mods, accept);
        larecomp::mods::AcceptScannedMods(tire_mods, accept);
        larecomp::mods::AcceptScannedMods(car_mods, accept);
        larecomp::mods::AcceptScannedMods(raw_files, accept);
    }
    if (have_models) {
        mc::modloader::AcceptPresentModData(models_dir, larecomp::mods::WithoutMods(),
            [](const auto& name) { larecomp::mods::NoteActiveMod(name); });
    }
    if (music::HasSources(exe_dir)) larecomp::mods::NoteActiveSource("custom music");
    larecomp::mods::ActiveSession().FinishScan();

    // <tire>.name beside a tire mod: what the garage calls it.
    for (const ModEntry& tire : tire_mods) {
        std::ifstream input(tire.obj.parent_path() / (tire.asset + ".name"));
        std::string label;
        std::getline(input, label);
        while (!label.empty() && std::isspace(static_cast<unsigned char>(label.back())))
            label.pop_back();
        if (!label.empty()) larecomp::tire_choice::SetLabel(tire.asset, label);
    }

    // Before the custom music, which is added to the mods' copy.
    CombineAudioDatabases(game_root / kSourceArchiveName, models_dir / ".cache", raw_files);

    // Native custom music builds its three files (the .dat pair and one bank per
    // track) into a cache folder and rides in as raw files, so it inherits the
    // dedup, the resource sniffing and the logging below for free.
    // A mod's own game.dat, sounds.dat or waveslots.xml is what the tracks are
    // added to, so the rebuilt file takes the place of the mods' copies.
    std::vector<music::ModFile> mod_files;
    mod_files.reserve(raw_files.size());
    for (const RawFile& file : raw_files)
        mod_files.push_back(music::ModFile{file.archive_path, file.source, file.mod_name});

    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    for (music::GeneratedFile& generated : music::Build(exe_dir, game_root, mod_files)) {
        const std::string key = lower(generated.archive_path);
        size_t copies = 0;
        std::vector<std::string> origins{"source:custom music"};
        std::erase_if(raw_files, [&](const RawFile& file) {
            if (lower(file.archive_path) != key) return false;
            // Only the first copy went into the rebuilt file.
            if (copies == 0) {
                auto source_origins = RawOrigins(file);
                origins.insert(origins.end(), source_origins.begin(), source_origins.end());
            }
            if (copies++ > 0) {
                LARECOMP_APP_ERROR("[mods] {}/files/{}: already shipped by another mod, skipped",
                                   file.mod_name, file.archive_path);
            }
            return true;
        });
        raw_files.push_back(RawFile{std::move(generated.archive_path),
                                    std::move(generated.source), "music", std::move(origins)});
    }

    if (mods.empty() && rim_mods.empty() && tire_mods.empty() && car_mods.empty() &&
        raw_files.empty()) {
        RemoveArchive(game_root / kModArchiveName);
        for (size_t i = 0; i < kMaxMusicArchives; ++i)
            RemoveArchive(game_root / MusicArchiveName(i));
        return;
    }
    const bool has_meshes =
        !mods.empty() || !rim_mods.empty() || !tire_mods.empty() || !car_mods.empty();

    // A mesh mod needs the shipped archive as its template. A raw file does not
    // -- it is already the finished bytes -- so a missing archive is not allowed
    // to sink a mod that only carries files.
    const std::filesystem::path source_archive = game_root / kSourceArchiveName;
    if (!std::filesystem::exists(source_archive, ec)) {
        LARECOMP_APP_ERROR("[mods] {} not found, {}", source_archive.string(),
                           has_meshes ? "model replacement disabled" : "meshes unavailable");
        if (has_meshes) return;
    }

    Rpf3Reader archive;
    if (has_meshes && !archive.Open(source_archive)) {
        LARECOMP_APP_ERROR("[mods] cannot open {}", source_archive.string());
        return;
    }

    // Read before the two passes below send the wheel lists elsewhere.
    RimRenames rim_renames;
    rules::RimOwners rim_owners;
    std::vector<std::string> added_rims;
    std::vector<rim_shop::Brand> rim_brands;
    std::vector<std::string> rim_shop_errors;
    Rpf3Reader merge_archive;
    const bool merge_open = merge_archive.Open(source_archive);
    if (merge_open) {
        rim_renames = SeparateRepeatedRims(merge_archive, models_dir / kRimOrderFile, rim_mods,
                                           rim_owners);
        for (const ModEntry& rim : rim_mods) {
            if (ListableRim(merge_archive, rim)) {
                added_rims.push_back(rim.asset);
            } else if (!AddsRim(merge_archive, rim.asset) ||
                       !rules::ReportUnlisted(rim.asset, OwnListedRims(rim.mod_name, raw_files))) {
                continue;
            } else if (!rules::CatalogName(rim.asset)) {
                LARECOMP_APP_ERROR("[mods] {}: rims/{}: not added to the wheel catalog. Rename the "
                                   "file to 1 to 31 letters, digits, '_' or '-'",
                                   rim.mod_name, rim.obj.filename().string());
            } else {
                LARECOMP_APP_ERROR("[mods] {}: rims/{}: not added to the wheel catalog. There is no "
                                   "wheel of the game to build it from: name one in {}.donor",
                                   rim.mod_name, rim.obj.filename().string(), rim.FileName());
            }
        }
    }
    NativeRimCatalogs native_rims(source_archive, raw_files, rim_renames);
    CombineWheelLists(source_archive, models_dir / ".cache", added_rims, raw_files);
    if (merge_open) {
        std::vector<RawFile> own_tables;
        for (const RawFile& file : raw_files)
            if (merge::KindOf(file.archive_path) == merge::Kind::kStringTable)
                own_tables.push_back(file);
        PrepareVehicleLists(merge_archive, models_dir / ".cache", car_mods, raw_files);
        CombineTables(merge_archive, models_dir / ".cache", raw_files);
        if (enable_models && have_models)
            rim_brands = ReadRimShops(models_dir, rim_renames, left_out, rim_shop_errors);
        NameShopRims(rim_brands, rim_renames, merge_archive, models_dir / ".cache", raw_files,
                     own_tables);
    }
    const RimPlan rim_plan = PlanRimCatalog(source_archive, models_dir, models_dir / ".cache",
                                            rim_owners, raw_files);

    // What a car config's rim byte indexes, from the same lists this archive
    // is about to ship. See ResolveConfigRim.
    const std::vector<std::string> rim_catalog =
        has_meshes ? rim_plan.catalog : std::vector<std::string>{};
    if (!rim_catalog.empty()) {
        LARECOMP_APP_INFO("[mods] rim catalog: {} rim(s)", rim_catalog.size());
    }

    // A mesh named "all" replaces every character there is, which is the way out
    // of having to know which resource a given racer, car or bike will ask for.
    // A mesh named after one character still wins for that character, so one can
    // be picked out of the crowd.
    std::vector<ModEntry> build_list;
    std::vector<const ModEntry*> wildcards;
    for (const ModEntry& mod : mods) {
        std::string stem = mod.asset;
        std::transform(stem.begin(), stem.end(), stem.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (stem == kEveryAsset) {
            wildcards.push_back(&mod);
        } else {
            build_list.push_back(mod);
        }
    }
    // Probing the archive costs a few hundred milliseconds, so it happens once
    // and only when something actually asks for every character.
    const std::vector<std::string> every_character =
        wildcards.empty() ? std::vector<std::string>{} : DiscoverCharacterAssets(archive);
    for (const ModEntry* wildcard : wildcards) {
        size_t added = 0;
        for (const std::string& asset : every_character) {
            const bool taken = std::any_of(build_list.begin(), build_list.end(),
                                           [&](const ModEntry& e) { return e.asset == asset; });
            if (taken) continue;
            build_list.push_back(ModEntry{asset, wildcard->obj, wildcard->mod_name});
            ++added;
        }
        LARECOMP_APP_INFO("[mods] {}: standing in for {} character(s)", wildcard->mod_name, added);
    }

    Rpf3Writer writer;
    writer.SetResourceGate(ResourceGate());
    // Banks fill one archive up to the payload limit and only then open the
    // next, so a normal library is a single archive.
    std::vector<Rpf3Writer> music_writers(kMaxMusicArchives);
    mc::music::ArchiveSplit music_split;
    const std::filesystem::path cache_dir = models_dir / ".cache";

    // Rpf3Writer::Write refuses an archive that names the same path twice, and
    // it refuses the whole thing rather than the offending entry -- so a second
    // mod shipping the same file would take every other mod down with it. Drop
    // the repeat here instead. Paths are compared lowercased because RageHash
    // folds case and the archive would collide even when the strings differ.
    //
    // A mod does have reason to ship a file some mesh also builds -- an edited
    // tune for the car it adds, under files/ at the car's own path. A new car
    // takes the files/ copy over its own (see BuildDonorCar), and whatever
    // other repeat is left is dropped just before the archive is written.
    std::vector<std::string> taken_paths;
    // The file on disk behind each entry of taken_paths, for ModRawFile.
    std::vector<std::filesystem::path> taken_sources;
    // The shipped archive again, for the merges below: `archive` above is only
    // opened for mesh mods.
    Rpf3Reader stock_archive;
    const bool stock_open =
        !InstalledDlc().empty() && stock_archive.Open(source_archive);

    // Wheel brands for the garage shop go in first, built over a mod's own copy
    // of the two shop files when one ships them; the pass below then finds the
    // paths taken.
    if (!rim_catalog.empty()) {
        AddRimShop(rim_brands, rim_shop_errors, archive, raw_files, rim_catalog, writer,
                   taken_paths, taken_sources);
    }

    constexpr std::string_view kStreamables = "resources/ui/textures/streamables.xlist";
    std::vector<RawFile> own_streamables;  // the mods' copies of that list, the one that wins first
    if (!raw_files.empty()) boot::BeginPhase("Files", static_cast<int>(raw_files.size()));
    // Names the mod of the file in hand for the resource gate, until the file is done.
    struct GateMod {
        explicit GateMod(const std::string& mod) { g_resource_gate_mod = mod; }
        ~GateMod() { g_resource_gate_mod.clear(); }
    };
    for (const RawFile& raw_file : raw_files) {
        RawFile file = raw_file;
        const ModOrigin origin(writer, RawOrigins(file));
        const GateMod gate_mod(file.mod_name);
        boot::Step(file.archive_path);
        std::string key = file.archive_path;
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (key == kStreamables) {
            own_streamables.push_back(std::move(file));  // written after the pictures are known
            continue;
        }
        const auto taken = std::find(taken_paths.begin(), taken_paths.end(), key);
        if (taken != taken_paths.end()) {
            // What the rim shop built over this very file is already in.
            if (taken_sources[static_cast<size_t>(taken - taken_paths.begin())] == file.source)
                continue;
            LARECOMP_APP_ERROR("[mods] {}/files/{}: already shipped by another mod, skipped",
                               file.mod_name, file.archive_path);
            continue;
        }

        // From here on the file may be the filled copy of a mod's table.
        FillModTablePortuguese(cache_dir, key, file.mod_name, file.source);

        std::error_code read_ec;
        const auto size = std::filesystem::file_size(file.source, read_ec);
        if (read_ec || size == 0 || size > 0x3FFFFFFFull) {
            LARECOMP_APP_ERROR("[mods] {}/files/{}: cannot read", file.mod_name,
                               file.archive_path);
            continue;
        }

        // Only a resource has to be read: its header has to be inspected and its
        // segments may have to be repacked. A plain file goes in byte for byte,
        // so it is left where it is and streamed at Write time -- a music folder
        // is hundreds of multi-megabyte banks, and holding them all in memory at
        // once is what used to make a big folder die on boot.
        uint8_t head[kRsc5HeaderSize] = {};
        {
            std::ifstream input(file.source, std::ios::binary);
            if (!input) {
                LARECOMP_APP_ERROR("[mods] {}/files/{}: cannot read", file.mod_name,
                                   file.archive_path);
                continue;
            }
            input.read(reinterpret_cast<char*>(head),
                       static_cast<std::streamsize>(std::min<uint64_t>(size, sizeof(head))));
        }
        const bool is_resource_file =
            size > kRsc5HeaderSize &&
            (LoadBE32(head) == kLarcMagic || LoadBE32(head) == kRsc5Magic);

        // A car config goes in with its rim index fitted to this catalog: one
        // counted in the catalog the mod's author had is moved to where that
        // rim is now (MoveConfigRim), and one that asks for the car's own rim
        // by name is resolved, or the garage shows the car without wheels until
        // it has been driven once (ResolveConfigRim).
        if (!is_resource_file && size == kCarConfigSize && !rim_plan.catalog.empty() &&
            key.size() > 4 && key.compare(key.size() - 4, 4, ".xcc") == 0) {
            std::vector<uint8_t> config;
            {
                std::ifstream input(file.source, std::ios::binary);
                config.assign(std::istreambuf_iterator<char>(input),
                              std::istreambuf_iterator<char>());
            }
            const uint8_t asked = config.size() == kCarConfigSize ? config[kCarConfigRim] : 0;
            uint32_t from = 0, to = 0;
            const bool moved = MoveConfigRim(config, native_rims.For(file.mod_name),
                                             rim_plan.catalog, from, to);
            if (moved && to != merge::kRimByName) {
                LARECOMP_APP_INFO("[mods] {}: {}: rim {} of the catalog the mod was made for "
                                  "is {} here ({})",
                                  file.mod_name, file.archive_path, from, to,
                                  rim_plan.catalog[to]);
            } else if (moved) {
                LARECOMP_APP_WARN("[mods] {}: {}: rim {} of the catalog the mod was made for is "
                                  "not installed; the car's own rim is used",
                                  file.mod_name, file.archive_path, from);
            }
            const int rim = ResolveConfigRim(config, rim_plan.catalog);
            if (moved || rim >= 0) {
                writer.Add(file.archive_path, std::move(config), static_cast<uint32_t>(size), 0);
                taken_paths.push_back(std::move(key));
                taken_sources.push_back(file.source);
                if (rim >= 0) {
                    LARECOMP_APP_INFO("[mods] {}: {} ({} bytes, rim byte {:#04x} resolved to "
                                      "catalog index {})",
                                      file.mod_name, file.archive_path, size, asked, rim);
                }
                continue;
            }
        }

        // The mod archive ends up behind the downloadable content, so its copy
        // of a file both ship is the one the game reads: a table or list has the
        // content's additions merged in. The music's files come built on the
        // content's already.
        if (!is_resource_file && file.mod_name != "music" &&
            merge::KindOf(key) != merge::Kind::kVehicleList) {
            const std::vector<DlcContent::Version> content =
                InstalledDlc().Versions(file.archive_path);
            std::vector<uint8_t> merged;
            if (!content.empty() &&
                MergeWithContent(stock_open ? &stock_archive : nullptr, file.mod_name,
                                 file.archive_path, file.source, content, merged)) {
                const uint32_t merged_size = static_cast<uint32_t>(merged.size());
                writer.Add(file.archive_path, std::move(merged), merged_size, 0);
                taken_paths.push_back(std::move(key));
                taken_sources.push_back(file.source);
                continue;
            }
        }

        if (!is_resource_file) {
            Rpf3Writer* destination = &writer;
            if (file.mod_name == "music" &&
                file.archive_path.rfind("audio/x360/sfx/music/", 0) == 0) {
                // The metadata and other mods stay in xarchive_mods.rpf. Banks
                // are split into independent archives, then all are mounted
                // before the metadata archive.
                // The radio only lists what the same split had room for.
                const int shard = music_split.Fit(size);
                if (shard < 0) {
                    LARECOMP_APP_WARN("[music] {}: no music archive has room for it, left out",
                                      file.archive_path);
                    continue;
                }
                music_split.Take(shard, size);
                destination = &music_writers[static_cast<size_t>(shard)];
                destination->SetOrigins(RawOrigins(file));
            }
            destination->AddFromFile(file.archive_path, file.source, size,
                                     static_cast<uint32_t>(size), 0);
            if (destination != &writer) destination->SetOrigin({});
            taken_paths.push_back(std::move(key));
            taken_sources.push_back(file.source);
            LARECOMP_APP_INFO("[mods] {}: {} ({} bytes, verbatim)", file.mod_name,
                              file.archive_path, size);
            continue;
        }

        std::vector<uint8_t> bytes;
        {
            std::ifstream input(file.source, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(input),
                         std::istreambuf_iterator<char>());
        }
        if (bytes.size() != static_cast<size_t>(size)) {
            LARECOMP_APP_ERROR("[mods] {}/files/{}: cannot read", file.mod_name,
                               file.archive_path);
            continue;
        }

        // Plain file or resource?
        //
        // A plain file goes in with the flag word equal to its size and nothing
        // else, which is the shape every uncompressed file in the shipped
        // archive has. A resource cannot: the engine reads its segment sizes out
        // of that same word, so it has to carry the real flag and its type.
        //
        // Both arrive here as a file starting with the RSC5 magic, and the
        // compression bit says which is which:
        //
        //   bit30 set   - a resource straight out of an archive, header and LZX
        //                 stream intact. It is already exactly what the engine
        //                 streams, so it goes through untouched.
        //   bit30 clear - segments the mod built itself, behind a 16-byte header
        //                 that only exists to name the type and flag. Those are
        //                 packed here into a real RSC5 file.
        //
        // The segments cannot simply be stored as they are. Every resource in
        // the shipped archives is an RSC5 container -- header, XCompress marker,
        // LZX stream -- and the streamer reads it as one; handing it bare
        // segments instead loads nothing, which is a black showroom picture
        // rather than an error.
        uint32_t flag = static_cast<uint32_t>(bytes.size());
        uint32_t resource_type = 0;

        // Checked on the file as the mod ships it, behind the LARC wrapper if it
        // has one. A faulty picture is left out: the log and a pop-up say why,
        // and its path stays free for the game's own copy or a later mod's.
        {
            const size_t skip = bytes.size() > kRsc5HeaderSize &&
                                        LoadBE32(bytes.data()) == kLarcMagic
                                    ? kRsc5HeaderSize
                                    : 0;
            PictureProblem problem;
            if (FindPictureProblem(file.archive_path, bytes.data() + skip, bytes.size() - skip,
                                   problem)) {
                const bool broken = problem.fault == PictureFault::kBadTextureObject;
                if (broken) {
                    LARECOMP_APP_ERROR("[mods] {}/files/{}: REFUSED, broken picture file: the "
                                       "texture object holds {:#010x} where the block map "
                                       "pointer goes (0 in the game's own files), and loading "
                                       "it would crash the game",
                                       file.mod_name, file.archive_path, problem.value);
                } else {
                    LARECOMP_APP_ERROR("[mods] {}/files/{}: REFUSED, wrong texture name inside "
                                       "the picture dictionary: it holds \"{}\" and the game "
                                       "looks up \"{}\" (renaming the .xtd is not enough)",
                                       file.mod_name, file.archive_path, problem.carried,
                                       problem.expected);
                }
                const char* problem_line = broken
                                               ? "Broken texture data: it would crash the game"
                                               : "Wrong texture name inside the file";
                if (!larecomp::settings::model_mods_load_refused.Get()) {
                    mcla::ui::ReportRefusedModFile(file.mod_name, file.archive_path, problem_line);
                    continue;
                }
                LARECOMP_APP_WARN("[mods] WARNING: {}/files/{}: loaded anyway, "
                                  "model_mods_load_refused is on",
                                  file.mod_name, file.archive_path);
                mcla::ui::ReportForcedModFile(file.mod_name, file.archive_path, problem_line);
            }
        }

        // A compressed resource that goes in as it is gets the one check the game
        // stops on. A refused file is left out and the game keeps its own copy.
        const auto check_marker = [&]() -> bool {
            uint32_t marker = 0;
            std::string marker_error;
            const MarkerFix fix = FixXCompressMarker(bytes, flag, marker, marker_error);
            if (fix == MarkerFix::kRefused) {
                LARECOMP_APP_ERROR("[mods] {}/files/{}: compressed resource with XCompress "
                                   "marker {:#010x} refused: {}",
                                   file.mod_name, file.archive_path, marker, marker_error);
                if (!larecomp::settings::model_mods_load_refused.Get()) return false;
                LARECOMP_APP_WARN("[mods] WARNING: {}/files/{}: loaded anyway, "
                                  "model_mods_load_refused is on",
                                  file.mod_name, file.archive_path);
                mcla::ui::ReportForcedModFile(file.mod_name, file.archive_path,
                                              "Compressed data the game stops on");
                return true;
            }
            if (fix == MarkerFix::kRepaired) {
                LARECOMP_APP_INFO("[mods] {}/files/{}: XCompress marker {:#010x} rewritten "
                                  "to 0x0ff512ef (the stream decompresses whole)",
                                  file.mod_name, file.archive_path, marker);
            }
            return true;
        };

        if (bytes.size() > kRsc5HeaderSize && LoadBE32(bytes.data()) == kLarcMagic) {
            resource_type = LoadBE32(bytes.data() + 4);
            flag = LoadBE32(bytes.data() + 8);
            bytes.erase(bytes.begin(), bytes.begin() + kRsc5HeaderSize);

            // An uncompressed resource IS readable -- sub_821BC140 has a branch
            // for it that skips the inflater and reads each destination chunk
            // straight out of the file -- but only in a precise shape: the
            // payload at offset twelve and the entry exactly 12 + virtual +
            // physical bytes long, because pgStreamer::Read measures an
            // uncompressed request against the entry's own size. This path
            // ships what it is handed, unchanged, so it cannot produce that
            // shape. BuildRsc5File can, and the branch below routes through it.
            if ((flag & 0xC0000000u) == 0x80000000u) {
                LARECOMP_APP_ERROR("[mods] {}/files/{}: flag {:#010x} marks an uncompressed "
                                   "resource, which this path ships unchanged and so cannot "
                                   "lay out -- ship the bare segments behind an RSC5 header "
                                   "instead and they will be packed",
                                   file.mod_name, file.archive_path, flag);
                continue;
            }
            if ((flag & 0xC0000000u) == 0xC0000000u) {
                if (bytes.size() <= 20 || LoadBE32(bytes.data()) != kRsc5Magic) {
                    LARECOMP_APP_ERROR("[mods] {}/files/{}: the LARC file holds a compressed "
                                       "resource without its RSC5 header -- left out",
                                       file.mod_name, file.archive_path);
                    continue;
                }
                if (!check_marker()) continue;
            }
            // A plain file has no type: the archive keeps that field for the
            // low bits of the file's offset.
            if ((flag & 0x80000000u) == 0 && resource_type != 0) {
                LARECOMP_APP_INFO("[mods] {}/files/{}: LARC type {} ignored on a plain file",
                                  file.mod_name, file.archive_path, resource_type);
                resource_type = 0;
            }
        } else if (bytes.size() > kRsc5HeaderSize && LoadBE32(bytes.data()) == kRsc5Magic) {
            resource_type = LoadBE32(bytes.data() + 4);
            flag = LoadBE32(bytes.data() + 8);

            if ((flag & 0x40000000u) == 0) {
                Rsc5Resource resource;
                resource.type = resource_type;
                resource.flag = flag;
                resource.virtual_size = (flag & 0x7FFu) << (((flag >> 11) & 0xFu) + 8);
                resource.physical_size = ((flag >> 15) & 0x7FFu) << (((flag >> 26) & 0xFu) + 8);

                const size_t expected = kRsc5HeaderSize +
                                        static_cast<size_t>(resource.virtual_size) +
                                        resource.physical_size;
                if (bytes.size() != expected) {
                    LARECOMP_APP_ERROR("[mods] {}/files/{}: flag {:#010x} wants {} bytes of "
                                       "segments, the file carries {}",
                                       file.mod_name, file.archive_path, flag,
                                       expected - kRsc5HeaderSize,
                                       bytes.size() - kRsc5HeaderSize);
                    continue;
                }

                resource.data.assign(bytes.begin() + kRsc5HeaderSize, bytes.end());

                // The segments are bare here, so sizes the game cannot place are padded
                // now (BuildRsc5File refuses a flag like that).
                const bool repair = larecomp::settings::model_mods_repair_placement.Get();
                const PlacementOutcome vetted = VetBareResource(
                    resource, repair, larecomp::settings::model_mods_load_refused.Get());
                if (!ReportPlacement(vetted, file.mod_name, file.archive_path,
                                     file.mod_name + "/files/" + file.archive_path, resource.flag)) {
                    continue;
                }
                flag = resource.flag;
                const bool require_placeable =
                    repair && vetted.verdict != PlacementVerdict::kLetThrough;

                std::vector<uint8_t> packed;
                std::string pack_error;
                if (!BuildRsc5File(resource, packed, flag, pack_error, require_placeable)) {
                    LARECOMP_APP_ERROR("[mods] {}/files/{}: cannot pack resource: {}",
                                       file.mod_name, file.archive_path, pack_error);
                    continue;
                }
                bytes = std::move(packed);
            } else {
                if (!check_marker()) continue;
            }
        }

        // The resource gate looks at it here, and may pad it or leave it out.
        const Rpf3Added added = writer.Add(file.archive_path, std::move(bytes), flag, resource_type);
        if (!added) continue;
        const size_t stored = static_cast<size_t>(added.size);
        flag = added.flag;
        taken_paths.push_back(std::move(key));
        taken_sources.push_back(file.source);
        if (resource_type) {
            LARECOMP_APP_INFO("[mods] {}: {} ({} bytes, resource type {}, flag {:#010x}, {})",
                              file.mod_name, file.archive_path, stored, resource_type, flag,
                              (flag & 0x40000000u) ? "compressed" : "uncompressed");
        } else {
            LARECOMP_APP_INFO("[mods] {}: {} ({} bytes, verbatim)", file.mod_name,
                              file.archive_path, stored);
        }
    }

    // A garage picture the archive holds is not enough: sub_82213398 reads
    // resources/ui/textures/streamables.xlist at boot and the game finds a
    // picture only by a name listed there, so the photos of a mod's car (showroom,
    // mini showroom, my rides, reward) stayed blank. List them here, over the
    // game's own copy of the list, or over a mod's when one ships it (a vinyl
    // pack does): its names and every picture's go into one list.
    {
        constexpr std::string_view kList = kStreamables;
        constexpr std::string_view kTextures = "resources/ui/textures/";
        constexpr std::string_view kPictures = "resources/ui/textures/garage/dyntextures/";
        std::vector<std::string> names;
        for (const std::string& path : taken_paths) {
            if (path.starts_with(kPictures) && path.ends_with(".xtd")) {
                std::string name = path.substr(kTextures.size());  // "garage/..."
                name.resize(name.size() - 4);
                std::replace(name.begin(), name.end(), '/', '\\');
                names.push_back(std::move(name));
            }
        }
        std::vector<merge::Bytes> lists;
        for (const RawFile& file : own_streamables) {
            std::ifstream input(file.source, std::ios::binary);
            lists.emplace_back(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        }
        if (!names.empty() || !lists.empty()) {
            const std::vector<DlcContent::Version> content =
                InstalledDlc().Versions(std::string(kList));
            std::vector<uint8_t> listed;
            size_t used = 0, added = 0;
            std::string error;
            std::filesystem::path source;
            std::vector<std::string> origins;
            bool done = false;
            if (!lists.empty()) {
                std::vector<std::string> more = names;
                if (!content.empty()) {
                    const auto theirs = merge::StreamableNames(content.back().data);
                    more.insert(more.end(), theirs.begin(), theirs.end());
                }
                done = merge::CombineStreamables(lists, more, listed, used, added, error);
                if (!done) {
                    LARECOMP_APP_ERROR("[mods] cannot add to {}: {}; the copy of {} is used as it is",
                                       kList, error, own_streamables.front().mod_name);
                    listed = lists.front();
                    used = 0;
                    done = true;
                }
                for (const RawFile& file : own_streamables) {
                    const auto more_origins = RawOrigins(file);
                    origins.insert(origins.end(), more_origins.begin(), more_origins.end());
                }
                source = own_streamables[used].source;
            } else {
                std::vector<uint8_t> base;
                Rpf3Reader game_archive;
                Rpf3Entry entry;
                bool have_base = false;
                if (!content.empty()) {
                    base = content.back().data;
                    have_base = true;
                } else {
                    have_base = game_archive.Open(source_archive) && game_archive.Find(kList, entry) &&
                                game_archive.ReadPlainFile(entry, base);
                }
                if (!have_base) {
                    LARECOMP_APP_ERROR("[mods] cannot read the game's {}: the garage pictures of the "
                                       "mods will not show", kList);
                } else if (!merge::AddStreamableNames(base, names, listed, added, error)) {
                    LARECOMP_APP_ERROR("[mods] cannot add the garage pictures to {}: {}", kList,
                                       error);
                } else {
                    done = true;
                }
            }
            if (done) {
                const ModOrigin origin(writer, origins);
                const uint32_t listed_size = static_cast<uint32_t>(listed.size());
                writer.Add(std::string(kList), std::move(listed), listed_size, 0);
                taken_paths.push_back(std::string(kList));
                taken_sources.push_back(std::move(source));
                LARECOMP_APP_INFO("[mods] {}: {} name(s) added for the mods' pictures and lists ({} bytes)",
                                  kList, added, listed_size);
            }
        }
    }

    if (!raw_files.empty()) boot::EndPhase();

    if (!larecomp::settings::model_mods_cache.Get()) {
        LARECOMP_APP_INFO("[mods] model_mods_cache is off: every wheel, car and character is "
                          "built again");
    }
    const bool passthrough = larecomp::settings::model_mods_passthrough.Get();
    if (passthrough) {
        LARECOMP_APP_INFO("[mods] passthrough is on: repacking the original geometry, "
                          ".obj meshes are ignored");
    }

    if (!build_list.empty()) boot::BeginPhase("Models", static_cast<int>(build_list.size()));
    const bool use_cache = UseBuildCache(passthrough);
    const BuildCacheKey build_key =
        use_cache && !build_list.empty() ? ModBuildKey(archive) : BuildCacheKey{};
    size_t from_cache = 0;
    const auto characters_started = std::chrono::steady_clock::now();
    for (const auto& mod : build_list) {
        const ModOrigin origin(writer, mod.mod_name);
        boot::Step(mod.asset);
        BuildCacheKey key = build_key;
        bool cacheable = use_cache;
        if (cacheable) {
            key.Add(std::string_view(mod.asset));
            cacheable = AddModelFiles(mod.obj, key);
        }
        CachedStep step(writer, BuiltFile(cache_dir, "character", mod.mod_name, mod.asset),
                        key.value(), cacheable, ReadWarning(mod.mod_name, mod.asset));
        CachedBuild cached;
        if (step.Take(cached)) {
            ++from_cache;
            LARECOMP_APP_INFO("[mods] {} -> {} ({}) from cache", mod.mod_name, mod.asset,
                              cached.summary);
            continue;
        }
        size_t built = 0;
        step.Record(built);
        Mesh mesh;
        std::string error;
        if (!LoadMeshFile(mod.obj, mesh, error)) {
            LARECOMP_APP_ERROR("[mods] {}/{}: {}", mod.mod_name, mod.asset, error);
            continue;
        }
        if (LoadSidecarTextures(mod.obj.parent_path() / kTextureFolder, mesh) != 0) {
            LARECOMP_APP_INFO("[mods] {}/{}: textured from {}/", mod.mod_name, mod.asset,
                              kTextureFolder);
        }
        const size_t triangles = mesh.indices.size() / 3;

        // One atlas per model, built before the mesh is handed to the rewrite:
        // it remaps the UVs, and the rewrite decimates and reorders vertices,
        // after which the primitive boundaries the remap needs are gone.
        Image atlas;
        const bool want_textures = larecomp::settings::model_mods_textures.Get() && !passthrough;
        if (want_textures && !mesh.images.empty()) {
            std::string atlas_error;
            if (!BuildMeshAtlas(mesh, kAtlasCell, atlas, atlas_error)) {
                LARECOMP_APP_ERROR("[mods] {}/{}: {} -- keeping the original textures",
                                   mod.mod_name, mod.asset, atlas_error);
                atlas = Image{};
                step.Spoil();
            } else if (!atlas_error.empty()) {
                LARECOMP_APP_WARN("[mods] {}/{}: {}", mod.mod_name, mod.asset, atlas_error);
            }
        }

        std::string detail;
        for (const std::string& variant : AssetVariants(mod.asset)) {
            const std::string archive_path =
                "resources/character/" + variant + "/" + variant + ".xrsc";
            const std::filesystem::path cache_file = cache_dir / (variant + ".tpl");

            Rsc5Resource resource;
            if (!LoadTemplateCache(cache_file, resource)) {
                // Only the base asset is required; the variants are best effort.
                if (!ExtractTemplate(archive, archive_path, resource, error)) {
                    if (variant == mod.asset) {
                        step.Spoil();
                        LARECOMP_APP_ERROR("[mods] {}/{}: {}", mod.mod_name, variant, error);
                    }
                    continue;
                }
                SaveTemplateCache(cache_file, resource);
            }

            RewriteStats stats;
            const int32_t configured_bone = larecomp::settings::model_mods_bone.Get();
            const uint32_t bone = configured_bone == -2  ? kSlotOneTest
                                  : configured_bone < 0 ? kAutomaticBone
                                                        : static_cast<uint32_t>(configured_bone);
            MeshOffset offset;
            offset.x = static_cast<float>(larecomp::settings::model_mods_offset_x.Get());
            offset.y = static_cast<float>(larecomp::settings::model_mods_offset_y.Get());
            offset.z = static_cast<float>(larecomp::settings::model_mods_offset_z.Get());
            offset.yaw = static_cast<float>(larecomp::settings::model_mods_yaw.Get());
            offset.pitch = static_cast<float>(larecomp::settings::model_mods_pitch.Get());
            offset.roll = static_cast<float>(larecomp::settings::model_mods_roll.Get());
            offset.scale = static_cast<float>(larecomp::settings::model_mods_scale.Get());
            offset.proportions = static_cast<float>(larecomp::settings::model_mods_proportions.Get());
            offset.decimate = larecomp::settings::model_mods_decimate.Get();
            offset.submeshes = larecomp::settings::model_mods_submeshes.Get();
            offset.weight_smoothing = larecomp::settings::model_mods_weight_smoothing.Get();
            offset.anchor_bones = larecomp::settings::model_mods_anchor_bones.Get();
            offset.grow_buffers = larecomp::settings::model_mods_grow.Get();
            offset.grow_probe = larecomp::settings::model_mods_grow_probe.Get();
            offset.grow_slack = larecomp::settings::model_mods_grow_slack.Get();
            offset.diagnose = larecomp::settings::model_mods_diag.Get();
            if (!passthrough &&
                !RewriteDrawableGeometry(resource, mesh, bone, offset, error, &stats)) {
                // Like a variant with no template: best effort. The base asset
                // is the one whose failure keeps the build out of the cache.
                if (variant == mod.asset) step.Spoil();
                LARECOMP_APP_ERROR("[mods] {}/{}: {}", mod.mod_name, variant, error);
                continue;
            }
            WriteDiagnostics(cache_dir, mod.mod_name, variant, stats);
            if (!atlas.empty() && stats.shader != 0xFFFFFFFFu) {
                TextureStats texture;
                if (ReplaceShaderDiffuse(resource, stats.shader, atlas, error, &texture)) {
                    if (variant == mod.asset) {
                        detail += (detail.empty() ? "" : ", ") + texture.name + " " +
                                  std::to_string(texture.width) + "x" +
                                  std::to_string(texture.height) + " + " +
                                  std::to_string(texture.levels) + " mip(s) replaced on shader " +
                                  std::to_string(stats.shader);
                    }
                } else {
                    step.Spoil();
                    LARECOMP_APP_ERROR("[mods] {}/{}: texture not replaced: {}", mod.mod_name,
                                       variant, error);
                }
            }
            if (variant == mod.asset && stats.bones == 0) {
                // Worth saying out loud: the model is in, but nothing will move
                // it. A glTF can carry a skeleton and still leave JOINTS_0 off
                // its primitives, and then there is nothing to skin with.
                detail += (detail.empty() ? "" : ", ") +
                          std::string("no per-vertex weights, riding one bone rigidly");
            }
            if (variant == mod.asset && stats.bones > 0) {
                detail += (detail.empty() ? "" : ", ") + std::to_string(stats.bones) +
                          " bone(s) skinned, heaviest maps to bone " +
                          std::to_string(stats.first_bone);
            }
            if (stats.decimated) {
                detail += (detail.empty() ? "" : ", ") + variant + " decimated to " +
                          std::to_string(stats.triangles) + " tris";
            }
            if (variant == mod.asset && stats.submeshes > 1) {
                detail += (detail.empty() ? "" : ", ") + std::to_string(stats.submeshes) +
                          " submeshes used";
            }

            std::string pad_error;
            if (!passthrough && !PadResourceTail(resource, kResourceTailSlack, pad_error)) {
                step.Spoil();
                LARECOMP_APP_ERROR("[mods] {}/{}: {}", mod.mod_name, variant, pad_error);
            }

            std::vector<uint8_t> file;
            uint32_t flag = 0;
            if (!BuildRsc5File(resource, file, flag, error)) {
                step.Spoil();
                LARECOMP_APP_ERROR("[mods] {}/{}: {}", mod.mod_name, variant, error);
                continue;
            }

            writer.Add(archive_path, std::move(file), flag, resource.type);
            ++built;
        }

        if (built > 0) {
            step.Summary(std::format("{} tris, {} variant(s)", triangles, built));
            LARECOMP_APP_INFO("[mods] {} -> {} ({} tris, {} variant(s)){}{}", mod.mod_name,
                              mod.asset, triangles, built, detail.empty() ? "" : " -- ", detail);
        }
    }

    if (!build_list.empty()) {
        LARECOMP_APP_INFO("[mods] characters: {} of {} from cache, {} ms", from_cache,
                          build_list.size(),
                          std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - characters_started)
                              .count());
    }
    if (!build_list.empty()) boot::EndPhase();

    if (!rim_mods.empty())
        BuildRimMods(rim_mods, archive, cache_dir, passthrough, writer, kRimKind);
    if (!tire_mods.empty())
        BuildRimMods(tire_mods, archive, cache_dir, passthrough, writer, kTireKind);
    if (!car_mods.empty())
        BuildVehicleMods(car_mods, archive, cache_dir, passthrough, writer);
    AddRimStandIns(rim_plan.stand_ins, rim_mods, source_archive, writer);

    // One path twice and Write refuses the whole archive, which is every mod
    // lost over a single file. The first entry is the one kept: raw files go in
    // before anything is built, so a file the mod ships itself wins.
    for (const std::string& path : writer.DropRepeats()) {
        LARECOMP_APP_ERROR("[mods] {} is in the archive twice; the first one is kept", path);
    }
    if (merge_open) HideCarsWithoutModel(merge_archive, raw_files, writer);

    const std::filesystem::path mod_archive = game_root / kModArchiveName;
    size_t music_archives = 0;
    for (const Rpf3Writer& shard : music_writers)
        if (!shard.empty()) ++music_archives;
    boot::BeginPhase("Archive", static_cast<int>(music_archives + 1));

    if (writer.empty()) {
        // Leaving a stale archive behind would silently keep an old mod alive.
        RemoveArchive(mod_archive);
        for (size_t i = 0; i < kMaxMusicArchives; ++i)
            RemoveArchive(game_root / MusicArchiveName(i));
        LARECOMP_APP_ERROR("[mods] nothing built, model replacement disabled");
        boot::EndPhase();
        return;
    }

    // The shards are independent files, so they are written side by side. Only
    // the ones that changed cost anything (WriteIfChanged). Two at a time: more
    // only helps on an SSD and costs seeks on a spinning disk.
    if (LeaveOutModsBeyondArchive(writer)) {
        g_rebuild = true;
        boot::EndPhase();
        return;
    }
    const auto archive_started = std::chrono::steady_clock::now();
    {
        std::array<char, kMaxMusicArchives> failed_shard{};
        std::atomic<size_t> next_shard{0};
        auto worker = [&]() {
            for (size_t i = next_shard++; i < kMaxMusicArchives; i = next_shard++) {
                if (music_writers[i].empty()) continue;
                const std::string name = MusicArchiveName(i);
                if (!music_writers[i].WriteIfChanged(game_root / name)) failed_shard[i] = 1;
                boot::Step(name);
            }
        };
        const size_t thread_count = std::clamp<size_t>(std::thread::hardware_concurrency(), 1, 2);
        std::vector<std::thread> threads;
        for (size_t t = 1; t < thread_count; ++t) threads.emplace_back(worker);
        worker();
        for (std::thread& thread : threads) thread.join();

        for (size_t i = 0; i < kMaxMusicArchives; ++i) {
            if (music_writers[i].empty()) continue;
            if (failed_shard[i]) {
                LARECOMP_APP_ERROR("[music] cannot write {}",
                                   (game_root / MusicArchiveName(i)).string());
                boot::EndPhase();
                return;
            }
            g_archives_to_mount.push_back(MusicArchiveName(i));
            g_archive_origins.push_back(music_writers[i].Origins());
        }
    }
    if (!writer.WriteIfChanged(mod_archive)) {
        LARECOMP_APP_ERROR("[mods] cannot write {}", mod_archive.string());
        boot::EndPhase();
        return;
    }
    boot::Step(kModArchiveName);
    boot::EndPhase();
    LARECOMP_APP_INFO("[mods] archives written in {} ms",
                      std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - archive_started).count());

    for (size_t i = 0; i < kMaxMusicArchives; ++i) {
        if (!music_writers[i].empty()) continue;
        RemoveArchive(game_root / MusicArchiveName(i));
    }

    if (g_wheel_memory.wheels != 0) {
        LARECOMP_APP_INFO("[mods] {} wheel(s) load in {:.1f} MiB instead of {:.1f}", g_wheel_memory.wheels.load(),
                          double(g_wheel_memory.after) / 1048576.0, double(g_wheel_memory.before) / 1048576.0);
    }
    g_archives_to_mount.push_back(kModArchiveName);
    g_archive_origins.push_back(writer.Origins());
    g_mod_archive_path = mod_archive;
    g_mod_entry_sources = writer.Sources();
    g_mod_archive_ready = true;
    g_mods_add_files = true;
    LARECOMP_APP_INFO("[mods] {} with {} replacement(s) and {} music archive(s), mounted last",
                       kModArchiveName, writer.size(), music_archives);

    // The first mod to ship a path is the one packed (the check above), so it is the one listed.
    for (size_t i = 0; i < taken_paths.size() && i < taken_sources.size(); ++i)
        g_raw_file_sources.emplace(taken_paths[i], taken_sources[i]);
}

}  // namespace

namespace archive_build {
void Reset() {
    g_mod_archive_ready = false;
    g_mods_add_files = false;
    g_archives_to_mount.clear();
    g_archive_origins.clear();
}
void BuildEnabled() {
    // Built again without the mods that did not fit.
    do {
        g_rebuild = false;
        Reset();
        g_wheel_memory.wheels = 0;
        g_wheel_memory.before = 0;
        g_wheel_memory.after = 0;
        BuildModArchivesEnabled();
    } while (g_rebuild);
}
}  // namespace archive_build

void Init() {
    // Called from OnPostSetup (through the boot progress overlay) and again
    // from InitHooks, which is where it used to live. Building twice would
    // rewrite the archive under a game that has already been told to mount it.
    static bool built = false;
    if (built) return;
    built = true;

    BuildModArchives();

    // The GT-R the game leaves out. After the mods, so it is made from the files
    // their archive ends up with.
    auto* runtime = REX_RUNTIME();
    if (!runtime || !larecomp::settings::restore_gtr_r35.Get()) return;
    const std::filesystem::path game_root = runtime->GetTitlePaths().game_root.Get();
    gtr::Prepare(game_root,
                 g_mod_archive_ready ? game_root / kModArchiveName : std::filesystem::path());
}

const char* CheckTestDrive(std::string_view name, uint64_t capacity) {
    if (!g_mod_archive_ready) return nullptr;
    // The mounted archives are fixed for the session. Read their indexes once,
    // without unpacking a car or guessing what a conversion put in the cache.
    static auto& mods = larecomp::Leak<Rpf3Reader>();
    static auto& stock = larecomp::Leak<Rpf3Reader>();
    static const bool opened = mods.Open(g_mod_archive_path) &&
                               stock.Open(g_mod_archive_path.parent_path() / kSourceArchiveName);
    if (!opened) return nullptr;
    const auto shipped = [](const std::string& path) {
        Rpf3Entry entry;
        return stock.Find(path, entry) || InstalledDlc().Has(path);
    };
    return CheckShowroomModel(name, capacity, shipped, [](const std::string& path) -> std::optional<uint32_t> {
        Rpf3Entry entry;
        if (mods.Find(path, entry)) return entry.flag;
        if (InstalledDlc().Has(path)) return 0u;  // present, size unknown
        if (stock.Find(path, entry)) return entry.flag;
        return std::nullopt;
    });
}

std::vector<std::string> ModsWithData(std::span<const uint8_t> bytes) {
    if (!g_mod_archive_ready) return {};
    const auto at = larecomp::damaged::FindInFile(g_mod_archive_path, bytes);
    Rpf3Reader archive;
    if (!at || !archive.Open(g_mod_archive_path)) return {};
    return ModsAtOffset(archive, g_mod_entry_sources, *at);
}

std::filesystem::path ModRawFile(std::string_view archive_path) {
    if (!g_mod_archive_ready) return {};
    std::string key(archive_path);
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto found = g_raw_file_sources.find(key);
    return found == g_raw_file_sources.end() ? std::filesystem::path() : found->second;
}

}  // namespace mc::modloader
