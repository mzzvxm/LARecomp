// What a car of the base game has and vp_nsn_gtr_08 lacks, and where each comes
// from.
//
//   vehicle.lst, performance samples   an entry appended (gtr_lists.h: samples go in _0)
//   wheel_models0007.list              its own wheel, after every other
//   ui/mc4stringtable_0003.strtbl      its two names
//   game.dat                           the 350Z's records under the GT-R's names
//   tune/camera (11 files)             the game's vpd_nsn_gtr_08 cameras
//   showroom and reward pictures       the vpd_ ones, renamed inside
//   streamables.xlist                  those pictures listed
//   vp_nsn_gtr_08.xct                  the R8's tune with the changed words
//   vp_nsn_gtr_08.xcc                  the Eclipse's config with the changed words
//   vp_nsn_gtr_08.Garage               garage camera and vinyl values
//   exterior.gtun, Parts.gtun          written here
//
// Each is handed over when the game asks for it, as a path of its own memory
// device, "memory:$<hex address>,<size>,<free on close>:<name>", which both the
// file streams and the resource streamer read (vtable 0x82012914).
//
//   sub_821BDF20  fiStream::Open(path, read only): r3 = path.
//   sub_821BCE68  pgStreamer::Open(path, &size, version): r3 = path.
//   sub_821CA100  asset manager lookup: r4 = the full path it fills, r5 = its
//                 room. Returns whether the file is there.
#include "gtr_restore.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "content_merge.h"
#include "dlc_content.h"
#include "gtr_lists.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/music/audio_dat.h"
#include "modloader.h"
#include "rpf3.h"
#include "rsc5.h"
#include "settings/immortal.h"
#include "stream_files.h"
#include "xcompress.h"

namespace mc::modloader::gtr {
namespace {

using Bytes = std::vector<uint8_t>;

struct Word {
    uint32_t offset;
    uint32_t value;
};

struct Setting {
    const char* key;
    const char* value;
};

#include "gtr_restore_data.inc"

constexpr const char* kCar = "vp_nsn_gtr_08";
constexpr const char* kLeftover = "vpd_nsn_gtr_08";  // the car's unused second name
constexpr const char* kRim = "whl_stk_nsn_gtr_08";
constexpr const char* kConfigPath = "resources/vehicle/configs/vp_nsn_gtr_08.xcc";

constexpr uint32_t kTuneSize = 32768;
constexpr size_t kConfigSize = 8176;
constexpr size_t kConfigName = 0x1FAD;  // two char[32]
constexpr size_t kConfigNameRoom = 32;
constexpr size_t kConfigRim = 0x844;

constexpr const char* kVehicleEntry =
    "Vehicle\r\n"
    "{\r\n"
    "\tName\t\tvp_nsn_gtr_08\r\n"
    "\tPoliceDesc\tvp_nsn_gtr_08\r\n"
    "\tClass\t\tTUNER\r\n"
    "\tManufacturer\tNissan\r\n"
    "\tGroup\t\tB0\r\n"
    "\tUnlockingGroup \tA0\r\n"
    "\tDistrictFilter\tHollywood\r\n"
    "\tDistrictFilter\tBeaches\r\n"
    "\tDistrictFilter\tHills\r\n"
    "\tDistrictFilter\tDowntown\r\n"
    "\tRoof\t\t0\r\n"
    "\tPlayerOnly\t0\r\n"
    "\tPrice\t\t90000\r\n"
    "\tBaseAccel       0.29\r\n"
    "\tModsAccel       0.44\r\n"
    "\tBaseSpeed       205.00\r\n"
    "\tModsSpeed       235.00\r\n"
    "\tBaseHndlg       0.680\r\n"
    "\tModsHndlg       0.825\r\n"
    "}\r\n";

constexpr const char* kSamples =
    "sample\r\n{\r\n\tname vp_nsn_gtr_08\r\n\tmod 0\r\n\tperformance 0.42\r\n\tspeed 0.52\r\n}\r\n"
    "sample\r\n{\r\n\tname vp_nsn_gtr_08\r\n\tmod 50\r\n\tperformance 0.60\r\n\tspeed 0.63\r\n}\r\n"
    "sample\r\n{\r\n\tname vp_nsn_gtr_08\r\n\tmod 100\r\n\tperformance 0.72\r\n\tspeed 0.74\r\n}\r\n";

constexpr const char* kWheelList =
    "tires\r\n{\r\n\ttir_car\r\n\t{\r\n\t}\r\n\ttir_bike\r\n\t{\r\n\t}\r\n}\r\n\r\n"
    "rims\r\n{\r\n\twhl_stk_nsn_gtr_08\r\n}\r\n\r\nbrakes\r\n{\r\n}\r\n\r\nutility\r\n{\r\n}\r\n";

// The engine sound: record names after the car's, and the car each is taken from.
constexpr std::pair<const char*, const char*> kSounds[] = {
    {"DEFAULT", "VP_NSN_350Z_06"},          {"EFFECT_PARAMS", "VP_NSN_350Z_06"},
    {"ENGINE_XFADER", "VP_NSN_350Z_06"},    {"ONESHOT_PARAMS", "VP_CRY_300C_06"},
    {"O_DEFAULT", "VP_NSN_350Z_06"},        {"O_ENGINE_XFADER", "VP_NSN_350Z_06"},
    {"O_ONESHOT_PARAMS", "VP_NSN_350Z_06"}, {"ENGINE_XFADER_EXH_3", "VP_NSN_350Z_06"},
    {"PROFILE", "VP_NSN_350Z_06"},
};

constexpr const char* kCameras[] = {
    "_boom1.camBoomCS",
    "_boom2.camBoomCS",
    "_boom3.camBoomCS",
    "_bumper.camBoomCS",
    "_cinematic.camTrackCS",
    "_POV.camBoomCS",
    "_reverse.camBoomCS",
    "_replay.mcReplayCamera",
    "_replay.mcReplayCameraFixed",
    "_replay.mcReplayCameraHeli",
    "_replay.mcReplayCameraPolar",
};

constexpr std::pair<const char*, const char*> kPictures[] = {
    {"showroom", "sh_"},
    {"mini_showroom", "msh_"},
    {"rewardvehicles", ""},
};

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

uint32_t LoadBE32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

void StoreBE32(uint8_t* p, uint32_t value) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (24 - 8 * i));
}

constexpr const char* kTuneDonor = "resources/vehicle/vp_aud_r8_08/vp_aud_r8_08.xct";

struct Made {
    std::string path;
    Bytes data;
};

class Maker {
 public:
    bool Open(const std::filesystem::path& archive, const std::filesystem::path& mod_archive) {
        if (!mod_archive.empty()) has_mods_ = mods_.Open(mod_archive);
        return stock_.Open(archive);
    }

    std::vector<Made> made;

    bool Stock(const std::string& path, Bytes& out) const {
        Rpf3Entry entry;
        return stock_.Find(path, entry) && stock_.ReadPlainFile(entry, out);
    }

    bool InMods(const std::string& path) const {
        Rpf3Entry entry;
        return has_mods_ && mods_.Find(path, entry);
    }

    // The copy the game would read without this: the mod archive's, else the
    // content's, else the shipped one.
    bool Current(const std::string& path, Bytes& out) const {
        Rpf3Entry entry;
        if (has_mods_ && mods_.Find(path, entry)) return mods_.ReadPlainFile(entry, out);
        std::vector<DlcContent::Version> content = InstalledDlc().Versions(path);
        if (!content.empty()) {
            out = std::move(content.back().data);
            return true;
        }
        return Stock(path, out);
    }

    bool Fail(const std::string& path, const std::string& why) const {
        LARECOMP_APP_ERROR("[gtr] {}: {}; the GT-R is left out", path, why);
        return false;
    }

    void Put(std::string path, Bytes data) {
        made.push_back(Made{std::move(path), std::move(data)});
    }

    // A whole file of the car's: a mod's copy stays the one in use.
    void Whole(std::string path, Bytes data) {
        if (!InMods(path)) Put(std::move(path), std::move(data));
    }

    void Add(std::string path, const std::string& text) {
        Put(std::move(path), Bytes(text.begin(), text.end()));
    }

    bool Wheels() {
        const std::string path = "tune/vehicle/wheel_models0007.list";
        Bytes list;
        if (!Current(path, list)) {
            Add(path, kWheelList);
            return true;
        }
        std::vector<std::string> rims = merge::RimNames(list);
        for (const std::string& rim : rims)
            if (Lower(rim) == kRim) return true;
        rims.push_back(kRim);
        Bytes out;
        std::string error;
        if (!merge::ReplaceRims(list, rims, out, error)) return Fail(path, error);
        Put(path, std::move(out));
        return true;
    }

    bool Lists();
    bool Names();
    bool Sounds();
    bool Cameras();
    bool Garage();
    bool Tune();
    bool Config();
    bool Pictures();
    bool Streamables();
    bool Listed(std::vector<std::string>& rims) const;

 private:
    // A shipped resource, decompressed.
    bool Resource(const std::string& path, Rsc5Resource& out) const {
        Rpf3Entry entry;
        Bytes file;
        if (!stock_.Find(path, entry) || !stock_.ReadFile(entry, file))
            return Fail(path, "cannot read");
        size_t at = 0, size = 0;
        std::string error;
        if (!ParseRsc5Header(file, out, at, size, error)) return Fail(path, error);
        if (!LzxDecompress(file.data() + at, size, out.data,
                           size_t(out.virtual_size) + out.physical_size))
            return Fail(path, "cannot decompress");
        return true;
    }

    bool AddResource(std::string path, Rsc5Resource& resource) {
        if (InMods(path)) return true;
        Bytes file;
        uint32_t flag = 0;
        std::string error;
        resource.flag &= ~0x40000000u;
        if (!BuildRsc5File(resource, file, flag, error)) return Fail(path, error);
        Put(std::move(path), std::move(file));
        return true;
    }

    Rpf3Reader stock_;
    Rpf3Reader mods_;
    bool has_mods_ = false;
};

// The roster entry and the performance samples, put in the lists the game reads
// them from (gtr_lists.h).
bool Maker::Lists() {
    std::vector<ListFile> lists;
    std::string failed;
    const ReadList read = [this](const std::string& path, Bytes& out) { return Current(path, out); };
    if (!AddToLists(read, kCar, kVehicleEntry, kSamples, lists, failed))
        return Fail(failed, "cannot read");
    for (ListFile& list : lists) Put(std::move(list.path), std::move(list.data));
    return true;
}

// A .strtbl block holding the car's two names, the same in every language.
bool Maker::Names() {
    const std::string path = "ui/mc4stringtable_0003.strtbl";
    constexpr uint32_t kLanguages = 11;
    constexpr std::string_view kName = "2008 GT-R (R35)";
    const std::string keys[] = {kCar, std::string(kCar) + "_shrt"};

    const auto put = [](Bytes& out, uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    };
    Bytes block;
    put(block, static_cast<uint32_t>(std::size(keys)), 4);
    for (const std::string& key : keys) {
        put(block, RageHash(key), 4);
        put(block, 1, 2);  // flags
        put(block, 6, 4);
        for (char c : std::string_view("nofont")) block.push_back(static_cast<uint8_t>(c));
        put(block, static_cast<uint32_t>(kName.size() + 1), 4);
        for (char c : kName) put(block, static_cast<uint8_t>(c), 2);
        put(block, 0, 2);
        put(block, 0x3F800000u, 4);  // scale x, y
        put(block, 0x3F800000u, 4);
        put(block, 0, 2);
    }
    Bytes key_block;
    for (const std::string& key : keys) {
        put(key_block, static_cast<uint32_t>(key.size()), 4);
        key_block.insert(key_block.end(), key.begin(), key.end());
        key_block.push_back(0);
    }
    Bytes table;
    put(table, kLanguages, 4);
    uint32_t at = 4 + 4 * kLanguages + 8 + static_cast<uint32_t>(key_block.size());
    for (uint32_t i = 0; i < kLanguages; ++i, at += static_cast<uint32_t>(block.size()))
        put(table, at, 4);
    put(table, 512, 4);
    put(table, static_cast<uint32_t>(std::size(keys)), 4);
    table.insert(table.end(), key_block.begin(), key_block.end());
    for (uint32_t i = 0; i < kLanguages; ++i) table.insert(table.end(), block.begin(), block.end());

    Bytes base, out;
    std::string error;
    if (!Current(path, base)) return Fail(path, "cannot read");
    if (!merge::MergeStringTable(nullptr, base, table, out, error)) return Fail(path, error);
    Put(path, std::move(out));
    return true;
}

bool Maker::Sounds() {
    const std::string path = "audio/x360/config/game.dat";
    Bytes blob;
    if (!Current(path, blob)) return Fail(path, "cannot read");
    music::AudioDat dat;
    std::string error;
    if (!dat.Parse(blob, error)) return Fail(path, error);
    for (const auto& [kind, donor] : kSounds) {
        const std::string name = std::string("VP_NSN_GTR_08_") + kind;
        if (dat.IndexOf(name) >= 0) continue;
        Bytes record = dat.Record(std::string(donor) + "_" + kind);
        if (record.size() < 9) return Fail(path, std::string("no ") + donor + "_" + kind);
        std::fill(record.begin() + 5, record.begin() + 9, uint8_t{0});
        dat.AddObject(name, std::move(record));
    }
    Put(path, dat.Serialize());
    return true;
}

bool Maker::Cameras() {
    for (const char* camera : kCameras) {
        const std::string from = std::string("tune/camera/") + kLeftover + camera;
        Bytes data;
        if (!Current(from, data)) return Fail(from, "cannot read");
        Whole(std::string("tune/camera/") + kCar + camera, std::move(data));
    }
    return true;
}

bool Maker::Garage() {
    const std::string path = std::string("tune/garage/") + kCar + ".Garage";
    Bytes data;
    if (!Current(path, data)) return Fail(path, "cannot read");
    std::string text(data.begin(), data.end());
    for (const Setting& setting : kGarage) {
        const std::string line = std::string("  ") + setting.key + " " + setting.value;
        size_t at = 0;
        bool found = false;
        while ((at = text.find(setting.key, at)) != std::string::npos) {
            const size_t end = at + std::strlen(setting.key);
            if ((at == 0 || std::isspace(static_cast<unsigned char>(text[at - 1]))) &&
                end < text.size() && (text[end] == ' ' || text[end] == '\t')) {
                const size_t start = text.rfind('\n', at) + 1;
                size_t stop = text.find_first_of("\r\n", at);
                if (stop == std::string::npos) stop = text.size();
                text.replace(start, stop - start, line);
                found = true;
                break;
            }
            at = end;
        }
        if (!found) {
            const size_t brace = text.rfind('}');
            if (brace == std::string::npos) return Fail(path, "not a garage tune");
            text.insert(brace, line + "\r\n");
        }
    }
    Add(path, text);
    const std::string_view exterior = kExteriorTune, parts = kPartsTune;
    Whole(std::string("tune/garage/") + kCar + "_exterior.gtun",
          Bytes(exterior.begin(), exterior.end()));
    Whole(std::string("tune/garage/") + kCar + "_Parts.gtun", Bytes(parts.begin(), parts.end()));
    return true;
}

bool Maker::Tune() {
    Rsc5Resource tune;
    const std::string donor = kTuneDonor;
    if (!Resource(donor, tune)) return false;
    if (tune.data.size() != kTuneSize) return Fail(donor, "not the expected tune");
    for (const Word& word : kTuneWords) StoreBE32(tune.data.data() + word.offset, word.value);
    return AddResource(std::string("resources/vehicle/") + kCar + "/" + kCar + ".xct", tune);
}

bool Maker::Config() {
    const std::string donor = "resources/vehicle/configs/vp_mit_eclipse_99.xcc";
    Bytes config;
    if (!Stock(donor, config)) return Fail(donor, "cannot read");
    if (config.size() != kConfigSize) return Fail(donor, "not the expected car config");
    for (const Word& word : kConfigWords) StoreBE32(config.data() + word.offset, word.value);
    for (size_t field = 0; field < 2; ++field) {
        uint8_t* name = config.data() + kConfigName + field * kConfigNameRoom;
        std::memset(name, 0xCD, kConfigNameRoom);
        std::memcpy(name, kCar, std::strlen(kCar) + 1);
    }
    // The car's own wheel: its place in the lists, or the garage draws none
    // until the car has been driven (ResolveConfigRim).
    config[kConfigRim] = 0xFF;
    std::vector<std::string> rims;
    if (!Listed(rims) || ResolveConfigRim(config, rims) < 0)
        return Fail(kConfigPath, "its wheel is not in the lists");
    Put(kConfigPath, std::move(config));
    return true;
}

// Every rim in the order the game numbers them, with the list Wheels() made.
bool Maker::Listed(std::vector<std::string>& rims) const {
    for (int i = 0; i <= 7; ++i) {
        const std::string path = i ? "tune/vehicle/wheel_models000" + std::to_string(i) + ".list"
                                   : std::string("tune/vehicle/wheel_models.list");
        Bytes list;
        const auto own = std::find_if(made.begin(), made.end(),
                                      [&](const Made& file) { return file.path == path; });
        if (own != made.end())
            list = own->data;
        else if (!Current(path, list))
            continue;
        for (std::string& rim : merge::RimNames(list)) rims.push_back(Lower(std::move(rim)));
    }
    return !rims.empty();
}

// Writes `to` over `from` in every name that holds it, and follows the change in
// the name hashes of the dictionary.
void Rename(Bytes& data, const std::string& from, const std::string& to) {
    std::vector<std::pair<uint32_t, uint32_t>> hashes;
    auto at = data.begin();
    while ((at = std::search(at, data.end(), from.begin(), from.end())) != data.end()) {
        const auto printable = [](uint8_t c) { return c >= 0x20 && c < 0x7F; };
        size_t start = static_cast<size_t>(at - data.begin()), end = start + from.size();
        const size_t found = start;
        while (start > 0 && printable(data[start - 1])) --start;
        while (end < data.size() && printable(data[end])) ++end;
        const std::string before(data.begin() + start, data.begin() + end);
        std::string after = before;
        after.replace(found - start, from.size(), to);
        std::memcpy(data.data() + start, after.data(), after.size());
        std::memset(data.data() + start + after.size(), 0, before.size() - after.size());
        const auto stem = [](const std::string& name) { return name.substr(0, name.rfind('.')); };
        hashes.emplace_back(RageHash(before), RageHash(after));
        hashes.emplace_back(RageHash(stem(before)), RageHash(stem(after)));
        at = data.begin() + static_cast<std::ptrdiff_t>(end);
    }
    for (const auto& [old_hash, new_hash] : hashes)
        for (size_t i = 0; i + 4 <= data.size(); i += 4)
            if (LoadBE32(data.data() + i) == old_hash) StoreBE32(data.data() + i, new_hash);
}

bool Maker::Pictures() {
    for (const auto& [folder, prefix] : kPictures) {
        const std::string dir = std::string("resources/ui/textures/garage/dyntextures/") + folder +
                                "/" + prefix;
        Rsc5Resource picture;
        if (!Resource(dir + kLeftover + ".xtd", picture)) return false;
        Rename(picture.data, kLeftover, kCar);
        if (!AddResource(dir + kCar + ".xtd", picture)) return false;
    }
    return true;
}

// The game finds a garage picture only by a name this list holds.
bool Maker::Streamables() {
    const std::string path = "resources/ui/textures/streamables.xlist";
    std::vector<std::string> names;
    for (const auto& [folder, prefix] : kPictures)
        names.push_back(std::string("garage\\dyntextures\\") + folder + "\\" + prefix + kCar);
    Bytes base, listed;
    size_t added = 0;
    std::string error;
    if (!Current(path, base)) return Fail(path, "cannot read");
    if (!merge::AddStreamableNames(base, names, listed, added, error)) return Fail(path, error);
    if (added) Put(path, std::move(listed));
    return true;
}

// A file of the car, and the guest "memory:" path of its copy once asked for.
struct Served {
    Bytes data;
    uint32_t path = 0;
};

constexpr uint32_t kPathRoom = 160;

// Filled by Prepare, before guest code runs; only `path` changes after that.
std::map<std::string, Served>& g_files = larecomp::Leak<std::map<std::string, Served>>();
std::mutex g_mutex;

// The guest "memory:" path to hand over in place of `asked`, or 0 when it is not
// one of the car's files.
uint32_t Redirect(const uint8_t* base, uint32_t asked) {
    if (g_files.empty() || !asked) return 0;
    std::string name;
    for (int i = 0; i < 300 && base[asked + i]; ++i) {
        const char c = static_cast<char>(base[asked + i]);
        name.push_back(c == '\\' ? '/' : c);
    }
    name = Lower(std::move(name));
    if (name.starts_with("memory:")) return 0;
    const auto found = std::find_if(g_files.begin(), g_files.end(), [&](const auto& file) {
        const std::string& key = file.first;
        return name.ends_with(key) &&
               (name.size() == key.size() || name[name.size() - key.size() - 1] == '/');
    });
    if (found == g_files.end()) return 0;

    std::lock_guard<std::mutex> lock(g_mutex);
    Served& file = found->second;
    if (file.path) return file.path;
    auto* memory = larecomp::guest::AddressSpace();
    const uint32_t size = static_cast<uint32_t>(file.data.size());
    const uint32_t block = memory ? memory->SystemHeapAlloc(kPathRoom + size, 0x10) : 0;
    if (!block) return 0;
    uint8_t* host = memory->TranslateVirtual<uint8_t*>(block);
    std::memcpy(host + kPathRoom, file.data.data(), size);
    const std::string leaf = found->first.substr(found->first.rfind('/') + 1);
    std::snprintf(reinterpret_cast<char*>(host), kPathRoom, "memory:$%08X,%u,0:%s",
                  block + kPathRoom, unsigned(size), leaf.c_str());
    file.path = block;
    LARECOMP_APP_INFO("[gtr] {} handed to the game from memory", found->first);
    return block;
}

}  // namespace

void Prepare(const std::filesystem::path& game_root, const std::filesystem::path& mod_archive) {
    Maker maker;
    if (!maker.Open(game_root / "xarchive_cache.rpf", mod_archive)) {
        LARECOMP_APP_ERROR("[gtr] cannot open the game's archive; the GT-R is left out");
        return;
    }
    if (maker.InMods(kConfigPath) || InstalledDlc().Has(kConfigPath)) {
        LARECOMP_APP_INFO("[gtr] a mod or content package already brings the GT-R; left to it");
        return;
    }
    // All of it or none: a listed car with a file missing stops the game.
    if (!maker.Lists() || !maker.Wheels() || !maker.Names() || !maker.Sounds() || !maker.Cameras() ||
        !maker.Garage() || !maker.Tune() || !maker.Config() || !maker.Pictures() ||
        !maker.Streamables())
        return;

    for (Made& file : maker.made) g_files[Lower(file.path)].data = std::move(file.data);
    LARECOMP_APP_INFO("[gtr] Nissan GT-R (R35) restored: {} file(s) held in memory",
                      g_files.size());
}

bool StockTune(const Rpf3Reader& stock, std::string_view car, std::vector<uint8_t>& out) {
    if (car != kCar) return false;
    Rpf3Entry entry;
    Bytes file;
    Rsc5Resource tune;
    std::string error;
    if (!stock.Find(kTuneDonor, entry) || !stock.ReadFile(entry, file) || !ReadRsc5File(file, tune, error) ||
        tune.data.size() != kTuneSize)
        return false;
    for (const Word& word : kTuneWords) StoreBE32(tune.data.data() + word.offset, word.value);
    out = std::move(tune.data);
    return true;
}

std::string_view StockSamples() { return kSamples; }

}  // namespace mc::modloader::gtr

#ifndef REXGLUE_HAS_XEO3_TARGET
REX_EXTERN(__imp__rex_sub_821BDF20);  // fiStream::Open
REX_EXTERN(__imp__rex_sub_821BCE68);  // pgStreamer::Open
REX_EXTERN(__imp__rex_sub_821BD3C8);  // pgStreamer initialization
REX_EXTERN(__imp__rex_sub_821CA100);  // asset manager lookup

extern "C" REX_FUNC(rex_sub_821BDF20) {
    if (const uint32_t path = mc::modloader::gtr::Redirect(base, ctx.r3.u32)) ctx.r3.u64 = path;
    __imp__rex_sub_821BDF20(ctx, base);
}

// The open-file table is larger when the mods' archive is mounted (stream_files.h).
extern "C" REX_FUNC(rex_sub_821BD3C8) {
    const uint32_t requested = ctx.r3.u32;
    ctx.r3.u64 = mc::modloader::StreamCapacity(requested, mc::modloader::g_mods_add_files);
    if (ctx.r3.u32 != requested) LARECOMP_APP_INFO("[mods] open-file table: {} slots instead of {}", ctx.r3.u32, requested);
    __imp__rex_sub_821BD3C8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_821BCE68) {
    if (const uint32_t path = mc::modloader::gtr::Redirect(base, ctx.r3.u32)) ctx.r3.u64 = path;
    __imp__rex_sub_821BCE68(ctx, base);
}

// The lookup leaves the full path it tried last in the caller's buffer, found or
// not. One of the car's files is there whatever the archives say.
extern "C" REX_FUNC(rex_sub_821CA100) {
    const uint32_t out = ctx.r4.u32, room = ctx.r5.u32;
    __imp__rex_sub_821CA100(ctx, base);
    const uint32_t path = mc::modloader::gtr::Redirect(base, out);
    if (!path) return;
    const size_t length = std::strlen(reinterpret_cast<const char*>(base + path));
    if (length >= room) return;
    std::memcpy(base + out, base + path, length + 1);
    ctx.r3.u64 = 1;
}
#endif  // REXGLUE_HAS_XEO3_TARGET
