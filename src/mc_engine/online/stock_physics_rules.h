// Which values of a car's physics file (.xct) are its physics, and the difference between two such files.
//
// The file is one resource: a root object, "vehicle type", whose pointers lead to the tunes. A tune that the performance
// upgrades change comes twice, as the car leaves the shop (base) and with everything fitted (mods); the table at +144 says
// how far each part of each level moves a value from the one to the other. In a file on disk a pointer is 0x50000000 plus
// the offset; once the game has loaded it, it is a guest address. The objects sit at the same places either way.
//
// A plan is the list of values two files differ in, with both copies of each. Writing one side or the other into the loaded
// file turns the car into the one it is taken from, without loading anything again.
//
// Left out on purpose, because they fit the model and not the engine: ModelOffset, WheelPositionScale, the sizes of the
// collision shape (Bound* but friction, elasticity and gravity), the whole vehModel, how much damage
// its panels show (MaxDamage, MedDamage), the doors' damage poses, the smoke, the camera shake and the stuck test. Size and
// InertiaBox are special: a file may hold zero there and the game then fills them in from the model (sub_8255D7F0), so they
// are taken after the game did.
//
// No game code in here: stock_physics_rules_test.cpp runs it on the files themselves.
#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larecomp::stock_physics {

struct Field {
    uint16_t at;     // offset in its object
    uint8_t size;    // bytes of one value: 1, 2 or 4
    uint16_t count;  // values in a row
    const char* name;
};

inline constexpr Field kInput[] = {
    {24, 4, 1, "SSSThreshold"}, {28, 4, 1, "SSSValue"}, {32, 4, 1, "AutoReverseSpeed"},
    {36, 4, 1, "AutoReverseInput"}, {40, 4, 1, "ff_WheelRange"}, {44, 4, 1, "ff_FrntWhlFrcAmpDiv"},
    {48, 4, 1, "ff_FrntWhlFrcAmpExp"}, {52, 4, 1, "ff_ConstantForceAmpMult"}, {56, 4, 1, "ff_SpringMin"},
    {60, 4, 1, "ff_SpringMax"}, {64, 4, 1, "ff_DamperMin"}, {68, 4, 1, "ff_DamperMax"},
    {72, 4, 1, "CountersteerFactor"}, {76, 4, 1, "SteerRate"}, {80, 4, 1, "ReturnRate"},
    {84, 4, 1, "SteerInputExp"}, {88, 4, 1, "BrakeInputExp"}, {92, 4, 1, "ThrottleInputExp"},
    {96, 4, 1, "ThrottleInputVelocityThreshold"}, {100, 4, 1, "CruiseThrottleMin"},
    {104, 4, 1, "CruiseThrottleMax"}, {108, 4, 1, "CruiseActivationSpeedRange"}, {112, 4, 1, "SteerDamageBias"},
    {116, 4, 1, "SteerDamageSpeedThreshold"},
};
inline constexpr Field kSim[] = {
    {48, 4, 3, "CenterOfMass"}, {112, 4, 1, "Mass"}, {116, 4, 1, "BoundFriction"},
    {120, 4, 1, "BoundElasticity"}, {124, 4, 1, "BoundGravity"}, {132, 4, 1, "DrivetrainType"},
    {212, 4, 1, "SSSValue"}, {216, 4, 1, "SSSThresholdMin"}, {220, 4, 1, "SSSThresholdMax"},
    {224, 4, 1, "BurnThreshold"}, {228, 4, 1, "BurnRevThreshold"}, {232, 4, 1, "BurnBoost"},
    {236, 4, 1, "BurnIncval"}, {240, 4, 1, "BurnDecval"}, {244, 4, 1, "BurnDamage"},
    {248, 4, 1, "BurnWeightxfer"}, {252, 4, 1, "RevLimitMin"}, {256, 4, 1, "RevLimitMax"},
    {260, 4, 1, "RevLimitDelay"}, {264, 4, 1, "RevLimitThrottleRate"}, {268, 4, 1, "UpsetCG"},
    {272, 4, 1, "SettleCG"}, {276, 4, 1, "DriftCG"}, {280, 4, 1, "HeadOnCGOffset"},
    {284, 4, 1, "HeadOnSpinMult"}, {288, 4, 1, "BackfireFrequency"}, {292, 4, 1, "CarFrictionHandlingWipeout"},
    {296, 4, 1, "CarFrictionHandlingStandard"}, {300, 4, 1, "LandingDampFactor"}, {304, 4, 1, "AeroDampFactor"},
    {308, 4, 1, "TireMeltDampFactor"}, {312, 4, 1, "AeroDampDelay"}, {316, 4, 1, "LandingElasticity"},
};
inline constexpr Field kWheel[] = {
    {4, 4, 1, "TireRadius"}, {8, 4, 1, "TireWidth"}, {12, 4, 1, "TireDispLimitLat"},
    {16, 4, 1, "TireDispLimitLong"}, {20, 4, 1, "TireDispLimitVert"}, {24, 4, 1, "TireDampCoefLat"},
    {28, 4, 1, "TireDampCoefLong"}, {32, 4, 1, "SurfaceDragCoefLat"}, {36, 4, 1, "SurfaceDragCoefLong"},
    {40, 4, 1, "SteeringLimit"}, {44, 4, 1, "CamberLimit"}, {48, 4, 1, "WobbleLimit"}, {52, 4, 1, "AxleLimit"},
    {56, 4, 1, "PivotOffset"}, {60, 4, 1, "BrakeCoef"}, {64, 4, 1, "HandbrakeCoef"},
    {68, 4, 1, "SteeringOffset"}, {72, 4, 1, "TravelLimit"}, {76, 4, 1, "TravelExtent"},
    {80, 4, 1, "SuspensionOffset"}, {84, 4, 1, "SuspensionLimit"}, {88, 4, 1, "SuspensionExtent"},
    {92, 4, 1, "SuspensionClamp"}, {96, 4, 1, "SuspensionFactor"}, {100, 4, 1, "SuspensionDampCoef"},
    {104, 4, 1, "SuspensionDampFactor"}, {108, 4, 1, "SuspensionBottomoutElasticity"},
    {112, 4, 1, "OptimumSlipPercent"}, {116, 4, 1, "StaticFric"}, {120, 4, 1, "SlidingFric"},
};
inline constexpr Field kEngine[] = {
    {0, 4, 1, "AngInertia"}, {4, 4, 1, "MaxHorsePower"}, {8, 4, 1, "IdleRPM"}, {12, 4, 1, "OptRPM"},
    {16, 4, 1, "MaxRPM"}, {20, 4, 1, "EngageRPM"}, {24, 4, 1, "EngageCVT"}, {28, 4, 1, "GCL"},
    {32, 4, 1, "UpshiftThrottle"}, {36, 4, 1, "DownshiftThrottle"}, {40, 4, 1, "BoostDuration"},
    {44, 4, 1, "BoostTorque"}, {48, 4, 1, "BoostThrottleThreshold"}, {52, 4, 1, "TorqueControlNumValues"},
    {56, 4, 10, "TorqueControlValues"}, {100, 4, 10, "IdleControlValues"},
};
inline constexpr Field kTrans[] = {
    {0, 4, 1, "NumGears"}, {4, 4, 1, "RevGearMPH"}, {8, 4, 1, "LowGearMPH"}, {12, 4, 1, "HighGearMPH"},
    {16, 4, 1, "UpshiftBias"}, {20, 4, 1, "UpshiftBiasLow"}, {24, 4, 1, "DownshiftBiasMin"},
    {28, 4, 1, "DownshiftBiasMax"}, {32, 4, 1, "MaxDownshifts"}, {36, 4, 1, "GearBias"},
    {40, 4, 1, "GearChangeDelay"}, {44, 4, 1, "GearChangeInertia"}, {48, 4, 1, "GearChangeMatchRPM"},
    {52, 4, 1, "ShiftModulatorAppoach"}, {56, 4, 1, "ShiftModulatorDecay"},
};
inline constexpr Field kDrivetrain[] = {
    {0, 4, 1, "AngInertia"}, {4, 4, 1, "AngDrag"}, {8, 4, 1, "BrakeDynamicCoef"}, {12, 4, 1, "BrakeStaticCoef"},
    {16, 4, 1, "DifferentialLowSpeedLimit"}, {20, 4, 1, "DifferentialHighSpeedLimit"},
    {24, 4, 1, "DifferentialHighLimitSpeed"},
};
inline constexpr Field kAxle[] = {
    {0, 4, 1, "TorqueCoef"}, {4, 4, 1, "DampCoef"},
};
inline constexpr Field kAero[] = {
    {16, 4, 3, "AngCDamp"}, {32, 4, 3, "AngVelDamp"}, {48, 4, 3, "AngVel2Damp"}, {68, 4, 1, "Down"},
    {88, 4, 1, "DragMin"}, {92, 4, 1, "DragMax"},
};
inline constexpr Field kFluid[] = {
    {4, 4, 1, "Damp"}, {12, 4, 1, "CurrentScale"}, {16, 4, 1, "BuoyancyMax"}, {20, 4, 1, "BuoyancyMin"},
    {24, 4, 1, "SinkRate"},
};
inline constexpr Field kTireFric[] = {
    {24, 4, 1, "GearThreshold"}, {28, 4, 1, "SkiddingThreshold"}, {32, 4, 1, "MeltRate"},
    {36, 4, 1, "RecoverRate"}, {40, 4, 1, "SpinningFric"},
};
inline constexpr Field kNitro[] = {
    {0, 2, 1, "NitrosStart"}, {4, 4, 1, "NitroBoostExp"}, {8, 4, 1, "NitroBoostAmount"},
    {12, 4, 1, "NitroBoostTime"}, {16, 4, 1, "NitroFOV"}, {20, 4, 1, "FovOutTime"}, {24, 4, 1, "FovInTime"},
    {28, 4, 1, "FlameTime"}, {32, 4, 1, "FlameSize"},
};
inline constexpr Field kSsTurbo[] = {
    {0, 4, 1, "turboBoostExp"}, {4, 4, 1, "turboBoostAmount"}, {8, 4, 1, "turboUseTime"},
    {12, 4, 1, "turboRegenTime"}, {16, 4, 1, "turboFalloffTime"}, {20, 4, 1, "chargedFalloffTime"},
    {24, 4, 1, "stayFullTime"}, {28, 4, 1, "loseChargeSpeed"}, {40, 4, 1, "fovOutTime"},
    {44, 4, 1, "fovInTime"}, {48, 4, 1, "turboFOV"}, {52, 4, 1, "turboDist"}, {56, 4, 1, "blurOffTime"},
    {60, 4, 1, "blurStartAmount"}, {64, 4, 1, "envelopeLength"}, {68, 4, 1, "envelopeWidth1"},
    {72, 4, 1, "envelopeWidth2"}, {76, 4, 1, "flameTime"}, {80, 4, 1, "flameSize"},
};
inline constexpr Field kAirRide[] = {
    {0, 4, 1, "FrontRise"}, {4, 4, 1, "FrontDrop"}, {8, 4, 1, "BackRise"}, {12, 4, 1, "BackDrop"},
    {16, 4, 1, "RateDeflate"}, {20, 4, 1, "RateInflate"},
};
inline constexpr Field kHydraulics[] = {
    {0, 4, 1, "ReleaseTime"}, {4, 4, 1, "FrontRise"}, {8, 4, 1, "FrontDrop"}, {12, 4, 1, "BackRise"},
    {16, 4, 1, "BackDrop"}, {20, 4, 1, "RateRise"}, {24, 4, 1, "RateDrop"}, {28, 4, 1, "SuspensionExtent"},
    {32, 4, 1, "SuspensionDamp"}, {36, 4, 1, "SuspensionStiffness"}, {44, 4, 1, "MassScaleUp"},
};
inline constexpr Field kGyro[] = {
    {24, 4, 1, "Turn"}, {28, 4, 1, "Drift"}, {32, 4, 1, "Spin"}, {36, 4, 1, "RevSpin"}, {40, 4, 1, "Yaw"},
    {44, 4, 1, "Pitch"}, {48, 4, 1, "Roll"}, {52, 4, 1, "Lean"}, {56, 4, 1, "LeanAngle"}, {64, 4, 1, "Wheelie"},
    {68, 4, 1, "TurnFactor"}, {76, 4, 1, "TurnLimit"}, {80, 4, 1, "TurnDamp"}, {84, 4, 1, "TurnBias"},
    {88, 4, 1, "TurnOversteer"}, {92, 4, 1, "LeanFactor"}, {96, 4, 1, "LeanAngleMax"},
    {100, 4, 1, "LeanRateUp"}, {104, 4, 1, "LeanRateDn"}, {108, 4, 1, "LeanLimit"}, {112, 4, 1, "LeanDamp"},
    {116, 4, 1, "LeanImpulseUp"}, {120, 4, 1, "LeanImpulseDn"}, {124, 4, 1, "LeanSpeedMin"},
    {128, 4, 1, "LeanSteerLimit"}, {132, 4, 1, "LeanThrottleLimit"}, {136, 4, 1, "LeanSteerBias"},
    {140, 4, 1, "LeanOffsetCG"}, {144, 4, 1, "NosieAngle"}, {148, 4, 1, "WheelieAngle"},
    {152, 4, 1, "WheelieRate"}, {156, 4, 1, "WheelieLimit"}, {160, 4, 1, "WheelieDamp"},
    {164, 4, 1, "RollLimit"}, {168, 4, 1, "RollDamp"}, {172, 4, 1, "HillTorque"}, {176, 4, 1, "HillGrade"},
    {180, 4, 1, "DriftTorque"}, {184, 4, 1, "DriftThrust"}, {188, 4, 1, "DriftDecay"},
    {192, 4, 1, "WheelieBoostAcc"}, {196, 4, 1, "WheelieBoostDuration"}, {200, 4, 1, "WobbleFrequency"},
    {204, 4, 1, "WobbleAmplitude"}, {208, 4, 1, "BurnoutRate"}, {212, 4, 1, "BurnoutLimit"},
    {216, 4, 1, "BurnoutTurn"}, {220, 4, 1, "BurnoutTurnRev"}, {224, 4, 1, "BurnoutLean"},
    {228, 4, 1, "BurnoutGrip"}, {232, 4, 1, "ReverseAcc"}, {236, 4, 1, "ReverseLimit"},
    {240, 4, 1, "GravityPitch"},
};
inline constexpr Field kAbility[] = {
    {24, 4, 1, "MaxCharges"},
};
inline constexpr Field kZone[] = {
    {32, 4, 3, "CenterOfMass"}, {48, 4, 1, "SSSValue"}, {52, 4, 1, "StaticFric"}, {56, 4, 1, "SlidingFric"},
    {60, 4, 1, "OptSlipPercent"}, {64, 4, 1, "SteeringLimit"}, {68, 4, 1, "TurnBias"}, {72, 4, 1, "TurnFactor"},
    {76, 4, 1, "TurnTorque"}, {80, 4, 1, "TurnLimit"}, {84, 4, 1, "TurnDamp"}, {88, 4, 1, "LeanFactor"},
    {92, 4, 1, "LeanTorque"}, {96, 4, 1, "LeanLimit"}, {100, 4, 1, "LeanDamp"}, {104, 4, 1, "LeanRate"},
};
inline constexpr Field kDamage[] = {
    {32, 4, 1, "ImpactThreshold"},
    {36, 4, 1, "WipeoutThreshold"}, {40, 4, 1, "WeightxferThreshold"}, {44, 4, 1, "ExplodeThreshold"},
    {48, 4, 1, "JoltThreshold"}, {52, 4, 1, "FatalBlow"}, {56, 4, 1, "WipeoutDelay"},
    {60, 4, 1, "DamageOutDelay"}, {64, 4, 1, "ExplosionDelay"}, {72, 4, 1, "ExplodeImpulse"},
};

// The values the game fills in when the file holds zero, in a vehSim.
inline constexpr Field kFilled[] = {{64, 4, 3, "Size"}, {80, 4, 3, "InertiaBox"}};

// aivVehicleTuning: what an AI driver believes the car can do. MaxSpeed, the curvature and acceleration limits, and tables by
// speed and gear; floats from end to end. The game mixes one for every car, the player's included (sub_82549D60).
inline constexpr Field kAiDriving[] = {{0, 4, 2195, "AI driving"}};

struct Part {
    uint16_t slot;  // of the pointer, in the vehSim
    std::span<const Field> fields;
};
inline constexpr Part kSimParts[] = {
    {136, kWheel},      {140, kWheel}, {144, kEngine}, {148, kTrans}, {152, kDrivetrain},
    {156, kDrivetrain}, {160, kAxle},  {164, kAxle},   {168, kAero},  {172, kFluid},
    {192, kTireFric},   {196, kNitro}, {200, kSsTurbo}, {204, kAirRide}, {208, kHydraulics},
};

struct Root {
    uint16_t slot;  // of the pointer, in the vehicle type
    std::span<const Field> fields;
    bool sim = false;
};
inline constexpr Root kRoots[] = {
    {84, kInput},  {88, kInput},     {92, kDamage},    {104, kSim, true}, {108, kSim, true}, {112, kGyro},
    {116, kGyro},  {120, kAbility},  {124, kAbility},  {128, kAiDriving}, {132, kAiDriving}, {136, kZone},
    {140, kZone},
};

// The upgrade table: pairs of pointer and u16 count, each with records of a size of its own.
inline constexpr uint16_t kUpgradeTable = 144;
struct Upgrades {
    uint16_t slot;    // of the pointer, in the table; the count follows it
    uint16_t record;  // bytes
    uint16_t least;   // records every file of the game has; the game reads some of them without asking for the count
};
inline constexpr Upgrades kUpgrades[] = {{12, 32, 7}, {20, 22, 2}, {28, 32, 2}, {36, 16, 1},
                                         {44, 20, 1}, {52, 14, 2}, {60, 14, 4}};
inline constexpr uint16_t kMaxUpgradeRecords = 32;

inline uint32_t Load(const uint8_t* p, uint32_t size) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < size; ++i) value = value << 8 | p[i];
    return value;
}
inline void Store(uint8_t* p, uint32_t size, uint32_t value) {
    for (uint32_t i = 0; i < size; ++i) p[i] = static_cast<uint8_t>(value >> (8 * (size - 1 - i)));
}
inline float AsFloat(uint32_t word) { return std::bit_cast<float>(word); }

// A physics file on disk, unpacked. `at` answers null for a pointer that leaves it.
struct FileImage {
    std::span<uint8_t> data;
    uint32_t root() const { return 0x50000000u; }
    uint8_t* at(uint32_t pointer, uint32_t size) const {
        const uint32_t offset = pointer - 0x50000000u;
        return pointer >= 0x50000000u && offset <= data.size() && size <= data.size() - offset ? data.data() + offset
                                                                                               : nullptr;
    }
};

// Where a value is: the pointers to follow from the vehicle type, then the offset. A slot of 0 is no step.
struct Place {
    uint16_t first = 0;
    uint16_t second = 0;
    uint16_t at = 0;
    uint8_t size = 0;
    bool operator==(const Place&) const = default;
};

struct Change {
    Place place;
    uint32_t mod = 0;    // as the mod's file has it
    uint32_t stock = 0;  // as the game's file has it
    const char* name = "";
};

template <class Image>
uint8_t* Follow(const Image& image, uint32_t type, const Place& place) {
    uint32_t object = type;
    for (const uint16_t slot : {place.first, place.second}) {
        if (!slot) continue;
        const uint8_t* pointer = image.at(object + slot, 4);
        if (!pointer) return nullptr;
        object = Load(pointer, 4);
    }
    return image.at(object + place.at, place.size);
}

struct Plan {
    std::vector<Change> changes;
    // Values that one of the two files does not have where the other has them: such a file was not made from the game's.
    uint32_t missing = 0;
    explicit operator bool() const { return !changes.empty(); }
};

inline Place UpgradeCountPlace(const Upgrades& upgrades) {
    return Place{kUpgradeTable, 0, static_cast<uint16_t>(upgrades.slot + 4), 2};
}
template <class Image>
uint32_t UpgradeCount(const Image& image, uint32_t type, const Upgrades& upgrades) {
    const uint8_t* count = Follow(image, type, UpgradeCountPlace(upgrades));
    return count ? Load(count, 2) : 0;
}

// Calls visit(Place, name) for every value that is physics, but for the upgrade table's.
template <class Visit>
void ForEachValue(Visit&& visit) {
    const auto object = [&](uint16_t first, uint16_t second, std::span<const Field> fields) {
        for (const Field& field : fields)
            for (uint16_t i = 0; i < field.count; ++i)
                visit(Place{first, second, static_cast<uint16_t>(field.at + i * field.size), field.size}, field.name);
    };
    for (const Root& root : kRoots) {
        object(root.slot, 0, root.fields);
        if (!root.sim) continue;
        for (const Part& part : kSimParts) object(root.slot, part.slot, part.fields);
    }
}

// The values `mod` and `stock` differ in. Of the upgrade records the stock file's count: more of them are cut off by the
// count, and for fewer there is no room in the loaded file, so those are only counted as missing.
template <class Mod, class Stock>
Plan Compare(const Mod& mod, uint32_t mod_type, const Stock& stock, uint32_t stock_type) {
    Plan plan;
    const auto compare = [&](const Place& place, const char* name) {
        const uint8_t* theirs = Follow(mod, mod_type, place);
        const uint8_t* ours = Follow(stock, stock_type, place);
        if (!theirs || !ours) {
            ++plan.missing;
            return;
        }
        const uint32_t from = Load(theirs, place.size), to = Load(ours, place.size);
        if (from != to) plan.changes.push_back(Change{place, from, to, name});
    };
    ForEachValue(compare);
    for (const Upgrades& upgrades : kUpgrades) {
        const uint32_t ours = UpgradeCount(stock, stock_type, upgrades);
        const uint32_t theirs = UpgradeCount(mod, mod_type, upgrades);
        if (ours > kMaxUpgradeRecords) continue;
        for (uint32_t at = 0; at < std::min(ours, theirs) * upgrades.record; at += 2)
            compare(Place{kUpgradeTable, upgrades.slot, static_cast<uint16_t>(at), 2}, "upgrade levels");
        if (theirs > ours) compare(UpgradeCountPlace(upgrades), "upgrade count");
        if (theirs < ours) plan.missing += (ours - theirs) * upgrades.record / 2;
    }
    return plan;
}

// Writes one side of the plan into a loaded file. Returns how many values could not be reached.
template <class Image>
uint32_t Write(const Image& image, uint32_t type, const Plan& plan, bool stock) {
    uint32_t lost = 0;
    for (const Change& change : plan.changes) {
        if (uint8_t* to = Follow(image, type, change.place)) {
            Store(to, change.place.size, stock ? change.stock : change.mod);
        } else {
            ++lost;
        }
    }
    return lost;
}

// Gives each of two plans of one file the places only the other has, with the file's own value there. Either side of either
// plan can then be written over any side of the other.
inline void Unite(Plan& a, Plan& b) {
    const auto key = [](const Place& p) {
        return uint64_t(p.first) << 48 | uint64_t(p.second) << 32 | uint64_t(p.at) << 16 | p.size;
    };
    const auto places = [&key](const Plan& plan) {
        std::vector<uint64_t> keys;
        for (const Change& change : plan.changes) keys.push_back(key(change.place));
        std::sort(keys.begin(), keys.end());
        return keys;
    };
    const auto add = [&key](Plan& to, const std::vector<uint64_t>& has, const std::vector<Change>& from) {
        for (const Change& change : from)
            if (!std::binary_search(has.begin(), has.end(), key(change.place)))
                to.changes.push_back(Change{change.place, change.mod, change.mod, change.name});
    };
    const std::vector<uint64_t> in_a = places(a), in_b = places(b);
    const std::vector<Change> of_a = a.changes;
    add(a, in_a, b.changes);
    add(b, in_b, of_a);
}

inline constexpr uint32_t kRootBytes = 148;
inline constexpr uint32_t kUpgradeTableBytes = 66;
inline uint32_t ObjectBytes(std::span<const Field> fields) {
    const Field& last = fields.back();
    return last.at + uint32_t(last.size) * last.count;
}

// Calls visit(pointer place in the file, object, bytes) for every object that holds physics, the vehicle type apart. An
// object that cannot be reached is visited as 0, and what it leads to is not visited.
template <class Image, class Visit>
void ForEachObject(const Image& image, uint32_t type, Visit&& visit) {
    const auto follow = [&](uint32_t from, uint32_t bytes) -> uint32_t {
        const uint8_t* pointer = image.at(from, 4);
        const uint32_t object = pointer ? Load(pointer, 4) : 0;
        const uint32_t reached = object && image.at(object, bytes) ? object : 0;
        visit(from, reached, bytes);
        return reached;
    };
    for (const Root& root : kRoots) {
        const uint32_t object = follow(type + root.slot, ObjectBytes(root.fields));
        if (!object || !root.sim) continue;
        for (const Part& part : kSimParts) follow(object + part.slot, ObjectBytes(part.fields));
    }
    const uint32_t table = follow(type + kUpgradeTable, kUpgradeTableBytes);
    if (!table) return;
    for (const Upgrades& upgrades : kUpgrades)
        follow(table + upgrades.slot, UpgradeCount(image, type, upgrades) * upgrades.record);
}

// Whether every value has a place of its own. In a file whose objects lie over each other, or are not all there, a value
// written for one field turns up as another, so putting the game's values in does not make it the game's car. No file the
// game ships is like that, and an editor that changes values does not make one.
template <class Image>
bool Sound(const Image& image, uint32_t type) {
    if (!image.at(type, kRootBytes)) return false;
    std::vector<std::pair<uint32_t, uint32_t>> taken{{type, kRootBytes}};
    bool whole = true;
    ForEachObject(image, type, [&](uint32_t, uint32_t object, uint32_t bytes) {
        whole &= object != 0;
        taken.emplace_back(object, bytes);
    });
    if (!whole) return false;
    for (const Upgrades& upgrades : kUpgrades) {
        const uint32_t count = UpgradeCount(image, type, upgrades);
        if (count < upgrades.least || count > kMaxUpgradeRecords) return false;
    }
    std::sort(taken.begin(), taken.end());
    for (size_t i = 1; i < taken.size(); ++i)
        if (taken[i].first - taken[i - 1].first < taken[i - 1].second) return false;
    return true;
}

// The physics of a loaded file as a file of its own, for comparing with one that comes later.
template <class Image>
std::vector<uint8_t> CopyPhysics(const Image& image, uint32_t type) {
    std::vector<uint8_t> out(kRootBytes);
    const uint8_t* root = image.at(type, kRootBytes);
    if (!root) return out;
    std::memcpy(out.data(), root, kRootBytes);
    struct Copied {
        uint32_t from = 0;  // 0: not there
        uint32_t to = 0;
    };
    // The object the pointer at `slot` of `owner` leads to.
    const auto copy = [&](const Copied& owner, uint32_t slot, uint32_t bytes) {
        const uint32_t pointer = owner.to + slot;
        const uint32_t from = Load(out.data() + pointer, 4);
        const uint8_t* object = from ? image.at(from, bytes) : nullptr;
        Store(out.data() + pointer, 4, object ? 0x50000000u + static_cast<uint32_t>(out.size()) : 0);
        if (!object) return Copied{};
        const Copied copied{from, static_cast<uint32_t>(out.size())};
        out.insert(out.end(), object, object + bytes);
        return copied;
    };
    const Copied whole{type, 0};
    for (const Root& part : kRoots) {
        const Copied object = copy(whole, part.slot, ObjectBytes(part.fields));
        if (!object.from || !part.sim) continue;
        for (const Part& inner : kSimParts) copy(object, inner.slot, ObjectBytes(inner.fields));
    }
    const Copied table = copy(whole, kUpgradeTable, kUpgradeTableBytes);
    if (table.from)
        for (const Upgrades& upgrades : kUpgrades)
            copy(table, upgrades.slot, UpgradeCount(image, type, upgrades) * upgrades.record);
    return out;
}

// Six values of Size and InertiaBox of the two vehSims.
struct Filled {
    uint32_t words[2][6] = {};
    bool operator==(const Filled&) const = default;
};
inline constexpr uint16_t kSimSlots[2] = {104, 108};

inline Place FilledPlace(int sim, int index) {
    return Place{kSimSlots[sim], 0, static_cast<uint16_t>(kFilled[index / 3].at + 4 * (index % 3)), 4};
}
template <class Image>
Filled ReadFilled(const Image& image, uint32_t type) {
    Filled filled;
    for (int sim = 0; sim < 2; ++sim)
        for (int i = 0; i < 6; ++i)
            if (const uint8_t* from = Follow(image, type, FilledPlace(sim, i))) filled.words[sim][i] = Load(from, 4);
    return filled;
}
template <class Image>
void WriteFilled(const Image& image, uint32_t type, const Filled& filled) {
    for (int sim = 0; sim < 2; ++sim)
        for (int i = 0; i < 6; ++i)
            if (uint8_t* to = Follow(image, type, FilledPlace(sim, i))) Store(to, 4, filled.words[sim][i]);
}
// What the game makes of `raw` (sub_8255D7F0): each number of Size that is zero comes from the model, and an InertiaBox that is
// zero throughout is Size times `inertia`. `natural` is what it made of zeros with the same model.
inline Filled FillIn(const Filled& raw, const Filled& natural, float inertia) {
    Filled out = raw;
    for (int sim = 0; sim < 2; ++sim) {
        uint32_t* words = out.words[sim];
        for (int i = 0; i < 3; ++i)
            if (AsFloat(words[i]) == 0.0f) words[i] = natural.words[sim][i];
        if (AsFloat(words[3]) != 0.0f || AsFloat(words[4]) != 0.0f || AsFloat(words[5]) != 0.0f) continue;
        for (int i = 0; i < 3; ++i) words[3 + i] = std::bit_cast<uint32_t>(AsFloat(words[i]) * inertia);
    }
    return out;
}

// Both sides after the game filled them in, added to the plan.
inline void AddFilled(Plan& plan, const Filled& mod, const Filled& stock) {
    for (int sim = 0; sim < 2; ++sim)
        for (int i = 0; i < 6; ++i)
            if (mod.words[sim][i] != stock.words[sim][i])
                plan.changes.push_back(
                    Change{FilledPlace(sim, i), mod.words[sim][i], stock.words[sim][i], kFilled[i / 3].name});
}

inline constexpr Place kMassAt{104, 0, 112, 4};
inline constexpr Place kPowerAt{108, 144, 4, 4};
inline constexpr Place kTopGearAt{108, 148, 12, 4};
template <class Image>
float ReadFloat(const Image& image, uint32_t type, const Place& place) {
    const uint8_t* from = Follow(image, type, place);
    return from ? AsFloat(Load(from, 4)) : 0.0f;
}

// The motorcycles of the game weigh about 250, its lightest car over 900.
inline constexpr float kBikeMassBelow = 600.0f;

// ---- performance samples (tune/vehicle/car_performance_sample_<n>.lst): the rating the class comes from, per level of
// upgrades. The first entry of a car and level is the one the game keeps (sub_8239C408).

struct Sample {
    int32_t mod = -1;  // 0, 50 or 100 percent of the upgrades; -1 is a free place
    float performance = 0.0f;
    float speed = 0.0f;
    bool operator==(const Sample&) const = default;
};
struct Samples {
    Sample at[3];
    bool complete() const { return at[0].mod >= 0 && at[1].mod >= 0 && at[2].mod >= 0; }
    bool operator==(const Samples&) const = default;
    const Sample* find(int32_t mod) const {
        for (const Sample& sample : at)
            if (sample.mod == mod) return &sample;
        return nullptr;
    }
    void add(const Sample& sample) {
        if (sample.mod < 0 || find(sample.mod)) return;
        for (Sample& place : at) {
            if (place.mod >= 0) continue;
            place = sample;
            return;
        }
    }
};

inline std::string LowerName(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return out;
}

// Calls visit(lowercase name, Sample) for each entry of a sample list.
template <class Visit>
void ReadSamples(std::string_view text, Visit&& visit) {
    const auto next = [&text]() -> std::string_view {
        const size_t from = text.find_first_not_of(" \t\r\n");
        if (from == std::string_view::npos) return text = {};
        text.remove_prefix(from);
        const bool brace = text.front() == '{' || text.front() == '}';
        const size_t size = brace ? 1 : std::min(text.find_first_of(" \t\r\n{}"), text.size());
        const std::string_view word = text.substr(0, size);
        text.remove_prefix(size);
        return word;
    };
    const auto number = [](std::string_view word) { return std::strtof(std::string(word).c_str(), nullptr); };
    std::string name;
    Sample sample;
    for (std::string_view word = next(); !word.empty(); word = next()) {
        if (word == "{") {
            name.clear();
            sample = {};
        } else if (word == "}") {
            if (!name.empty()) visit(name, sample);
            name.clear();
        } else if (word == "name") {
            name = LowerName(next());
        } else if (word == "mod") {
            sample.mod = static_cast<int32_t>(number(next()));
        } else if (word == "performance") {
            sample.performance = number(next());
        } else if (word == "speed") {
            sample.speed = number(next());
        }
    }
}

// How far a mod's rating is from the one of a car of the game, over the levels that one has. A level the mod does not rate
// counts as zero, so the slowest car is the closest to one without a rating.
inline float RatingDistance(const Samples& mod, const Samples& stock) {
    const auto number = [](float value) { return std::isfinite(value) ? value : 0.0f; };
    float sum = 0.0f;
    for (const Sample& sample : stock.at) {
        if (sample.mod < 0) continue;
        const Sample* theirs = mod.find(sample.mod);
        const float performance = (theirs ? number(theirs->performance) : 0.0f) - sample.performance;
        const float speed = (theirs ? number(theirs->speed) : 0.0f) - sample.speed;
        sum += performance * performance + speed * speed;
    }
    return sum;
}

}  // namespace larecomp::stock_physics
