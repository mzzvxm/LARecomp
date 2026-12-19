#ifndef REXGLUE_HAS_XEO3_TARGET
//
// Moving parts a mod's car declares in data, with no code of the mod's own:
//
//   <exe>/models/<mod>/rigs/<car>.toml       <car> is the vehicle's name, e.g. vp_mycar
//
//   version = 1
//   log = false                 # true: a line a second with the player's inputs, for writing a rig
//
//   [[bone]]
//   name  = "splr00_stk1"       # a bone of the car's body skeleton
//   op    = "hinge"             # hinge: turn `angle` degrees times value
//                               # spin:  turn on and on, value in radians per second
//                               # scale: value is the size factor
//   axis  = "x"                 # x, y or z of the bone, or any direction as [x, y, z] (hinge and spin)
//   angle = -35.0               # hinge only
//   value = "max(brake, handbrake)"        # an expression, see mod_rig_rules.h
//   rate  = [3.2, 2.5]          # optional: units per second towards, and back
//   smooth = 8.0                # optional instead of rate: exponential approach, 1/s
//   curve = [[0, 0], [1, 5]]    # optional: [in, out] points the smoothed value is read through
//   pivot = [0.0, 0.0, 0.0]     # optional: the point it turns about, in the bone's space
//   rest  = [0.0, 0.0, 0.0]     # optional: put the bone there in the car's space first, for a bone
//                               # the game animates for its own use (a gauge needle's)
//
//   [effects]                   # optional: what the car goes without, true unless said otherwise
//   tire_smoke      = false     # smoke and dust off the wheels
//   tire_marks      = false     # rubber left on the road
//   tire_sound      = false     # rolling and skidding noise
//   nitro_particles = false     # the game's own nitrous flames
//
//   [[value]]                   # named numbers expressions may share; [[mesh]] and [[sprite]]: light effects
//                               # the renderer draws on the car (mod_rig_visuals.h)
//
// A file may hold [effects], [[bone]] entries, light effects, or any of them together. In a file with light effects,
// nitro_particles = false holds only for the player's car and only while the renderer draws them in its place.
// The full format, for mod authors: the Car Rigs page of the project's wiki.
//
// A dashboard readout the game draws on a bone the rig names (the digital gear, trip, odometer, speed and
// clock) is taken off that car: it would ride the part around.
//
// Several entries may name one bone; they apply in file order. A later mod's file for a car replaces an
// earlier one's. A file that does not read is reported and left out whole.
//
// RE map (default.xex):
//
//   sub_8235CA60(vehicle)     publishes the car's pose to the render: copies the body's matrices from the
//                             item at vehicle+6732 into the object at vehicle+6736. The rig writes the
//                             copy, after it: the next call copies over it again, so a pose never adds up.
//     item+4 -> skeleton      skeleton+0 -> bone records (224 bytes, +0 -> name), skeleton+20 u16 count
//     item+16 bone count      object+24 -> matrix buffers (8 bytes each), object+34 u16 the buffer in use
//     matrices                64 bytes a bone, rows of xyzw, in the world; bone 0 is the car's root
//   vehicle+20 -> entity      entity+8 -> physics, entity+132 -> config, config+0x1FAD the vehicle's name
//   sub_8235CBD0(vehicle)     (re)attaches parts; for each readout fontspeedo0, fontodo0, fonttrip0, fontgear0,
//                             fontclock0, 16 bytes from vehicle+4432: the matrix it is drawn on in the body item
//                             (+0) and in the render object (+4), each inside that one's +20 buffer, and its size
//                             (+8, +12). A car without a readout holds zeros there.
//   physics (update sub_82330378)  +132 steering, +136 throttle, +140 brake, +144 handbrake, +224 speed
//                             (m/s), +664 -> nitrous, [+664]+32 burning, +819 non-zero holds it off
//   0x827D7518                the game clock, seconds
//   sub_82351A70(vehicle)     tyre particles: a 144-byte slot a wheel at [vehicle+1012], +0 emitter, +4 emitting;
//                             a two-wheeler has four. sub_82748840(slot) lets an emitting slot go.
//   sub_82351950(vehicle)     lays the skid marks, wheel by wheel
//   sub_8234F428(audio)       tyre noise: audio+136 -> physics, physics+4 -> entity; physics+24 wheel count,
//                             +28 wheel pointers. A wheel with +529 zero is off the ground and its sounds stop.
//   sub_82376C80(effects)     exhaust particles: effects+8 -> entity. With [+664]+32 zero the nitrous
//                             emitters are let go.
//
#include "mod_rig.h"

#include "larecomp_guest.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/modloader/features/mod_data.h"
#include "mc_engine/modloader/mod_session_active.h"
#include "mc_engine/modloader/mod_paths.h"
#include "mod_rig_rules.h"
#include "mod_rig_visuals.h"
#include "native_gfx/guest/guest_resources.h"
#include "settings/immortal.h"
#include "larecomp_log.h"

#include <toml++/toml.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

REX_EXTERN(__imp__rex_sub_82351A70);
REX_EXTERN(__imp__rex_sub_82351950);
REX_EXTERN(__imp__rex_sub_8234F428);
REX_EXTERN(__imp__rex_sub_82376C80);
REX_EXTERN(__imp__rex_sub_82748840);

namespace mc::modrig {
namespace {

constexpr uint32_t kEntityAt = 20;
constexpr uint32_t kBodyItemAt = 6732;
constexpr uint32_t kBodyRenderAt = 6736;
constexpr uint32_t kReadoutsAt = 4432;
constexpr uint32_t kReadouts = 5;
constexpr uint32_t kReadoutBytes = 16;
constexpr uint32_t kConfigName = 0x1FAD;
constexpr uint32_t kNameBytes = 32;
constexpr uint32_t kBoneRecord = 224;
constexpr uint32_t kMaxBones = 512;
constexpr uint32_t kGameClock = 0x827D7518;
constexpr uint32_t kPlayerVehicle = 0x8288DCF8;
constexpr size_t kMaxRules = 512;
constexpr size_t kMaxFileBytes = 256 * 1024;
constexpr size_t kMaxCurvePoints = 16;
constexpr uint32_t kTyreSlotsAt = 1012;
constexpr uint32_t kTyreSlotBytes = 144;
constexpr uint32_t kMaxWheels = 8;

// What a car goes without, bits of Rig::without; the names are the keys of [effects], in the same order.
enum Effect : uint32_t { kTireSmoke = 1, kTireMarks = 2, kTireSound = 4, kNitroParticles = 8 };
constexpr std::string_view kEffects[] = {"tire_smoke", "tire_marks", "tire_sound", "nitro_particles"};

enum class Kind : uint8_t { kHinge, kSpin, kScale };

struct Rule {
    std::string bone;
    Kind kind = Kind::kHinge;
    Vec3 axis{1, 0, 0};  // length 1
    float angle = 0;  // radians
    Expression value;
    Smoothing smoothing;
    Curve curve;
    Vec3 pivot{};
    bool has_rest = false;
    Vec3 rest{};
};

struct Rig {
    std::string mod;
    bool log = false;
    std::vector<Rule> rules;
    uint32_t without = 0;
    uint32_t reported = 0;  // effects already said to be left out, when logging
    Visuals visuals;  // its values are the bones' too
};

struct Car {
    uint32_t entity = 0;
    uint32_t item = 0;
    uint32_t bones = 0;
    const Rig* rig = nullptr;
    std::vector<int> bone;     // per rule: the bone it drives, -1 = the car has no such bone
    std::vector<float> value;  // per rule: the smoothed value
    std::vector<float> angle;  // per rule: the angle a spin has reached
    float clock = 0;
    float logged = -1;
    bool started = false;
    std::vector<float> held;    // per value of the file: smoothed
    std::vector<float> values;  // ... and read through its curve, as expressions see it
    float nos_since = -1;       // the clock when nitrous last started burning; negative: not yet
    bool burning = false;
    uint32_t random = 1;
};

struct State {
    std::mutex mutex;
    bool loaded = false;
    std::map<std::string, Rig> rigs;  // by vehicle name, lower case
    std::unordered_map<uint32_t, Car> cars;
    std::atomic<bool> suppresses{true};  // false once the rigs are read and none leaves an effect out
};

State& S() {
    static State& state = larecomp::Leak<State>();
    return state;
}

std::string Lower(std::string text) {
    for (char& c : text) c = mc::modloader::LowerAscii(c);
    return text;
}

bool ReadVector(const toml::node_view<const toml::node>& node, Vec3& out) {
    const toml::array* list = node.as_array();
    if (!list || list->size() != 3) return false;
    for (size_t i = 0; i < 3; ++i) {
        const auto number = (*list)[i].value<double>();
        if (!number || !std::isfinite(*number) || std::fabs(*number) > 1000.0) return false;
        out[i] = float(*number);
    }
    return true;
}

bool ReadAxis(const toml::node_view<const toml::node>& node, Vec3& out) {
    const std::string letter = node.value_or(std::string());
    if (letter == "x") return out = {1, 0, 0}, true;
    if (letter == "y") return out = {0, 1, 0}, true;
    if (letter == "z") return out = {0, 0, 1}, true;
    if (!ReadVector(node, out)) return false;
    const float length = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    if (!(length > 1e-4f)) return false;
    for (float& part : out) part /= length;
    return true;
}

bool ReadCurve(const toml::node_view<const toml::node>& node, Curve& curve) {
    const toml::array* list = node.as_array();
    if (!list || list->size() < 2 || list->size() > kMaxCurvePoints) return false;
    for (const auto& entry : *list) {
        const toml::array* point = entry.as_array();
        if (!point || point->size() != 2) return false;
        const auto x = (*point)[0].value<double>(), y = (*point)[1].value<double>();
        if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y) || std::fabs(*x) > 1e6 || std::fabs(*y) > 1e6)
            return false;
        if (!curve.points.empty() && !(float(*x) > curve.points.back().first)) return false;
        curve.points.emplace_back(float(*x), float(*y));
    }
    return true;
}

bool ReadRule(const toml::table& table, const std::vector<std::string>& names, Rule& rule, std::string& error) {
    static constexpr std::string_view kKeys[] = {"name", "op",     "axis",  "angle", "value",
                                                 "rate", "smooth", "curve", "pivot", "rest"};
    for (const auto& [key, node] : table) {
        if (std::find(std::begin(kKeys), std::end(kKeys), key.str()) == std::end(kKeys)) {
            error = "unknown key \"" + std::string(key.str()) + "\"";
            return false;
        }
    }
    rule.bone = table["name"].value_or(std::string());
    if (rule.bone.empty()) return error = "a bone without a name", false;
    const std::string op = table["op"].value_or(std::string());
    if (op == "hinge") rule.kind = Kind::kHinge;
    else if (op == "spin") rule.kind = Kind::kSpin;
    else if (op == "scale") rule.kind = Kind::kScale;
    else return error = rule.bone + ": op is hinge, spin or scale", false;
    if (rule.kind != Kind::kScale && !ReadAxis(table["axis"], rule.axis))
        return error = rule.bone + ": axis is x, y, z or [x, y, z]", false;
    if (rule.kind == Kind::kHinge) {
        const auto angle = table["angle"].value<double>();
        if (!angle || !std::isfinite(*angle)) return error = rule.bone + ": a hinge needs an angle", false;
        rule.angle = float(*angle * 0.017453292519943295);
    }
    const std::string value = table["value"].value_or(std::string());
    if (!rule.value.Parse(value, error, &names)) return error = rule.bone + ": " + error, false;
    if (table.contains("rate")) {
        const toml::array* rate = table["rate"].as_array();
        const auto rise = rate && rate->size() == 2 ? (*rate)[0].value<double>() : std::nullopt;
        const auto fall = rate && rate->size() == 2 ? (*rate)[1].value<double>() : std::nullopt;
        if (!rise || !fall || !(*rise >= 0) || !(*fall >= 0)) return error = rule.bone + ": rate is [towards, back]", false;
        rule.smoothing.rise = float(*rise);
        rule.smoothing.fall = float(*fall);
    }
    if (table.contains("smooth")) {
        const auto smooth = table["smooth"].value<double>();
        if (!smooth || !(*smooth > 0)) return error = rule.bone + ": smooth is a positive number", false;
        rule.smoothing.response = float(*smooth);
    }
    if (table.contains("curve") && !ReadCurve(table["curve"], rule.curve))
        return error = rule.bone + ": curve is 2 to 16 [in, out] points, in rising", false;
    if (table.contains("pivot") && !ReadVector(table["pivot"], rule.pivot))
        return error = rule.bone + ": pivot is [x, y, z]", false;
    if (table.contains("rest")) {
        if (!ReadVector(table["rest"], rule.rest)) return error = rule.bone + ": rest is [x, y, z]", false;
        rule.has_rest = true;
    }
    return true;
}

bool ReadEffects(const toml::table* table, uint32_t& without, std::string& error) {
    if (!table) return error = "[effects] expected", false;
    for (const auto& [key, node] : *table) {
        const auto name = std::find(std::begin(kEffects), std::end(kEffects), key.str());
        if (name == std::end(kEffects)) return error = "unknown effect \"" + std::string(key.str()) + "\"", false;
        const auto on = node.value_exact<bool>();
        if (!on) return error = std::string(key.str()) + " is true or false", false;
        if (!*on) without |= 1u << (name - std::begin(kEffects));
    }
    return true;
}

bool ReadRig(const std::filesystem::path& path, Rig& rig, std::string& error) {
    std::error_code ec;
    if (std::filesystem::file_size(path, ec) > kMaxFileBytes || ec) return error = "unreadable or too large", false;
    std::ifstream in(path, std::ios::binary);
    const std::string text(std::istreambuf_iterator<char>(in), {});
    try {
        const toml::table table = toml::parse(text);
        if (table["version"].value_or<int64_t>(0) != 1) return error = "version = 1 expected", false;
        rig.log = table["log"].value_or(false);
        if (table.contains("effects") && !ReadEffects(table["effects"].as_table(), rig.without, error)) return false;
        const toml::array* bones = table["bone"].as_array();
        if (table.contains("bone") && (!bones || bones->empty() || bones->size() > kMaxRules))
            return error = "[[bone]] expected, and not too many", false;
        std::vector<std::string> names;
        if (!ReadValues(table, names, rig.visuals, error)) return false;
        const std::filesystem::path folder = path.parent_path().parent_path();  // models/<mod>/rigs/<car>.toml
        if (!ReadParts(table, folder, rig.mod + "/" + Lower(path.stem().string()), names, rig.visuals, error)) return false;
        if (!bones && !rig.without && !rig.visuals.asset)
            return error = "nothing in it: no [[bone]], light effect or effect left out", false;
        if (bones) for (const auto& node : *bones) {
            const toml::table* entry = node.as_table();
            Rule rule;
            if (!entry) return error = "[[bone]] expected", false;
            if (!ReadRule(*entry, names, rule, error)) return false;
            rig.rules.push_back(std::move(rule));
        }
    } catch (const toml::parse_error& parse) {
        return error = std::string(parse.description()), false;
    }
    return true;
}

void LoadRigs(State& s) {
    s.loaded = true;
    for (const ModDataFile& file : FindModDataFolderFiles("rigs", ".toml")) {
        Rig rig;
        std::string error;
        const std::string car = Lower(file.path.stem().string());
        rig.mod = file.mod_name;
        if (!ReadRig(file.path, rig, error)) {
            LARECOMP_APP_ERROR("[mods] {}/rigs/{}: {}; the file is left out", file.mod_name,
                               file.path.filename().string(), error);
            continue;
        }
        std::string without;
        for (size_t i = 0; i < std::size(kEffects); ++i)
            if (rig.without >> i & 1) without += (without.empty() ? ", without " : " ") + std::string(kEffects[i]);
        LARECOMP_APP_INFO("[mods] {}: rig for {}, {} entries{}{}", file.mod_name, car, rig.rules.size(), without,
                          rig.visuals.asset ? ", " + std::to_string(rig.visuals.meshes.size()) + " meshes and " +
                                                  std::to_string(rig.visuals.sprites.size()) + " sprites"
                                            : std::string());
        s.rigs[car] = std::move(rig);
        larecomp::mods::NoteActiveMod(file.mod_name);
    }
    s.suppresses.store(std::any_of(s.rigs.begin(), s.rigs.end(), [](const auto& r) { return r.second.without != 0; }),
                       std::memory_order_release);
}

bool Readable(uint32_t address, uint32_t size) {
    return address && mcla::native_gfx::IsGuestRangeReadable(address, size);
}
uint32_t Pointer(const uint8_t* base, uint32_t address) {
    return Readable(address, 4) ? ReadGuestU32(base, address) : 0;
}
uint32_t Half(const uint8_t* base, uint32_t address) {
    return uint32_t(base[address]) << 8 | base[address + 1];
}
std::string GuestName(const uint8_t* base, uint32_t address) {
    std::string name;
    if (!Readable(address, kNameBytes)) return name;
    for (uint32_t i = 0; i < kNameBytes && base[address + i]; ++i) name += char(base[address + i]);
    return name;
}

Matrix ReadMatrix(const uint8_t* base, uint32_t address) {
    Matrix m;
    for (uint32_t i = 0; i < 16; ++i) m[i] = ReadGuestF32(base, address + 4 * i);
    return m;
}
void WriteMatrix(uint8_t* base, uint32_t address, const Matrix& m) {
    for (uint32_t r = 0; r < 4; ++r)
        for (uint32_t k = 0; k < 3; ++k) WriteGuestF32(base, address + 16 * r + 4 * k, m[r * 4 + k]);
}

void Bind(const uint8_t* base, uint32_t records, uint32_t count, Car& car, const std::string& name) {
    const size_t n = car.rig->rules.size();
    car.bone.assign(n, -1);
    car.value.assign(n, 0.0f);
    car.angle.assign(n, 0.0f);
    car.started = false;
    size_t found = 0;
    for (size_t i = 0; i < n; ++i) {
        const std::string& want = car.rig->rules[i].bone;
        for (uint32_t b = 0; b < count; ++b) {
            if (!mc::modloader::EqualsNoCase(GuestName(base, Pointer(base, records + b * kBoneRecord)), want)) continue;
            car.bone[i] = int(b);
            ++found;
            break;
        }
        if (car.bone[i] < 0) LARECOMP_APP_WARN("[mods] {}: rig of {}: no bone \"{}\"", car.rig->mod, name, want);
    }
    LARECOMP_APP_INFO("[mods] {}: rig bound to {} ({} bones), {} of {} entries", car.rig->mod, name, count, found, n);
}

Inputs ReadInputs(const uint8_t* base, uint32_t physics, float clock) {
    Inputs in;
    in.time = clock;
    // A car with no physics (a preview) rests.
    if (!Readable(physics, 820)) return in;
    const auto finite = [&](uint32_t offset) {
        const float v = ReadGuestF32(base, physics + offset);
        return std::isfinite(v) ? v : 0.0f;
    };
    in.steer = std::clamp(finite(132), -1.0f, 1.0f);
    in.throttle = std::clamp(finite(136), 0.0f, 1.0f);
    in.brake = std::clamp(finite(140), 0.0f, 1.0f);
    in.handbrake = std::clamp(finite(144), 0.0f, 1.0f);
    in.speed = std::fabs(finite(224));
    const uint32_t nitrous = Pointer(base, physics + 664);
    in.nos = Readable(nitrous, 33) && base[nitrous + 32] && !base[physics + 819] ? 1.0f : 0.0f;
    return in;
}

// Gives up the readouts drawn on a bone the rig moves, by leaving them as the game leaves those of a car
// that has none. Looked at on every pose: attaching the parts again brings them back.
void DropReadouts(uint8_t* base, uint32_t vehicle, uint32_t item, uint32_t render, uint32_t count, const Car& car) {
    const uint32_t buffers[2] = {Pointer(base, item + 20), Pointer(base, render + 20)};
    for (uint32_t i = 0; i < kReadouts; ++i) {
        const uint32_t at = vehicle + kReadoutsAt + i * kReadoutBytes;
        bool moved = false;
        for (uint32_t side = 0; side < 2 && !moved; ++side) {
            const uint32_t matrix = Pointer(base, at + 4 * side);
            if (!buffers[side] || matrix < buffers[side] || matrix - buffers[side] >= count * 64) continue;
            const int bone = int((matrix - buffers[side]) / 64);
            moved = std::find(car.bone.begin(), car.bone.end(), bone) != car.bone.end();
        }
        if (!moved) continue;
        for (uint32_t word = 0; word < kReadoutBytes; word += 4) WriteGuestF32(base, at + word, 0.0f);
        if (car.rig->log) LARECOMP_APP_INFO("[mods] {}: readout {} taken off a moving bone", car.rig->mod, i);
    }
}

// Whether the car of this entity goes without the effect. False for every car no rig says it of.
bool GoesWithout(const uint8_t* base, uint32_t entity, Effect effect) {
    State& s = S();
    if (!s.suppresses.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.loaded) LoadRigs(s);
    if (!Readable(entity, 136)) return false;
    const uint32_t config = Pointer(base, entity + 132);
    if (!config) return false;
    const auto rig = s.rigs.find(Lower(GuestName(base, config + kConfigName)));
    if (rig == s.rigs.end() || !(rig->second.without & effect)) return false;
    // A car with light effects keeps the game's flames wherever the renderer draws nothing in their place.
    if (effect == kNitroParticles && rig->second.visuals.asset) {
        const uint32_t player = Pointer(base, kPlayerVehicle);
        if (!player || Pointer(base, player + kEntityAt) != entity || !fx::Global().RendererDrawing())
            return false;
    }
    if (rig->second.log && !(rig->second.reported & effect)) {
        rig->second.reported |= effect;
        size_t i = 0;
        while (!(effect >> i & 1)) ++i;
        LARECOMP_APP_INFO("[mods] {}: {} left out of {}", rig->second.mod, kEffects[i], rig->first);
    }
    return true;
}

uint32_t EntityOfVehicle(const uint8_t* base, uint32_t vehicle) { return Pointer(base, vehicle + kEntityAt); }

// The tyre particles' update is skipped whole; slots already emitting (the car in this vehicle was another
// one a moment ago) are let go first, the game's own way.
void LetTyreSmokeGo(PPCContext& ctx, uint8_t* base, uint32_t vehicle) {
    const uint32_t slots = Pointer(base, vehicle + kTyreSlotsAt);
    const uint32_t physics = Pointer(base, EntityOfVehicle(base, vehicle) + 8);
    if (!slots || !physics) return;
    uint32_t count = Pointer(base, physics + 24);
    if (count == 2) count = 4;
    if (count > kMaxWheels || !Readable(slots, count * kTyreSlotBytes)) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t slot = slots + i * kTyreSlotBytes;
        if (!base[slot + 4] || !Pointer(base, slot)) continue;
        ctx.r3.u64 = slot;
        __imp__rex_sub_82748840(ctx, base);
    }
}

// Runs the tyre noise with every wheel reading as off the ground, so the game stops its sounds itself.
void HushTyres(PPCContext& ctx, uint8_t* base) {
    const uint32_t audio = ctx.r3.u32;
    const uint32_t physics = Pointer(base, audio + 136);
    const uint32_t entity = physics ? Pointer(base, physics + 4) : 0;
    if (!entity || Pointer(base, entity + 8) != physics || !GoesWithout(base, entity, kTireSound))
        return __imp__rex_sub_8234F428(ctx, base);
    const uint32_t count = Pointer(base, physics + 24);
    const uint32_t wheels = Pointer(base, physics + 28);
    if (count > kMaxWheels || !Readable(wheels, count * 4)) return __imp__rex_sub_8234F428(ctx, base);
    uint32_t wheel[kMaxWheels] = {};
    uint8_t grounded[kMaxWheels] = {};
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = Pointer(base, wheels + 4 * i);
        if (!Readable(at, 530)) continue;
        wheel[i] = at;
        grounded[i] = base[at + 529];
        base[at + 529] = 0;
    }
    __imp__rex_sub_8234F428(ctx, base);
    for (uint32_t i = 0; i < count; ++i)
        if (wheel[i]) base[wheel[i] + 529] = grounded[i];
}

// Runs the exhaust particles with the nitrous reading as not burning.
void HideNitrous(PPCContext& ctx, uint8_t* base) {
    const uint32_t entity = Pointer(base, ctx.r3.u32 + 8);
    if (!entity || !GoesWithout(base, entity, kNitroParticles)) return __imp__rex_sub_82376C80(ctx, base);
    const uint32_t physics = Pointer(base, entity + 8);
    const uint32_t nitrous = physics ? Pointer(base, physics + 664) : 0;
    if (!Readable(nitrous, 33)) return __imp__rex_sub_82376C80(ctx, base);
    const uint8_t burning = base[nitrous + 32];
    base[nitrous + 32] = 0;
    __imp__rex_sub_82376C80(ctx, base);
    base[nitrous + 32] = burning;
}

// This update's named values (into car.values, and since_nos and random into `in`), and the player's light effects
// handed to the renderer.
void StepVisuals(const uint8_t* base, uint32_t vehicle, Car& car, Inputs& in, float dt, bool restart) {
    const Visuals& visuals = car.rig->visuals;
    if (restart) {
        car.held.assign(visuals.values.size(), 0.0f);
        car.values.assign(visuals.values.size(), 0.0f);
        car.nos_since = -1;
        car.burning = false;
        car.random = car.entity ? car.entity : 1u;
    }
    const bool burning = in.nos > 0;
    if (burning && !car.burning) car.nos_since = in.time;
    car.burning = burning;
    if (dt > 0) car.random = car.random * 214013u + 2531011u;
    in.since_nos = car.nos_since < 0 ? 1e6f : in.time - car.nos_since;
    in.random = float(car.random >> 16 & 32767u) / 32768.0f;
    for (size_t i = 0; i < visuals.values.size(); ++i) {
        const Value& value = visuals.values[i];
        const float target = value.target.Evaluate(in, car.values.data());
        car.held[i] = restart ? target : Approach(car.held[i], target, value.smoothing, dt);
        car.values[i] = value.curve.Map(car.held[i]);
    }
    if (visuals.asset && vehicle == ReadGuestU32(base, kPlayerVehicle))
        fx::Global().Publish(visuals.asset, Evaluate(visuals, in, car.values.data()));
}

}  // namespace

void PoseCar(uint32_t vehicle, uint8_t* base) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.loaded) LoadRigs(s);
    if (s.rigs.empty()) return;

    if (!Readable(vehicle, kBodyRenderAt + 4)) return;
    const uint32_t entity = Pointer(base, vehicle + kEntityAt);
    const uint32_t item = Pointer(base, vehicle + kBodyItemAt);
    const uint32_t render = Pointer(base, vehicle + kBodyRenderAt);
    if (!Readable(entity, 136) || !Readable(item, 36) || !Readable(render, 36)) return;
    const uint32_t config = Pointer(base, entity + 132);
    if (!config) return;
    const std::string name = Lower(GuestName(base, config + kConfigName));
    const auto rig = s.rigs.find(name);
    if (rig == s.rigs.end() || (rig->second.rules.empty() && !rig->second.visuals.asset)) {
        s.cars.erase(vehicle);
        return;
    }

    const uint32_t count = Pointer(base, item + 16);
    const uint32_t skeleton = Pointer(base, item + 4);
    if (!count || count > kMaxBones || !Readable(skeleton, 24) || Half(base, skeleton + 20) != count) return;
    const uint32_t records = Pointer(base, skeleton);
    if (!Readable(records, count * kBoneRecord)) return;
    const uint32_t table = Pointer(base, render + 24);
    const uint32_t slot = Half(base, render + 34);
    if (slot > 7) return;
    const uint32_t matrices = Pointer(base, table + slot * 8);
    if (!Readable(matrices, count * 64)) return;

    Car& car = s.cars[vehicle];
    if (car.entity != entity || car.item != item || car.bones != records || car.rig != &rig->second) {
        car = Car{};
        car.entity = entity;
        car.item = item;
        car.bones = records;
        car.rig = &rig->second;
        Bind(base, records, count, car, name);
    }

    if (Readable(vehicle + kReadoutsAt, kReadouts * kReadoutBytes))
        DropReadouts(base, vehicle, item, render, count, car);

    const float clock = ReadGuestF32(base, kGameClock);
    if (!std::isfinite(clock)) return;
    // The first update, and a clock that went back (a new session), start at the targets with no history.
    const bool restart = !car.started || clock < car.clock;
    const float dt = restart ? 0.0f : std::min(clock - car.clock, 0.1f);
    car.clock = clock;
    car.started = true;

    Inputs in = ReadInputs(base, Pointer(base, entity + 8), clock);
    if (car.rig->log && vehicle == ReadGuestU32(base, kPlayerVehicle) && (restart || clock - car.logged >= 1.0f)) {
        car.logged = clock;
        LARECOMP_APP_INFO("[mods] rig {}: throttle {:.2f} brake {:.2f} handbrake {:.2f} steer {:.2f} speed {:.1f} nos {:.0f}",
                          name, in.throttle, in.brake, in.handbrake, in.steer, in.speed, in.nos);
    }

    StepVisuals(base, vehicle, car, in, dt, restart);

    const Matrix root = ReadMatrix(base, matrices);
    if (!Finite(root)) return;
    std::unordered_map<int, Matrix> posed;
    for (size_t i = 0; i < car.rig->rules.size(); ++i) {
        const Rule& rule = car.rig->rules[i];
        const int bone = car.bone[i];
        if (bone < 0) continue;
        const float target = rule.value.Evaluate(in, car.values.data());
        car.value[i] = restart ? target : Approach(car.value[i], target, rule.smoothing, dt);
        auto [it, fresh] = posed.try_emplace(bone);
        if (fresh) it->second = ReadMatrix(base, matrices + uint32_t(bone) * 64);
        if (rule.has_rest) it->second = AtRest(root, rule.rest);
        const float value = rule.curve.Map(car.value[i]);
        Basis local;
        if (rule.kind == Kind::kScale) {
            local = Scaling(std::clamp(value, 0.01f, 100.0f));
        } else if (rule.kind == Kind::kSpin) {
            car.angle[i] = std::fmod(car.angle[i] + dt * value, 6.283185307f);
            local = Rotation(rule.axis, car.angle[i]);
        } else {
            local = Rotation(rule.axis, rule.angle * value);
        }
        ApplyLocal(it->second, local, rule.pivot);
    }
    for (const auto& [bone, matrix] : posed)
        if (Finite(matrix)) WriteMatrix(base, matrices + uint32_t(bone) * 64, matrix);
}

}  // namespace mc::modrig

extern "C" REX_FUNC(rex_sub_82351A70) {
    const uint32_t vehicle = ctx.r3.u32;
    if (!mc::modrig::GoesWithout(base, mc::modrig::EntityOfVehicle(base, vehicle), mc::modrig::kTireSmoke))
        return __imp__rex_sub_82351A70(ctx, base);
    mc::modrig::LetTyreSmokeGo(ctx, base, vehicle);
}

extern "C" REX_FUNC(rex_sub_82351950) {
    if (!mc::modrig::GoesWithout(base, mc::modrig::EntityOfVehicle(base, ctx.r3.u32), mc::modrig::kTireMarks))
        __imp__rex_sub_82351950(ctx, base);
}

extern "C" REX_FUNC(rex_sub_8234F428) { mc::modrig::HushTyres(ctx, base); }

extern "C" REX_FUNC(rex_sub_82376C80) { mc::modrig::HideNitrous(ctx, base); }
#else
#include "mod_rig.h"
namespace mc::modrig {
void PoseCar(uint32_t, uint8_t*) {}
}  // namespace mc::modrig
#endif
