// MCLA GPU renderer -- screen-space ambient occlusion. See ao.h.

#include "ao.h"
#include <rex/xenos/texture.h>
#include "gfx_preset_apply.h"

#include "cpu_timing.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "ao_fast.h"
#include "ao_halo.h"
#include "ao_paint.h"
#include "ao_rate_rules.h"
#include "ao_visibility.h"
#include "car_frame.h"
#include "capture_readback.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "hlsl/ao_contact_flags.hlsli"
#include "hlsl/cabin_shadow_rules.hlsli"
#include "mc_engine/camera/final_camera.h"
#include "mc_engine/camera/menu_camera.h"
#include "mc_engine/gameplay/cutscene_gallery.h"
#include "hlsl/interior_camera_rules.hlsli"
#include "ao_stable.h"
#include "car_rt_ao.h"
#include "car_rt_scene.h"
#include "rtao.h"
#include "rtao_denoise.h"
#include "noise_resolve.h"
#include "scene_noise.h"
#include "screen_shared.h"
#include "car_shadow_map.h"
#include "headlight_rig.h"
#include "headlight_types.h"
#include "light_convert.h"
#include "city_rt_shadow.h"
#include "contact_pass_rules.h"
#include "contact_pass_settings.h"
#include "contact_trace.h"
#include "contact_trace_bend.h"
#include "contact_trace_bend_pass.h"
#include "descriptors.h"
#include "device.h"
#include "format.h"
#include "frame.h"
#include "gbuffer.h"
#include "gi_apply.h"
#include "gpu_class.h"
#include "host_plan.h"
#include "host_shaders.h"
#include "live_text.h"
#include "pass_timing.h"
#include "pbr_screen_switch.h"
#include "split.h"
#include "ssgi_level.h"
#include "ssgi_light.h"
#include "ssgi_lights.h"
#include "ssgi_stable.h"
#include "texture_bytes.h"
#include "world_clock.h"
#include "traffic_shadow.h"
#include "vram_quality.h"


namespace mcla::gpu {

namespace {

bool ContactCabinView() {
  using mc::final_camera::PlayerCarView;
  const auto view = mc::final_camera::CurrentPlayerCarView();
  return cabin_shadow::CabinContactView(view == PlayerCarView::kGame, view == PlayerCarView::kCabin,
                                      CurrentRenderedCameraRig());
}

bool ContactDiagnosticRequested() {
  return contact_trace::CarMapDiagnostic(larecomp::settings::mcla_gpu_contact_shadows_view.Get()) != 0;
}

constexpr const char* kPrefix = "[ao census]";
constexpr uint8_t kWriteRgb = uint8_t(plume::RenderColorWriteEnable::RED) |
                              uint8_t(plume::RenderColorWriteEnable::GREEN) |
                              uint8_t(plume::RenderColorWriteEnable::BLUE);

// The registers the occlusion reads: PS c26 gLightAmbient, PS c39 gLightColor, VS c16 gLightPosDir
// (the direction the sunlight travels: at noon y is -0.867).
constexpr uint32_t kPsAmbient = 26;
constexpr uint32_t kPsSunColor = 39;
constexpr uint32_t kVsSunDirection = 16;
// VS c43: gReflectionParams, whose x is the road's wetness (0.095 dry, 1.17 in rain).
constexpr uint32_t kVsReflectionParams = 43;

// The settings the passes use that no cvar sets: the effect's falloff range as a share of the
// radius, the floor of the final visibility (no black blotches). The power of the visibility is
// part of the look (mcla_gpu_ao_intensity).
constexpr float kFalloffRatio = 0.615f;
static_assert(kFalloffRatio == ssgi_light::kFalloffRatio);  // the far ring's falloff (ssgi_light.h) is the same shape
constexpr float kMinVisibility = 0.1f;
static_assert(kMinVisibility == ao_paint::kStoredFloor);  // the paint's twin (ao_paint.h) assumes the same floor
// The frames the occlusion has to stay off before its images are given back.
constexpr uint32_t kReleaseAfterFrames = 60;
// Sizes below this (host pixels, either way) are not worth the passes.
constexpr uint32_t kMinRenderSize = 64;
// The history's flag in the push block's flags (hlsl/ao_temporal_ps.hlsl AoHistoryOn), and the flag
// of the pause/map view, whose vehicle pixels take the camera's motion like the world
// (AoVehiclesAsWorld).
constexpr uint32_t kHistoryFlag = 1u << 20;
constexpr uint32_t kVehiclesAsWorldFlag = 1u << 21;
static_assert(kHistoryFlag == rtao::kFilterHistory && kVehiclesAsWorldFlag == rtao::kFilterVehiclesAsWorld);  // the shared filter's helper (rtao_rules.h) sets the same bits
// per-frame noise filtering: the temporal pass over the contact shadows' image (hlsl/ao_temporal_ps.hlsl AoContactHistory): no wide blur where the history does not hold.
constexpr uint32_t kContactHistoryFlag = 1u << 22;
constexpr uint32_t kOldUncoveredRoadFlag = 1u << 31;  // the accumulation treats the road a moving car has left like any other, as it was
constexpr uint64_t kCarsMovedFrames = 32;            // for this long after a vehicle last moved the accumulation looks for moving vehicles
constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
// The vehicle table (hlsl/ao_temporal_ps.hlsl): a row an ID, four texels a row (the three columns of
// the matrix and the usable flag, hlsl/temporal_vehicle_table_ps.hlsl).
constexpr plume::RenderFormat kVehicleTableFormat = plume::RenderFormat::R32G32B32A32_FLOAT;
constexpr uint32_t kVehicleTableWidth = 4;
// The vehicle summary line is printed every this many guest frames (and once, the first time a table
// is drawn).
constexpr uint64_t kVehicleLogEvery = 3600;
// The G-buffer's normals: a summary line of the frames' use and reasons every this many frames.
constexpr uint64_t kNormalLogEvery = 3600;
// The vertex constants' view inverse is taken as the frame's own camera once it matched the
// anchor's within kVsMatch in a frame whose camera moved by at least kVsMoved (an entry of the
// view inverse: a step of that size shows in it; a stale copy of the last frame's would not match).
constexpr double kVsMatch = 5e-4;
constexpr double kVsMoved = 5e-3;
// The sky and anything the linearisation could not place (hlsl/ao_common.hlsli kAoSky).
constexpr float kSkyDistance = 60000.0f;

// The flags of the apply pass (hlsl/ao_apply_ps.hlsl): the occlusion's term, the contact shadows', the
// game's shadow mask.
constexpr uint32_t kApplyOcclusionFlag = 1u << 22;
constexpr uint32_t kApplyContactFlag = 1u << 23;
constexpr uint32_t kApplyMaskFlag = 1u << 24;
// The contact shadows' image is at the picture's size while the occlusion's images are half size (hlsl/ao_apply_ps.hlsl AoContactFull; Plan::SplitContact):
// the apply then reads it without an upsample and takes its depth from the high 16 bits of slots2.y (the low 16 are the bounce light's colour slot).
// (The bounce light's own packing: bindless slots are below 32768, so two fit one word.)
constexpr uint32_t kApplyContactFullFlag = 1u << 21;
constexpr uint32_t kApplyHighSlotShift = 16;
static_assert(kBindlessTextureCount <= (1u << kApplyHighSlotShift), "two bindless slots must fit one 32 bit word");
static_assert(kBindlessTextureCount <= (1u << 15), "the body visibility slot shares its high bit with the enabled flag");
static_assert(kBindlessTextureCount <= (1u << ao_gbuffer::kSlotShift), "the normal image's slot rides in the high half of a word whose low half is another slot or a small number");
// The power the occlusion is raised to on a car's paint rides in the apply's flags, bits 17-20 (ao_paint.h; the denoise's radius is
// there in the base push and the apply does not read it, so the code replaces it).
// The colour chain's level 0 takes one MSAA sample of each pixel, the host sample in slots2.x (hlsl/ao_color_ps.hlsl AoOneSample; Plan::OneSampleColour).
constexpr uint32_t kColourOneSampleFlag = 1u << 21;
// The bounce light's apply (hlsl/ao_apply_ps.hlsl, AO_GI): its gain limit rides in flags bits 8-15 (the slices'
// and steps' place, which the apply does not read) and its cap in bits 26-31 (ssgi_light.h LimitCode and
// CapCode), and its debug views are 16 to 21 (mcla_gpu_ssgi_view 1 to 6). The far ring's steps ride in the main
// pass's flags, bits 26-28, and its reach in extra.w (hlsl/ao_main_ps.hlsl).
constexpr uint32_t kGiFarStepsShift = 26;
constexpr uint32_t kGiFarStepsMask = 0x7u << kGiFarStepsShift;
constexpr uint32_t kGiFastGatherFlag = 1u << 25;
constexpr uint32_t kGiFastFilterPlaneFlag = 1u << 25;  // the a-trous pass has its own flags
constexpr uint32_t kGiApplyViewBase = 15;
// The frames the bounce light's images are kept after the last frame that used them: a pause spell (the
// pause menu's and the map's world runs the plain occlusion) does not make them again.
constexpr uint32_t kGiReleaseAfterFrames = 600;
// The flag of the pass that does the contact shadows' filter (hlsl/ao_common.hlsli AoContactFilter): one 3x3
// pass whose weights also fall with the difference of the visibility. The denoise pass has it, or, with
// mcla_gpu_contact_shadows_fast, the apply pass (which then reads the march's image and has no filter pass).
constexpr uint32_t kContactFilterFlag = 1u << 25;
// The debug views of the contact shadows are 8 to 11 in the apply pass's view field (the occlusion's
// are 1 to 6); the raw contact diagnostic views are 8 to 15.
constexpr uint32_t kContactViewBase = 7;
// mcla_gpu_contact_shadows_view 5: the car's shadow map's term alone. The contact march writes it in place of the visibility (flag
// contact_trace.h kCarMapViewFlag) and the apply shows it as its view 9, the contact visibility.
constexpr int kContactViewCarMap = 5;
// mcla_gpu_contact_shadows_view 6: the sun's visibility the apply's share of the light took (the mask on the world, the game's car sun image on a
// car), the apply's view 13 (hlsl/ao_apply_ps.hlsl).
constexpr int kContactViewCarSun = 6;
constexpr uint32_t kVehicleSunView = 13;
// mcla_gpu_contact_shadows_view 7: the ray traced sun term alone (car_rt_ao.h), shown the same way as the car's map's (flag car_rt_ao::kContactViewFlag).
// It was 6 on the ray tracing line before the car sun image took that number on main.
constexpr int kContactViewRt = 7;
// The apply's debug view of the pixels the depth pass took for vehicles (the setting's 8: the contact
// shadows' views are 8 to 11 in the shader).
constexpr uint32_t kVehicleView = 12;

// Contact shadows. The game's shadow mask: the page of the resolve that makes it (the 1280x720
// k_8_8_8_8 collector output, resolved at the main view's phase 0x4000), a texture key's base page.
constexpr uint8_t kTextureFormat8888 = vis::kMaskFormat;  // xenos::TextureFormat::k_8_8_8_8
// The game's car sun image (contact_trace.h "a car's own sun visibility"): the page the day's 256x256 k_8_8_8_8 top-down image is resolved into
// (the same page holds a 512x512 k_8 shadow at night, which the format tells apart), a square image of 128 to 1024 texels.
constexpr uint32_t kCarSunPage = 0x0329E000u >> 12;
constexpr uint32_t kCarSunMinSize = 128;
constexpr uint32_t kCarSunMaxSize = 1024;
// The apply's slots.x and slots.y carry the car sun image's slot and its lookup's (hlsl/ao_apply_ps.hlsl ApplyLoadStored): the high 16 bits of
// slots.x are the image's slot, slots.y bit 8 says the frame has one and its high 16 bits are the lookup image's slot.
constexpr uint32_t kCarSunOnFlag = 1u << 8;
constexpr uint32_t kCarSunSlotShift = 16;
static_assert(kBindlessTextureCount <= (1u << kCarSunSlotShift), "a bindless slot must fit the high half of slots.x and slots.y");
// The sun's elevation gate: no contact shadows at this many degrees and below (the night's light
// points up, 19 h is at 2.5 degrees with a grey sun), all of them from kGateFullDegrees.
constexpr double kGateOffDegrees = 3.0;
constexpr double kGateFullDegrees = 12.0;
// The wetness gate (VS c43.x: 0.095 dry, 1.17 in rain): full strength up to kWetDry, none from
// kWetDry + kWetSpan.
constexpr float kWetDry = 0.2f;
constexpr float kWetSpan = 0.5f;
// The ray grows with a low sun, 0.7 / tan(elevation), kept between 1 and 3 times the setting
// (contact_trace.h LengthGrow), and its steps are contact_trace.h's too.
// The distance fade of the contact shadows, in world units: a ray of a few tenths of a metre is
// under a pixel far away.
constexpr float kContactFadeStart = 40.0f;
constexpr float kContactFadeEnd = 80.0f;

// The SSGI test (hlsl/ao_color_ps.hlsl, the bitmask pass of hlsl/ao_main_ps.hlsl): the images are RGBA16F
// (the colour chain's three, and the main pass's visibility + bounce); a sample's radiance is capped at
// a multiple of the frame's ambient + sun and never under ssgi_light.h kCapFloor, so that a night's dim
// constants (ambient 0.05) do not cap a lamp's pool to nothing.
constexpr plume::RenderFormat kGiFormat = plume::RenderFormat::R16G16B16A16_FLOAT;
constexpr float kGiCapFloor = ssgi_light::kCapFloor;
// The bounce light's limit (bits 8-15) and cap (bits 26-31) ride in the apply's flags beside the apply's own three
// (bits 22-24) and the contact filter's bit 25: none may overlap.
static_assert(((ssgi_light::kLimitMask | ssgi_light::kCapMask) &
               (kApplyOcclusionFlag | kApplyContactFlag | kApplyMaskFlag | kContactFilterFlag)) == 0,
              "the bounce light's limit and cap bits must not overlap the apply's flags or the contact filter flag");
static_assert((ao_paint::kCodeMask & (0xFFu | ssgi_light::kLimitMask | ssgi_light::kCapMask | (1u << 16) | kApplyContactFullFlag | kApplyOcclusionFlag |
                                      kApplyContactFlag | kApplyMaskFlag | kContactFilterFlag)) == 0,
              "the paint power's code must not overlap any other flag of the apply");
// The debug pictures of mcla_gpu_ssgi_test_view, as the colour view pass numbers them (ao_color_ps.hlsl
// pass 2): the image's rgb, its yzw, its x, its yzw cleaned by a 5x5 mean.
constexpr uint32_t kGiViewRgb = 1;
constexpr uint32_t kGiViewBounce = 2;
constexpr uint32_t kGiViewGrey = 3;
constexpr uint32_t kGiViewBounceMean = 4;
// What the colour view pass multiplies a debug picture by (ao_color_ps.hlsl kViewScale): a view that is
// a weight asks for it back so that 1 is white.
constexpr float kGiViewScale = 0.3f;

float Smoothstep(double edge0, double edge1, double x) {
  const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
  return float(t * t * (3.0 - 2.0 * t));
}

// The looks of mcla_gpu_ao_intensity (the pause menu's AO INTENSITY row): the darkening's strength,
// the radius in the game's world units, the power of the visibility and the direct share (how much
// of the sun-lit part is darkened too). "default" is the setting's default.
struct LookDef {
  const char* name;
  float strength;
  float radius;
  float power;
  float direct;
};
constexpr LookDef kLooks[] = {
    {"light", 1.0f, 2.5f, 3.2f, 0.25f},
    {"default", 1.0f, 3.0f, 3.6f, 0.375f},
    {"strong", 1.0f, 3.5f, 4.0f, 0.5f},
    {"max", 1.0f, 3.75f, 4.5f, 0.75f},
};
constexpr uint32_t kLookCount = sizeof(kLooks) / sizeof(kLooks[0]);
constexpr uint32_t kDefaultLook = 1;

// The index of mcla_gpu_ao_intensity's look; anything the list does not know is the default.
uint32_t ReadLookIndex() {
  std::string value = larecomp::settings::mcla_gpu_ao_intensity.Get();
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  for (uint32_t i = 0; i < kLookCount; ++i) {
    if (value == kLooks[i].name) {
      return i;
    }
  }
  return kDefaultLook;
}

// A matrix that can be a camera's view inverse: finite, the last column (0, 0, 0, 1), unit axes.
bool PoseSane(const temporal::Mat4& w) {
  if (!temporal::Finite(w)) {
    return false;
  }
  if (std::fabs(w.m[0][3]) > 1e-3 || std::fabs(w.m[1][3]) > 1e-3 || std::fabs(w.m[2][3]) > 1e-3 ||
      std::fabs(w.m[3][3] - 1.0) > 1e-3) {
    return false;
  }
  for (int r = 0; r < 3; ++r) {
    const double length = std::sqrt(w.m[r][0] * w.m[r][0] + w.m[r][1] * w.m[r][1] +
                                    w.m[r][2] * w.m[r][2]);
    if (!(length > 0.98 && length < 1.02)) {
      return false;
    }
  }
  return true;
}

float BankFloat(const uint8_t* bank, uint32_t reg, uint32_t comp) {
  return std::bit_cast<float>(LoadBe32(bank + reg * 16 + comp * 4));
}

double Length3(const float v[3]) {
  return std::sqrt(double(v[0]) * v[0] + double(v[1]) * v[1] + double(v[2]) * v[2]);
}

std::string Vec3(const float v[3]) {
  return std::format("({:.4g}, {:.4g}, {:.4g})", v[0], v[1], v[2]);
}

std::string RefusalNames(uint32_t refused) {
  static const char* const kNames[] = {
      "not a depth copy",
      "not the main view's depth",
      "inside EndTiling",
      "not the first qualifying one of the frame",
      "after the anchor or the composite marker",
      "not into 078B0000",
      "the same call clears the depth",
      "the rectangle does not start at the origin or leaves the picture",
      "another tile of the picture the trigger covered whole",
      "the destination is smaller than the main target (a 4x view's tile texture)"};
  std::string out;
  for (uint32_t i = 0; i < 10; ++i) {
    if (refused & (1u << i)) {
      out += std::format("{}{}", out.empty() ? "" : ", ", kNames[i]);
    }
  }
  return out;
}

const char* ModeName(AmbientOcclusion::Mode mode) {
  switch (mode) {
    case AmbientOcclusion::Mode::kOff: return "off";
    case AmbientOcclusion::Mode::kHigh: return "high";
    case AmbientOcclusion::Mode::kUltra: return "ultra";
  }
  return "?";
}

// The string settings are read through LiveText: the pause menu's thread writes the cvar's string while
// this one reads it (live_text.h).
LiveText& AoSetting() {
  static LiveText text("mcla_gpu_ao");
  return text;
}

LiveText& SsgiSetting() {
  static LiveText text("mcla_gpu_ssgi");
  return text;
}

// The bounce light's strength level (mcla_gpu_ssgi_intensity), through LiveText like the settings above: its words
// are longer than 7 characters ("stronger", "strongest"), which LiveText holds in full now (live_text.h). The
// compare key does not flip this setting (it is not in compare::kEffects): the flip of the bounce light
// (mcla_gpu_ssgi) keeps the level the player chose.
LiveText& SsgiLevelSetting() {
  static LiveText text("mcla_gpu_ssgi_intensity");
  return text;
}

ssgi_level::Level ReadSsgiLevel() {
  return ssgi_level::Resolve(SsgiLevelSetting().Get());
}

// The levels of host_plan.h are the owners' Modes, in the same order.
static_assert(uint8_t(host_plan::Level::kOff) == uint8_t(AmbientOcclusion::Mode::kOff) &&
              uint8_t(host_plan::Level::kHigh) == uint8_t(AmbientOcclusion::Mode::kHigh) &&
              uint8_t(host_plan::Level::kUltra) == uint8_t(AmbientOcclusion::Mode::kUltra));
static_assert(uint8_t(contact_pass::Level::kOff) == uint8_t(host_plan::Level::kOff) &&
              uint8_t(contact_pass::Level::kHigh) == uint8_t(host_plan::Level::kHigh) &&
              uint8_t(contact_pass::Level::kUltra) == uint8_t(host_plan::Level::kUltra));
AmbientOcclusion::Mode ToMode(host_plan::Level level) {
  return AmbientOcclusion::Mode(uint8_t(level));
}
host_plan::Level ToLevel(AmbientOcclusion::Mode mode) {
  return host_plan::Level(uint8_t(mode));
}

// Draws and the startup precache use the same live AO decision.
host_plan::Choice AoChoice() {
  const std::string text = AoSetting().Get();
  return host_plan::OcclusionChoice(text, rtao_setting::DecideFor(text));
}

AmbientOcclusion::Mode ReadMode(const rtao_setting::Decision& decision) {
  return ToMode(decision.screen);
}

std::string Lower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  return value;
}

contact_pass::Decision ContactDecision(const traffic_shadow::FrameSelection* frame = nullptr) {
  return contact_pass::DecideSettings(larecomp::settings::g_gpu, AoSetting().Get(), gpu_class::Current(),
                                      gpu_class::CurrentRtTier(), frame);
}

// The pass size follows the highest quality row whose term uses it. Debug blockers
// may request the pass for comparison, but do not turn on the under-vehicle term.
host_plan::Choice ContactChoice() {
  const contact_pass::Decision decision = ContactDecision();
  return {.level = host_plan::Level(uint8_t(decision.level))};
}

// mcla_gpu_ssgi with the auto value resolved for this GPU (gpu_class.h, host_plan.h): off, high or ultra. Its
// `auto` is off until the class is known (and off on every class for now). That the occlusion is on is
// asked where it is used (host_plan::Decide holds it off for the precache, BeginFrame for the draws).
host_plan::Choice BounceChoice() {
  return host_plan::Resolve(host_plan::Pass::kBounce, gpu_class::Current(), gpu_class::Known(),
                            SsgiSetting().Get());
}

AmbientOcclusion::Mode ReadSsgiMode() {
  return ToMode(BounceChoice().level);
}

// A binary16 as a float.
float HalfToFloat(uint16_t h) {
  const uint32_t sign = uint32_t(h & 0x8000u) << 16;
  uint32_t exponent = (h >> 10) & 0x1Fu;
  uint32_t mantissa = h & 0x3FFu;
  uint32_t bits;
  if (exponent == 0) {
    if (mantissa == 0) {
      bits = sign;
    } else {
      exponent = 127 - 15 + 1;
      while ((mantissa & 0x400u) == 0) {
        mantissa <<= 1;
        --exponent;
      }
      mantissa &= 0x3FFu;
      bits = sign | (exponent << 23) | (mantissa << 13);
    }
  } else if (exponent == 31) {
    bits = sign | 0x7F800000u | (mantissa << 13);
  } else {
    bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
  }
  return std::bit_cast<float>(bits);
}

// A light constant that is a usable amount (a draw whose shaders do not use the register can leave
// anything there).
float Usable(float x) {
  return std::isfinite(x) && x > 0.0f ? x : 0.0f;
}

float Luma(const float c[3]) {
  return 0.2126f * Usable(c[0]) + 0.7152f * Usable(c[1]) + 0.0722f * Usable(c[2]);
}

}  // namespace

bool AmbientOcclusion::LightRaw::operator==(const LightRaw& o) const {
  return std::memcmp(dwords, o.dwords, sizeof(dwords)) == 0;
}

void AmbientOcclusion::DecodeLight(const LightRaw& raw, float ambient[3], float sun[3],
                                   float dir[3]) {
  for (int i = 0; i < 3; ++i) {
    ambient[i] = std::bit_cast<float>(raw.dwords[i]);
    sun[i] = std::bit_cast<float>(raw.dwords[3 + i]);
    dir[i] = std::bit_cast<float>(raw.dwords[6 + i]);
  }
}

AmbientOcclusion::AmbientOcclusion() = default;

AmbientOcclusion::~AmbientOcclusion() {
  Shutdown();
}

// ---------------------------------------------------------------------------
// start and end
// ---------------------------------------------------------------------------

uint32_t AmbientOcclusion::ApplyVariant(bool debug, uint32_t host_samples) {
  const uint32_t log2_samples = std::min(uint32_t(std::countr_zero(std::max(host_samples, 1u))), 3u);
  return kVApplyBase + (debug ? 4u : 0u) + log2_samples;
}

uint32_t AmbientOcclusion::GiApplyVariant(bool debug, uint32_t host_samples) {
  const uint32_t log2_samples = std::min(uint32_t(std::countr_zero(std::max(host_samples, 1u))), 3u);
  return kVApplyGiBase + (debug ? 4u : 0u) + log2_samples;
}

uint32_t AmbientOcclusion::GiViewVariant(uint32_t host_samples) {
  const uint32_t log2_samples = std::min(uint32_t(std::countr_zero(std::max(host_samples, 1u))), 3u);
  return kVGiView + log2_samples;
}

uint32_t AmbientOcclusion::MainVariant(bool fewer) {
  if (larecomp::settings::mcla_gpu_ao_bitmask.Get()) {
    const bool fast = larecomp::settings::mcla_gpu_ao_fast_math.Get();
    if (ao_fast::PlainCounts(fewer) == ao_fast::Counts::kHigh) return fast ? kVMask2 : kVMask2Exact;
    return fast ? kVMask3 : kVMask3Exact;
  }
  return ao_fast::PlainCounts(fewer) == ao_fast::Counts::kHigh ? kVMain2 : kVMain3;
}

uint32_t AmbientOcclusion::MainGiVariant(bool fewer, uint32_t far_steps, bool fast_math) {
  switch (ao_fast::GiCounts(fewer, far_steps)) {
    case ao_fast::Counts::kUltra: return fast_math ? kVMainGi3 : kVMainGi3Exact;
    case ao_fast::Counts::kHigh: return fast_math ? kVMainGi2 : kVMainGi2Exact;
    default: return kVMainGi;  // a ring of another number of steps (the debug override): the pass that reads the counts
  }
}

uint32_t AmbientOcclusion::GiPlan::FarStepsSent() const {
  return reach > 0.0f ? std::min(far_steps, ssgi_light::kFarStepsMax) : 0u;
}

std::string AmbientOcclusion::VariantName(uint32_t variant) {
  switch (variant) {
    case kVDepth: return "ao depth";
    case kVDepthMs: return "ao depth (multisampled)";
    case kVMip: return "ao depth level";
    case kVMain: return "ao visibility";
    case kVDenoise: return "ao denoise";
    case kVTemporal: return "ao temporal";
    case kVTemporalMs: return "ao temporal (multisampled)";
    case kVTemporalCheap: return "ao temporal filter";
    case kVTemporalCheapMs: return "ao temporal filter (multisampled)";
    case kVVehicleTable: return "ao vehicle table";
    case kVContact: return "ao contact shadows";
    case kVContactDiagnostic: return "ao contact shadows (diagnostic)";
    case kVMain3: return "ao visibility 3x3";
    case kVMain2: return "ao visibility 2x2";
    case kVMask3: return "ao bitmask 3x3";
    case kVMask2: return "ao bitmask 2x2";
    case kVMask3Exact: return "ao bitmask 3x3 (exact acos)";
    case kVMask2Exact: return "ao bitmask 2x2 (exact acos)";
    case kVMainGi: return "ssgi visibility bitmask";
    case kVMainGi3: return "ssgi visibility bitmask 3x3+2";
    case kVMainGi2: return "ssgi visibility bitmask 2x2+1";
    case kVMainGi3Exact: return "ssgi visibility bitmask 3x3+2 (exact acos)";
    case kVMainGi2Exact: return "ssgi visibility bitmask 2x2+1 (exact acos)";
    case kVColor: return "ssgi colour";
    case kVColorMs: return "ssgi colour (multisampled)";
    case kVColorMip: return "ssgi colour level";
    case kVDenoiseGi: return "ssgi denoise";
    case kVTemporalGi: return "ssgi temporal";
    case kVTemporalGiMs: return "ssgi temporal (multisampled)";
    case kVAtrous: return "ssgi a-trous";
    case kVMainGiQuarterHigh: return "ssgi quarter 2x4+1";
    case kVMainGiQuarterHighExact: return "ssgi quarter 2x4+1 (exact acos)";
    case kVNormal: return "ao normals";
    case kVNormalMs: return "ao normals (multisampled)";
    default: break;
  }
  if (variant >= kVGiView && variant < kVGiView + 4) {
    return std::format("ssgi view {}x", 1u << (variant - kVGiView));
  }
  if (variant >= kVApplyGiBase) {
    const uint32_t gi_index = variant - kVApplyGiBase;
    return std::format("ssgi {} {}x", (gi_index & 4) ? "apply view" : "apply", 1u << (gi_index & 3));
  }
  const uint32_t index = variant - kVApplyBase;
  return std::format("ao {} {}x", (index & 4) ? "view" : "apply", 1u << (index & 3));
}

void AmbientOcclusion::Initialize(Device& device, FrameRing& frames, BindlessHeap& heap,
                                  HostPasses& passes, EdramTargets& edram,
                                  PassTiming& pass_timing, ResolveCache& resolve, UploadRing& upload) {
  resolve_ = &resolve;
  device_ = &device;
  frames_ = &frames;
  upload_ = &upload;
  heap_ = &heap;
  passes_ = &passes;
  edram_ = &edram;
  pass_timing_ = &pass_timing;
  // The host pass layout (host_passes.h) with a push block of 128 bytes instead of 48: the four
  // texture sets, the sampler set, the push range at (b0, space4), for both stages as there.
  plume::RenderPipelineLayoutBuilder builder;
  builder.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
  for (uint32_t set = 0; set < 4; ++set) {
    builder.addDescriptorSet(heap.texture_set_builder());
  }
  builder.addDescriptorSet(heap.sampler_set_builder());
  builder.addPushConstant(0, 4, sizeof(Push),
                          plume::RenderShaderStageFlag::VERTEX | plume::RenderShaderStageFlag::PIXEL);
  builder.end();
  layout_ = device.CreatePipelineLayout(builder, "ao layout");
  bool ok = layout_ != nullptr;
  // The contact shader and its pipeline group are prepared at startup even when its terms are off, so a
  // live row change can draw on its first frame. If making that optional shader fails, EnsureContactShader
  // retries it when wanted and HoldUntilBuilt keeps the pass off while any missing pipeline is built.
  // The bounce light's shaders (the passes after
  // kCorePassCount) the same way: made below where it is on at the start (it is off on every class for
  // now), else when it is switched on (EnsureGiShaders).
  const host_plan::Choice occlusion_at_start = AoChoice();
  const host_plan::Choice contact_at_start_choice = ContactChoice();
  host_plan::Choice bounce_at_start_choice =
      host_plan::HoldBounce(BounceChoice(), occlusion_at_start.level);  // it needs the occlusion's images
  const bool contact_at_start = contact_at_start_choice.level != host_plan::Level::kOff;
  contact_shader_failed_ = false;
  contact_diagnostic_shader_failed_ = false;
  contact_pass_level_ = host_plan::Level::kOff;
  contact_map_owned_ = false;
  listed_.fill(false);
  start_chain_kinds_ = 0;
  chain_side_ = larecomp::settings::mcla_gpu_screen_extract.Get();  // the side whose chain pipelines the start lists (ListPrecache, Renderer)
  occlusion_built_ = false;
  contact_built_ = false;
  bounce_built_ = false;
  for (uint32_t i = 0; i < kPassCount && ok; ++i) {
    if (!CorePass(i)) {
      continue;
    }
    const HostShaderBlob blob = AmbientOcclusionPixelShader(i);
    shaders_[i] = passes.CreateShader(blob.data, blob.size, blob.name);
    if (i == kPassContact && !contact_at_start) {
      // Compile this optional shader and its small pipeline group in the boot
      // precache. A later visible-row change can then draw the first active
      // frame without holding the contact contribution for a live compile.
      if (!shaders_[i]) {
        REXLOG_WARN("[gpu] ao: the contact shader could not be prepared for a live row change; it will be retried when needed");
      }
      continue;  // A failed contact prewarm must not disable ambient occlusion.
    }
    ok = shaders_[i] != nullptr;
  }
  if (ok && contact_at_start && ContactDiagnosticRequested()) {
    (void)EnsureContactDiagnosticShader();  // the ordinary contact shader remains the fallback if this view cannot be made
  }
  if (!ok) {
    REXLOG_ERROR("[gpu] ao: the layout or a shader could not be made: no ambient occlusion this "
                 "session");
    for (auto& shader : shaders_) {
      shader.reset();
    }
    layout_.reset();
    return;
  }
  // The vehicle table's rows are drawn with the temporal system's own shader (three float4 of push
  // constants as the three columns, a flag in the fourth texel) into an image of the occlusion's own.
  // Without it the vehicles keep no history (the wide blur, as before the vehicles' motion was used).
  const HostShaderBlob table = TemporalVehicleTablePixelShader();
  vehicle_table_shader_ = passes.CreateShader(table.data, table.size, table.name);
  if (!vehicle_table_shader_) {
    REXLOG_ERROR("[gpu] ao: the vehicle table's shader could not be made: the vehicles' pixels keep "
                 "no history this session (the wide blur)");
  }
  ready_ = true;
  contact_bend_ = std::make_unique<ContactBendPass>();
  contact_bend_ready_ = contact_bend_->Initialize(device, frames, passes,
      contact_at_start && contact_trace::BlockersFor(larecomp::settings::mcla_gpu_contact_blockers.Get()) == contact_trace::Blockers::kBend);
  if (!contact_bend_ready_ && contact_trace::BlockersFor(larecomp::settings::mcla_gpu_contact_blockers.Get()) == contact_trace::Blockers::kBend)
    REXLOG_WARN("[gpu] contact shadows: Bend's compute pass is unavailable; using the previous march");
  if (bounce_at_start_choice.level != host_plan::Level::kOff && !EnsureGiShaders()) {
    bounce_at_start_choice.level = host_plan::Level::kOff;  // EnsureGiShaders said why
  }
  ListPrecache(occlusion_at_start, contact_at_start_choice, bounce_at_start_choice);
}

void AmbientOcclusion::InitializeRtAo(CarRtScene& scene, CityRtScene* city, RtSceneService& service) {
  if (!device_ || !frames_ || !heap_ || !passes_ || !pass_timing_)
    return;
  // The pass is not built yet, so the process's own decision still says NOT READY: the precache is listed as if it were (the gate stays shut only until Initialize publishes it).
  const bool at_start = rtao_setting::Decide(gpu_class::Current(), gpu_class::Known(), gpu_class::CurrentRtTier(),
                                             rtao_setting::ParseChoice(AoSetting().Get()), true).rt;
  rtao_scene_ = &scene;
  rtao_ = std::make_unique<RtAo>();
  rtao_->Initialize(*device_, *frames_, *heap_, *passes_, *pass_timing_, scene, city, service, at_start);
}

bool AmbientOcclusion::rtao_wanted() const { return rtao_ && rtao_->wanted(); }

void AmbientOcclusion::SetRtAoRawMode(bool raw) {
  if (rtao_)
    rtao_->SetRawMode(raw);
}

uint64_t AmbientOcclusion::RtAoHeldBytes() const { return rtao_ ? rtao_->HeldBytes() : 0; }

void AmbientOcclusion::InitializeCarRt(CarRtScene* scene, const CarFrame* car_frame) {
  if (!ready_ || !device_ || !passes_) {
    return;  // the occlusion's own passes could not be made: there is nothing to trace for
  }
  if (!rt_ao_) {
    rt_ao_ = std::make_unique<CarRtAo>();
  }
  // Listed with the start's precache where the occlusion or the contact shadows are on at the start (their `auto` resolved for this GPU).
  const bool at_start = AoChoice().level != host_plan::Level::kOff || ContactChoice().level != host_plan::Level::kOff;
  rt_ao_->Initialize(*device_, *frames_, *heap_, *passes_, *pass_timing_, scene, car_frame, at_start);
}

bool AmbientOcclusion::EnsureGiShaders() {
  if (gi_ready_) {
    return true;
  }
  if (!ready_ || gi_shaders_failed_) {
    return false;
  }
  // The bounce light's shaders (and the debug override's) are made where the bounce light is on at the
  // start, or the first time it is asked for after (a session without it holds the occlusion's alone); a
  // failure takes the bounce light only.
  bool ok = true;
  for (uint32_t i = kCorePassCount; i < kPassCount && ok; ++i) {
    if (!BounceShaderPass(i)) {
      continue;  // the occlusion, normal and contact-diagnostic shaders have their own owners
    }
    const HostShaderBlob blob = AmbientOcclusionPixelShader(i);
    shaders_[i] = passes_->CreateShader(blob.data, blob.size, blob.name);
    ok = shaders_[i] != nullptr;
  }
  if (!ok) {
    for (uint32_t i = kCorePassCount; i < kPassCount; ++i) {
      if (BounceShaderPass(i)) {
        shaders_[i].reset();
      }
    }
    gi_shaders_failed_ = true;
    REXLOG_ERROR("[gpu] ao: a shader of the bounce light could not be made: no bounce light this "
                 "session (the occlusion is not affected)");
    return false;
  }
  gi_ready_ = true;
  return true;
}

void AmbientOcclusion::Shutdown() {
  // The host builder's functions name this object's layout and shaders: stop it first.
  if (passes_) {
    passes_->precache().Stop();
    body_shadow_.Shutdown(*passes_);
  }
  if (contact_bend_) contact_bend_->Shutdown();
  contact_bend_.reset();
  contact_bend_ready_ = false;
  shadow_fit_depth_.Shutdown();
  if (rtao_) {
    rtao_->Shutdown();
    rtao_.reset();
    rtao_scene_ = nullptr;
  }
  if (rt_ao_) {
    rt_ao_->Shutdown();  // its layout, shader and image (the car's structures are the scene's)
  }
  // The GPU is idle and the heap goes later: the slots are not handed back (PostAa::Shutdown).
  ++generation_;
  probe_buffer_.reset();
  probe_busy_ = false;
  raw_ = HostImage{};
  for (HostImage& image : capture_terms_) image = HostImage{};
  denoised_ = HostImage{};
  contact_raw_ = HostImage{};
  contact_dn_ = HostImage{};
  for (HostImage& image : contact_hist_.image) {
    image = HostImage{};
  }
  contact_hist_.valid = false;
  for (HostImage& image : history_) {
    image = HostImage{};
  }
  weight_ = HostImage{};
  gi_ = HostImage{};
  gi_dn_ = HostImage{};
  for (HostImage& image : gi_hist_) {
    image = HostImage{};
  }
  gi_weight_ = HostImage{};
  for (HostImage& image : gi_depth_) {
    image = HostImage{};
  }
  for (HostImage& image : gi_depth_mip_) {
    image = HostImage{};
  }
  gi_normal_ = HostImage{};
  quarter_history_ = {};
  gi_quarter_logged_[0] = gi_quarter_logged_[1] = gi_quarter_logged_[2] = 0;
  vehicle_table_ = HostImage{};
  car_sun_lookup_ = HostImage{};
  // The contact skip's block image and the statistics' image and readback: left out of this list they outlived the device, which
  // the Vulkan validation layer reported as five leaked objects (VUID-vkDestroyDevice-device-05137: an image, its two views, a
  // render pass and a framebuffer).
  contact_skip_ = HostImage{};
  contact_stat_ = HostImage{};
  stat_buffer_.reset();
  stat_busy_ = false;
  history_valid_ = false;
  history_gi_ = false;
  for (auto& pipeline : pipelines_) {
    pipeline.reset();
  }
  for (auto& shader : shaders_) {
    shader.reset();
  }
  vehicle_table_shader_.reset();
  layout_.reset();
  ready_ = false;
  gi_ready_ = false;
  gi_shaders_failed_ = false;
  normal_shaders_failed_ = false;
  normals_ = NormalPlan{};
  gbuffer_ = nullptr;
  device_ = nullptr;
  frames_ = nullptr;
  heap_ = nullptr;
  passes_ = nullptr;
  edram_ = nullptr;
  pass_timing_ = nullptr;
  resolve_ = nullptr;
}

std::vector<uint32_t> AmbientOcclusion::VariantsFor(const host_plan::AmbientNeeds& needs) const {
  std::vector<uint32_t> variants;
  // The depth chain's, the colour chain's and the normal image's passes are recorded by the shared screen products, which list and make their own pipelines (ScreenShared::ChainReady);
  // this table lists those of the old path (mcla_gpu_screen_extract false) only.
  const bool own_chain = !larecomp::settings::mcla_gpu_screen_extract.Get();
  if (needs.depth && own_chain) {
    variants.push_back(kVDepth);
    variants.push_back(kVDepthMs);
  }
  if (needs.mip && own_chain) {
    variants.push_back(kVMip);
  }
  if (needs.occlusion) {
    // The visibility pass with its counts compiled in, for both qualities (the setting is live: a switch of the level finds the other
    // made; ao_fast.h). The compilation that reads the counts is made on first use, where a count no variant has is asked for.
    variants.push_back(MainVariant(false));
    variants.push_back(MainVariant(true));
  }
  if (needs.denoise) {
    variants.push_back(kVDenoise);
  }
  if (needs.occlusion || needs.contact) {
    // (the contact shadows' history runs the same pass when no temporal upscaler averages their noise)
    variants.push_back(kVTemporal);
    variants.push_back(kVTemporalMs);
    variants.push_back(kVTemporalCheap);
    variants.push_back(kVTemporalCheapMs);
  }
  if (needs.apply) {
    // The apply pass for the play view's colour target (1x, 2x) and the pause/map view's (4x), so
    // that opening the pause menu with the effect on waits for no pipeline.
    variants.push_back(ApplyVariant(false, 1));
    variants.push_back(ApplyVariant(false, 2));
    variants.push_back(ApplyVariant(false, 4));
  }
  // The contact march only where its shader was made (the contact shadows are on).
  if (needs.contact && shaders_[kPassContact]) {
    variants.push_back(ContactDiagnosticRequested() && shaders_[kPassContactDiagnostic] ? kVContactDiagnostic : kVContact);
  }
  // The host's MSAA level changes while the game runs (msaa_level.h) and gives the main view's
  // colour target the new level's samples: the apply pass for 8 samples is listed whatever the
  // level is, so a switch to 8x finds it made instead of making it on the render thread in the
  // first frame at that level (the guest's own pipelines are made ahead for the new level by
  // Pipelines::PrebuildForLevel; this pass is not one of them). 2x and 4x are listed above (the
  // pause and map view's colour target has the game view's samples, or 1 without MSAA). A level
  // the device cannot do is not listed.
  if (needs.apply && edram_ && edram_->SupportedMsaaLevel(8) == 8) {
    variants.push_back(ApplyVariant(false, 8));
  }
  if ((needs.occlusion || needs.contact) && vehicle_table_shader_) {
    variants.push_back(kVVehicleTable);
  }
  // The bounce light's own passes (the colour chain, the visibility bitmask, its denoise, history and
  // a-trous filter, and the apply with the bounce), only where their shaders were made (EnsureGiShaders:
  // at the start where it is on then, or when it is switched on). The occlusion's plain passes above stay
  // needed with it: the pause menu's and the map's world, and a frame that cannot have the bounce light,
  // run the plain occlusion. The debug override's pictures (kVGiView) are never listed.
  if (needs.bounce && gi_ready_) {
    // The bitmask pass with its counts compiled in, for both qualities (the setting is live), with the acos that
    // mcla_gpu_ao_fast_math says (the other is made on first use after a switch of the cvar: a debug A/B).
    const bool fast_math = larecomp::settings::mcla_gpu_ao_fast_math.Get();
    for (const uint32_t variant : {uint32_t(fast_math ? kVMainGi3 : kVMainGi3Exact),
                                   uint32_t(fast_math ? kVMainGi2 : kVMainGi2Exact), uint32_t(kVColor), uint32_t(kVColorMs),
                                   uint32_t(kVColorMip), uint32_t(kVDenoiseGi), uint32_t(kVTemporalGi),
                                   uint32_t(kVTemporalGiMs), uint32_t(kVAtrous),
                                   GiApplyVariant(false, 1), GiApplyVariant(false, 2),
                                   GiApplyVariant(false, 4)}) {
      if (!own_chain && (variant == kVColor || variant == kVColorMs || variant == kVColorMip)) {
        continue;  // the colour chain's passes: the shared screen products' (ScreenShared::RecordColourPre)
      }
      variants.push_back(variant);
    }
    if (larecomp::settings::mcla_gpu_ssgi_quarter.Get()) {
      variants.push_back(kVDepth);
      variants.push_back(kVDepthMs);
      variants.push_back(kVMip);
      variants.push_back(fast_math ? kVMainGiQuarterHigh : kVMainGiQuarterHighExact);
    }
    if (edram_ && edram_->SupportedMsaaLevel(8) == 8) {
      variants.push_back(GiApplyVariant(false, 8));
    }
  }
  return variants;
}

uint32_t AmbientOcclusion::ChainKindsFor(const host_plan::AmbientNeeds& needs) const {
  // The conditions of VariantsFor's chain entries: the depth pass and the coarser level of the depth groups, the colour chain with the bounce light where its shaders were made (gi_ready_).
  return screen::extract::StartKinds(needs.depth, needs.mip, needs.bounce && gi_ready_);
}

void AmbientOcclusion::ListPrecache(const host_plan::Choice& occlusion,
                                    const host_plan::Choice& contact,
                                    const host_plan::Choice& bounce) {
  body_shadow_.ListPrecache(*device_, *passes_);
  HostPrecache& precache = passes_->precache();
  const gpu_class::GpuClass cls = gpu_class::Current();
  // What the settings in force at the start use: the occlusion's own groups, what the contact
  // shadows add (they share the depth, denoise and apply passes) and what the bounce light adds (its
  // own passes: it is off on every class for now, so a start lists none of them unless the player
  // switched it on). The census (a debug log) runs the depth passes with everything off. The contact
  // group is also prepared while its terms are off so a live row change does not leave the pass absent
  // during pipeline compilation; the group does no per-frame work until a row wants it.
  const bool census = larecomp::settings::mcla_gpu_ao_census.Get() != 0;
  // With the owner recording the chain (mcla_gpu_screen_extract, the default) VariantsFor leaves the chain's variants out; the owner's pipelines for the same groups are listed by Renderer
  // (ScreenShared::ListChainAtStart) from the kinds collected here, so they are in the boot precache as the AO's own were before.
  const bool owner_records_chain = larecomp::settings::mcla_gpu_screen_extract.Get();
  start_chain_kinds_ = 0;
  const auto list = [&](const host_plan::AmbientNeeds& needs) {
    uint32_t added = 0;
    if (owner_records_chain) {
      start_chain_kinds_ |= ChainKindsFor(needs);
    }
    for (const uint32_t variant : VariantsFor(needs)) {
      listed_[variant] = true;
      added += precache.Add(HostPrecache::Key(HostPrecache::kAmbientOcclusion, variant),
                            VariantName(variant), [this, variant] { return MakePipeline(variant); })
                   ? 1u
                   : 0u;
    }
    return added;
  };
  using host_plan::Level;
  const uint32_t for_occlusion = list(host_plan::Ambient(occlusion.level, Level::kOff, Level::kOff, census));
  const uint32_t for_contact = list(host_plan::Ambient(occlusion.level, contact.level, Level::kOff, census));
  const uint32_t for_bounce =
      list(host_plan::Ambient(occlusion.level, contact.level, bounce.level, census));
  uint32_t for_contact_warmup = 0;
  if (host_plan::ContactWarmupWanted(contact.level, shaders_[kPassContact] != nullptr)) {
    for_contact_warmup = list(host_plan::ContactWarmup(occlusion.level));
  }
  precache.Note(host_plan::Describe(host_plan::Pass::kOcclusion, occlusion, cls), for_occlusion);
  precache.Note(host_plan::Describe(host_plan::Pass::kContact, contact, cls), for_contact);
  if (contact.level == Level::kOff && shaders_[kPassContact]) {
    precache.Note("contact pass queued for live row changes", for_contact_warmup);
  }
  precache.Note(host_plan::Describe(host_plan::Pass::kBounce, bounce, cls), for_bounce);
}

std::unique_ptr<plume::RenderPipeline> AmbientOcclusion::MakePipeline(uint32_t variant) {
  const std::string name = VariantName(variant);
  const plume::RenderBlendDesc copy = plume::RenderBlendDesc::Copy();
  const auto make = [&](Pass pass, plume::RenderFormat format, const plume::RenderBlendDesc& blend,
                        uint32_t samples) -> std::unique_ptr<plume::RenderPipeline> {
    if (!shaders_[pass]) {
      return nullptr;  // the contact march's, while the contact shadows were never on (Pipeline asks first)
    }
    return passes_->CreatePipeline(*layout_, *shaders_[pass], format, blend, samples, name.c_str());
  };
  switch (variant) {
    case kVDepth: return make(kPassDepth, plume::RenderFormat::R32_FLOAT, copy, 1);
    case kVDepthMs: return make(kPassDepthMs, plume::RenderFormat::R32_FLOAT, copy, 1);
    case kVMip: return make(kPassMip, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVMain: return make(kPassMain, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVDenoise: return make(kPassDenoise, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVTemporal: return make(kPassTemporal, plume::RenderFormat::R16G16_FLOAT, copy, 1);
    case kVTemporalMs: return make(kPassTemporalMs, plume::RenderFormat::R16G16_FLOAT, copy, 1);
    case kVTemporalCheap: return make(kPassTemporal, plume::RenderFormat::R16G16B16A16_FLOAT, copy, 1);
    case kVTemporalCheapMs: return make(kPassTemporalMs, plume::RenderFormat::R16G16B16A16_FLOAT, copy, 1);
    case kVContact: return make(kPassContact, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVContactDiagnostic: return make(kPassContactDiagnostic, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVMain3: return make(kPassMain3, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVMain2: return make(kPassMain2, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVMainGi: return make(kPassMainGi, kGiFormat, copy, 1);
    case kVMainGi3: return make(kPassMainGi3, kGiFormat, copy, 1);
    case kVMainGi2: return make(kPassMainGi2, kGiFormat, copy, 1);
    case kVMainGi3Exact: return make(kPassMainGi3Exact, kGiFormat, copy, 1);
    case kVMainGi2Exact: return make(kPassMainGi2Exact, kGiFormat, copy, 1);
    case kVMask3: return make(kPassMask3, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVMask2: return make(kPassMask2, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVMask3Exact: return make(kPassMask3Exact, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVMask2Exact: return make(kPassMask2Exact, plume::RenderFormat::R16_FLOAT, copy, 1);
    case kVColor: return make(kPassColor, kGiFormat, copy, 1);
    case kVColorMs: return make(kPassColorMs, kGiFormat, copy, 1);
    case kVColorMip: return make(kPassColorMip, kGiFormat, copy, 1);
    case kVDenoiseGi: return make(kPassDenoiseGi, kGiFormat, copy, 1);
    case kVTemporalGi: return make(kPassTemporalGi, kGiFormat, copy, 1);
    case kVTemporalGiMs: return make(kPassTemporalGiMs, kGiFormat, copy, 1);
    case kVAtrous: return make(kPassAtrous, kGiFormat, copy, 1);
    case kVMainGiQuarterHigh: return make(kPassMainGiQuarterHigh, kGiFormat, copy, 1);
    case kVMainGiQuarterHighExact: return make(kPassMainGiQuarterHighExact, kGiFormat, copy, 1);
    case kVNormal: return make(kPassNormal, plume::RenderFormat::R16G16_UNORM, copy, 1);
    case kVNormalMs: return make(kPassNormalMs, plume::RenderFormat::R16G16_UNORM, copy, 1);
    case kVVehicleTable:
      // The host pass layout (the row's 48 bytes of push constants), as the temporal system's own table.
      return vehicle_table_shader_ ? passes_->CreatePipeline(*vehicle_table_shader_,
                                                             kVehicleTableFormat, name.c_str())
                                   : nullptr;
    default: break;
  }
  if (variant >= kVGiView && variant < kVGiView + 4) {
    // The test's debug picture: into the scene colour with the target's sample count, the rgb replaced
    // (the pass writes one colour for every sample of a pixel).
    plume::RenderBlendDesc view = copy;
    view.renderTargetWriteMask = kWriteRgb;
    return make(kPassColorView, plume::RenderFormat::R16G16B16A16_FLOAT, view,
                1u << (variant - kVGiView));
  }
  // The apply pass: into the scene colour (float16 RGBA) with the target's sample count. The
  // multiply is dst.rgb * src.rgb (the shader writes the factor); a debug view replaces the rgb.
  // Alpha is never written. The bounce light's apply (G7c) is the same pipeline with its own shader:
  // the factor is then one a colour channel, and may be above 1 (the target is a float one).
  const bool gi_apply = variant >= kVApplyGiBase;
  const uint32_t index = variant - (gi_apply ? kVApplyGiBase : kVApplyBase);
  const bool debug = (index & 4) != 0;
  const uint32_t samples = 1u << (index & 3);
  plume::RenderBlendDesc blend = copy;
  if (!debug) {
    blend.blendEnabled = true;
    blend.srcBlend = plume::RenderBlend::ZERO;
    blend.dstBlend = plume::RenderBlend::SRC_COLOR;
    blend.blendOp = plume::RenderBlendOperation::ADD;
    blend.srcBlendAlpha = plume::RenderBlend::ZERO;
    blend.dstBlendAlpha = plume::RenderBlend::ONE;
    blend.blendOpAlpha = plume::RenderBlendOperation::ADD;
  }
  blend.renderTargetWriteMask = kWriteRgb;
  if (gi_apply) {
    return make(samples > 1 ? kPassApplyGiMs : kPassApplyGi,
                plume::RenderFormat::R16G16B16A16_FLOAT, blend, samples);
  }
  return make(samples > 1 ? kPassApplyMs : kPassApply,
              plume::RenderFormat::R16G16B16A16_FLOAT, blend, samples);
}

bool AmbientOcclusion::EnsureContactShader() {
  if (shaders_[kPassContact]) {
    return true;
  }
  if (contact_shader_failed_ || !passes_) {
    return false;
  }
  // Startup normally prepares this shader and its pipeline group even while contact terms are off.
  // Retry shader creation here only if that optional startup step failed; HoldUntilBuilt then waits for
  // its pipeline before drawing.
  const HostShaderBlob blob = AmbientOcclusionPixelShader(kPassContact);
  shaders_[kPassContact] = passes_->CreateShader(blob.data, blob.size, blob.name);
  if (!shaders_[kPassContact]) {
    contact_shader_failed_ = true;
    REXLOG_ERROR("[gpu] ao: the contact shadows' shader could not be made: no contact shadows this session");
    return false;
  }
  REXLOG_INFO("[gpu] ao: contact shader created after startup preparation failed; its pipeline is being built");
  return true;
}

bool AmbientOcclusion::EnsureContactDiagnosticShader() {
  if (shaders_[kPassContactDiagnostic]) return true;
  if (contact_diagnostic_shader_failed_ || !passes_) return false;
  const HostShaderBlob blob = AmbientOcclusionPixelShader(kPassContactDiagnostic);
  shaders_[kPassContactDiagnostic] = passes_->CreateShader(blob.data, blob.size, blob.name);
  if (!shaders_[kPassContactDiagnostic]) {
    contact_diagnostic_shader_failed_ = true;
    REXLOG_WARN("[gpu] ao: the contact diagnostic shader could not be made; using the ordinary contact shader");
    return false;
  }
  return true;
}

bool AmbientOcclusion::VariantsReady(const std::vector<uint32_t>& variants) const {
  for (const uint32_t variant : variants) {
    if (pipelines_[variant] || pipeline_failed_[variant]) {
      continue;  // taken by Pipeline, or given up on (it logged why)
    }
    if (!passes_->precache().Ready(HostPrecache::Key(HostPrecache::kAmbientOcclusion, variant))) {
      return false;
    }
  }
  return true;
}

void AmbientOcclusion::HoldUntilBuilt(Mode* occlusion, Mode* contact, Mode* bounce) {
  const bool want_occlusion = *occlusion != Mode::kOff;
  bool want_contact = *contact != Mode::kOff;
  // The bounce light reads the occlusion's images: it is not asked for while the occlusion is off.
  bool want_bounce = want_occlusion && *bounce != Mode::kOff;
  if ((!want_occlusion || occlusion_built_) && (!want_contact || contact_built_) &&
      (!want_bounce || bounce_built_)) {
    return;  // nothing is on, or everything that is on has its pipelines
  }
  if (want_contact && !EnsureContactShader()) {
    *contact = Mode::kOff;  // EnsureContactShader said why
    want_contact = false;
  }
  if (want_contact && ContactDiagnosticRequested()) {
    (void)EnsureContactDiagnosticShader();
  }
  if (want_bounce && !EnsureGiShaders()) {
    *bounce = Mode::kOff;  // EnsureGiShaders said why
    want_bounce = false;
  }
  if (!want_occlusion && !want_contact) {
    return;
  }
  using host_plan::Level;
  const Level occlusion_level = want_occlusion ? ToLevel(*occlusion) : Level::kOff;
  const Level contact_level = want_contact ? ToLevel(*contact) : Level::kOff;
  const Level bounce_level = want_bounce ? ToLevel(*bounce) : Level::kOff;
  const bool census = census_every_ != 0;
  // What the start did not list: made on a worker of their own, in the order VariantsFor gives.
  std::vector<HostPrecache::Item> fresh;
  for (const uint32_t variant :
       VariantsFor(host_plan::Ambient(occlusion_level, contact_level, bounce_level, census))) {
    if (!listed_[variant] && !pipelines_[variant]) {  // (a debug view's pipeline may be made already)
      listed_[variant] = true;
      fresh.push_back({HostPrecache::Key(HostPrecache::kAmbientOcclusion, variant),
                       VariantName(variant), [this, variant] { return MakePipeline(variant); }});
    }
  }
  if (!fresh.empty()) {
    // Named by what is still being made: an effect whose pipelines are done is not "switched on" again.
    std::string what;
    const auto name = [&what](bool pending, const char* effect) {
      if (pending) {
        what += what.empty() ? "" : ", ";
        what += effect;
      }
    };
    name(want_occlusion && !occlusion_built_, "ambient occlusion");
    name(want_contact && !contact_built_, "contact shadows");
    name(want_bounce && !bounce_built_, "bounce light");
    if (what.empty()) {
      what = "a graphics effect";  // a pass an earlier switch did not list (the census's, say)
    }
    const uint32_t count = passes_->precache().AddLive(what, std::move(fresh));
    REXLOG_INFO("[gpu] ao: {} switched on after the start: {} pipelines are made in the background "
                "first, and it is drawn from the frame they are done",
                what, count);
  }
  // Not drawn until every pipeline of the effect is made: a frame never waits for a compile.
  if (want_occlusion) {
    occlusion_built_ = VariantsReady(
        VariantsFor(host_plan::Ambient(occlusion_level, Level::kOff, Level::kOff, false)));
    if (!occlusion_built_) {
      *occlusion = Mode::kOff;
    }
  }
  if (want_contact) {
    contact_built_ = VariantsReady(
        VariantsFor(host_plan::Ambient(Level::kOff, contact_level, Level::kOff, false)));
    if (!contact_built_) {
      *contact = Mode::kOff;
    }
  }
  if (want_bounce) {
    // The bounce light's own passes (the occlusion's are the occlusion's own check above: it is drawn only
    // where the occlusion is).
    host_plan::AmbientNeeds own;
    own.bounce = true;
    bounce_built_ = VariantsReady(VariantsFor(own));
    if (!bounce_built_ || !occlusion_built_) {
      *bounce = Mode::kOff;
    }
  }
}

plume::RenderPipeline* AmbientOcclusion::MainPipeline(bool fewer) {
  return ao_fast::VisibilityPipeline(fewer, larecomp::settings::mcla_gpu_ao_bitmask.Get(),
      [this](bool bitmask, bool fewer_counts) {
        const uint32_t variant = bitmask ? MainVariant(fewer_counts) : (fewer_counts ? kVMain2 : kVMain3);
        return Pipeline(variant);
      });
}

plume::RenderPipeline* AmbientOcclusion::MainGiPipeline(const GiPlan& gi) {
  const bool fast = larecomp::settings::mcla_gpu_ao_fast_math.Get();
  const uint32_t far_steps = gi.FarStepsSent();
  const uint32_t variant = gi.quarter && gi.fewer
      ? (far_steps == 1u ? (fast ? kVMainGiQuarterHigh : kVMainGiQuarterHighExact) : kVMainGi)
      : MainGiVariant(gi.fewer, far_steps, fast);
  plume::RenderPipeline* pipeline = Pipeline(variant);
  // The compilation that reads the counts, if the one for them could not be made (it said why): the push block carries them.
  return pipeline ? pipeline : Pipeline(kVMainGi);
}

plume::RenderPipeline* AmbientOcclusion::Pipeline(uint32_t variant) {
  if (pipelines_[variant]) {
    return pipelines_[variant].get();
  }
  if (pipeline_failed_[variant]) {
    return nullptr;
  }
  if (variant == kVContact && !EnsureContactShader()) {
    pipeline_failed_[variant] = true;  // EnsureContactShader said why
    return nullptr;
  }
  if (variant == kVContactDiagnostic && (!EnsureContactShader() || !EnsureContactDiagnosticShader())) {
    pipeline_failed_[variant] = true;
    return nullptr;
  }
  // Made ahead when listed; a variant nobody listed (a debug view, a 4x target) is made here.
  pipelines_[variant] = passes_->precache().Acquire(
      HostPrecache::Key(HostPrecache::kAmbientOcclusion, variant), VariantName(variant),
      [&] { return MakePipeline(variant); });
  if (!pipelines_[variant]) {
    pipeline_failed_[variant] = true;
    REXLOG_ERROR("[gpu] ao: the pipeline '{}' could not be made: no {} this session in that "
                 "configuration",
                 VariantName(variant),
                 (variant == kVNormal || variant == kVNormalMs) ? "G-buffer normal image (the passes take the depth's)"
                 : variant >= kVMainGi && variant < kVNormal    ? "bounce light"
                                                                : "ambient occlusion");
  }
  return pipelines_[variant].get();
}

void AmbientOcclusion::SetTrafficFrame(const traffic_shadow::FrameSelection& selection) {
  traffic_frame_ = selection;
  const int every = larecomp::settings::mcla_gpu_traffic_shadows_log.Get();
  if (every > 0 && selection.frame % uint64_t(every) == 0) {
    REXLOG_INFO("[traffic-shadows] contact frame {} mode {} cutoff {:.2f} m", selection.frame,
                traffic_shadow::ModeName(selection.mode), selection.cutoff);
  }
}

void AmbientOcclusion::BeginFrame(gbuffer::PauseFxView pause_fx) {
  constexpr uint32_t terms = (vis::Bit(vis::kDepth) << 1) - vis::Bit(vis::kShadowMask);
  capture_copy_mask_ = vis::CurrentFrameStamp(terms).mask;
  capture_terms_valid_ = 0;
  capture_terms_read_ = 0;
  capture_contact_stage_ = vis::Stage::kUnspecified;
  capture_mask_sampling_ = capture_contact_sampling_ = vis::Sampling::kUnspecified;
  capture_mask_channel_ = 0;
  capture_mask_current_ = false;
  capture_depth_grid_ = vis::DepthGrid::kUnspecified;
  capture_depth_phase_ = 0;
  capture_depth_render_width_ = capture_depth_render_height_ = 0;
  capture_mask_read_ = false;
  if (passes_) {
    const uint32_t requested = mc::cinematic::CaptureVisualMask();
    for (uint32_t i = 0; i < capture_terms_.size(); ++i) {
      HostImage& image = capture_terms_[i];
      if (image.texture && !(requested & (vis::Bit(vis::kShadowMask) << i))) passes_->ReleaseImage(image);
    }
  }
  body_shadow_.BeginFrame(rt_ao_ && rt_ao_->available());
  shadow_fit_wanted_ = cascade_fit::depth_wanted.load(std::memory_order_acquire);
  if (gbuffer::PauseFxCameraChanged(previous_pause_, pause_fx_, pause_fx)) {
    // AO and screen-space bounce share a history. Contact shadows can also
    // keep their own. Start both over when the pause camera changes mode.
    have_previous_ = false;
    have_last_step_ = false;
    last_motion_valid_ = false;
    vs_pose_trusted_ = false;
    history_valid_ = false;
    contact_hist_.valid = false;
    if (rtao_) {
      rtao_->shared_history_valid_ = false;
      rtao_->previous_ours_ = false;
    }
  }
  pause_fx_ = pause_fx;
  census_every_ = uint32_t(std::max(0, larecomp::settings::mcla_gpu_ao_census.Get()));
  const std::string ao_text = AoSetting().Get();
  const auto ao_decision = rtao_setting::DecideFor(ao_text);
  Mode mode = ReadMode(ao_decision);
  if (!ready_ && mode != Mode::kOff) {
    mode = Mode::kOff;  // the passes could not be made (Initialize said so)
  }
  const auto rt_gate = mode != Mode::kOff && ao_decision.chosen == rtao_setting::Choice::kRt
                           ? std::optional(ao_decision.gate) : std::nullopt;
  if (uint32_t(mode) != last_mode_logged_ || rt_gate != last_rtao_gate_logged_) {
    last_mode_logged_ = uint32_t(mode);
    last_rtao_gate_logged_ = rt_gate;
    const std::string setting = Lower(ao_text);
    std::string suffix = setting == "auto" ? " (auto on this GPU)" : "";
    if (rt_gate && !ao_decision.rt) {
      suffix = " (rt: " + std::string(rtao_setting::GateReason(*rt_gate)) + ")";
    }
    REXLOG_INFO("[gpu] ao: ambient occlusion {}{} (mcla_gpu_ao {}, live)",
                rt_gate && ao_decision.rt ? "ray traced" : ModeName(mode), suffix, setting);
  }
  const auto contact_terms = ContactDecision(&traffic_frame_);
  Mode contact = Mode(uint8_t(contact_terms.level));
  if (!ready_ || !resolve_) {
    contact = Mode::kOff;  // the passes could not be made (Initialize said so)
  }
  if (uint32_t(contact) != last_contact_logged_) {
    last_contact_logged_ = uint32_t(contact);
    REXLOG_INFO("[gpu] contact terms {} (map, traced sun and under-vehicle terms)", ModeName(contact));
  }
  // The bounce light: the setting (its auto value resolved for this GPU) or the debug override
  // mcla_gpu_ssgi_test. It needs the occlusion's own images and passes (PlanGi says so again per frame).
  Mode gi_mode = ReadSsgiMode();
  const bool test = larecomp::settings::mcla_gpu_ssgi_test.Get();
  if (passes_ && larecomp::settings::mcla_gpu_vram_savings.Get()) {
    if ((history_[0].texture || history_[1].texture) && ao_decision.chosen == rtao_setting::Choice::kOff) {
      for (HostImage& image : history_) passes_->ReleaseImage(image);
      history_valid_ = false;
    }
    const bool gi_held = gi_.texture || gi_dn_.texture || gi_hist_[0].texture || gi_hist_[1].texture ||
                         gi_weight_.texture;
    if (gi_held && (ao_decision.chosen == rtao_setting::Choice::kOff || (gi_mode == Mode::kOff && !test))) {
      ReleaseGiImages();
    }
    if (contact == Mode::kOff && (contact_hist_.image[0].texture || contact_hist_.image[1].texture)) {
      for (HostImage& image : contact_hist_.image) passes_->ReleaseImage(image);
      contact_hist_.valid = false;
      contact_hist_.cut = false;
    }
  }
  if (!ready_) {
    gi_mode = Mode::kOff;  // the passes could not be made (Initialize said so)
  }
  if (uint32_t(gi_mode) != last_gi_logged_) {
    last_gi_logged_ = uint32_t(gi_mode);
    const std::string setting = Lower(SsgiSetting().Get());
    REXLOG_INFO("[gpu] ssgi: bounce light {}{} (mcla_gpu_ssgi {}, live; it needs mcla_gpu_ao on)",
                ModeName(gi_mode), setting == "auto" ? " (auto on this GPU)" : "", setting);
  }
  // mcla_gpu_screen_extract flipped since the start (a debug A/B, live). The start listed the chain pipelines of the side it ran (the owner's, or the AO's own); VariantsFor now names the other
  // side's, which nobody listed, and Pipeline() would make them on the render thread at the first frame of the flip. Asking HoldUntilBuilt again lists them on a worker and holds the effects that need them
  // off until they are made, as for any switch on (the owner's side is the owner's: ChainReady, below).
  const bool chain_side = larecomp::settings::mcla_gpu_screen_extract.Get();
  if (chain_side != chain_side_) {
    chain_side_ = chain_side;
    occlusion_built_ = false;
    contact_built_ = false;
    bounce_built_ = false;
    REXLOG_INFO("[gpu] ao: mcla_gpu_screen_extract is now {}: the depth chain's pipelines of the {} recording that the start did not list are made in the background first (the effects that need them wait, "
                "none is made on the render thread)",
                chain_side ? "true" : "false", chain_side ? "owner's" : "old path's own");
  }
  // The pipelines of what is on are made (listed at the start, or in the background since the switch);
  // until then that effect is drawn as off.
  HoldUntilBuilt(&mode, &contact, &gi_mode);
  if (ready_ && Extracting()) {
    // The depth chain's pipelines are the shared screen products' (their own list with the host precache, made in the background the first frame they are wanted): the effects that need the
    // chain are held off until they are made, as for the pipelines above (a frame never waits for a compile). The colour chain's are checked below, for the bounce light alone.
    const host_plan::AmbientNeeds needs = host_plan::Ambient(ToLevel(mode), ToLevel(contact), host_plan::Level::kOff, census_every_ != 0);
    const uint32_t kinds = (needs.depth ? screen::extract::Bit(screen::extract::Kind::kDepth) | screen::extract::Bit(screen::extract::Kind::kDepthMs) : 0u) |
                           (needs.mip ? screen::extract::Bit(screen::extract::Kind::kMip) : 0u);
    if (kinds != 0 && !screen_->ChainReady(kinds)) {
      mode = Mode::kOff;
      contact = Mode::kOff;
      gi_mode = Mode::kOff;
    }
  }
  mode_ = mode;
  contact_mode_ = contact;
  cabin_shadow_mode_ = cabin_shadow::CabinMode(larecomp::settings::mcla_gpu_cabin_sun_shadow.Get());
  // CarFrame begins immediately after AO in this frame; only its confirmed
  // player draws can mark the depth image for the traffic term.
  contact_pass::RequestPlayerIdentityIfNeeded(car_frame_, ContactDecision(&traffic_frame_));
  if (car_frame_ && contact_mode_ != Mode::kOff && cabin_shadow_mode_ != 0u && ContactCabinView()) {
    car_frame_->Request();  // Collect this frame, including on GPUs with both car shadow producers off.
  }
  gi_mode_ = gi_mode;
  bool bounce_wanted = test || gi_mode_ != Mode::kOff;
  if (bounce_wanted && mode_ != Mode::kOff && Extracting() &&
      !screen_->ChainReady(screen::extract::Bit(screen::extract::Kind::kColour) | screen::extract::Bit(screen::extract::Kind::kColourMs) | screen::extract::Bit(screen::extract::Kind::kColourMip))) {
    bounce_wanted = false;  // the colour chain's pipelines are the shared screen products': held off until they are made
  }
  gi_active_ = bounce_wanted && mode_ != Mode::kOff && EnsureGiShaders();
  ssgi_cabin_samples_ = larecomp::settings::mcla_gpu_ssgi_cabin_samples.Get();
  if (gi_active_ && ssgi_cabin_samples_ && car_frame_ && interior_camera::IsCockpit(CurrentRenderedCameraRig())) {
    car_frame_->Request();
  }
  if (rt_ao_) {
    // The ray traced occlusion and sun term around the player's car (car_rt_ao.h): wanted where the occlusion or the contact shadows are on; the
    // frame's own gates (the sun, rain, the bounce light) come with the passes.
    // (The contact shadows' gate is the last frame's judgment: a night's frame with the occlusion off builds nothing for a term that cannot run.)
    const auto inputs = car_rt_ao::FrameInputs(gpu_class::CurrentRtTier() != gpu_class::RtTier::kNone, mode_ != Mode::kOff,
                                               contact_mode_ != Mode::kOff && contact_state_ != ContactState::kGated);
    rt_ao_->BeginFrame(inputs.occlusion, inputs.contact);
  }
  if (rtao_) {
    const auto d = rtao_setting::DecideFor(AoSetting().Get());
    rtao_->BeginFrame(d, gbuffer::SupportsCityEffects(have_previous_ && previous_pause_, pause_fx_));
  }
  if (city_shadow_) {
    // === CITY RAY TRACING (city_rt_shadow.h): the city's ray traced sun shadows are read by the contact march, so they are wanted where it runs (the same last-frame gate as above).
    city_shadow_->BeginFrame(contact_mode_ != Mode::kOff && contact_state_ != ContactState::kGated);
  }
  if (gbuffer_) {
    // The G-buffer's normal plane (ao_gbuffer.h): asked for while one of the effects that read it is on, so that the sidecar is made, and its writes paid for, only where they
    // run. Contact lighting needs shading normals even without AO. Wants take effect at the next frame boundary.
    const bool normals_setting = larecomp::settings::mcla_gpu_ao_gbuffer_normals.Get();
    const bool contact = contact_mode_ != Mode::kOff;
    uint32_t surface_planes = ao_gbuffer::PlanesWanted(ao_gbuffer::WantNormals(normals_setting, contact), mode_ != Mode::kOff || contact);
    // The body pass uses the road class independently of reflections and screen AO.
    if (body_shadow_.active()) surface_planes |= gbuffer::PlaneBit(gbuffer::kPlaneMaterial);
    surface_planes |= ao_gbuffer::CharacterMarkPlanes(contact, larecomp::settings::mcla_gpu_car_shadow_map.Get() != "off", rt_ao_ && rt_ao_->wanted());
    gbuffer_->Want(gbuffer::Consumer::kAmbientOcclusion, surface_planes);
    uint32_t bounce_planes = ao_gbuffer::BouncePlanesWanted(normals_setting, gi_active_);
    if (gi_active_ && pbr_screen::Enabled()) bounce_planes |= gbuffer::PlaneBit(gbuffer::kPlaneMaterial);
    gbuffer_->Want(gbuffer::Consumer::kBounceLight, bounce_planes);
    gbuffer_->WantPauseNormals(mode_ != Mode::kOff || contact_mode_ != Mode::kOff);
  }
  screen_wants_ = false;
  if (screen_) {
    // The shared screen products (screen_shared.h): what this family reads, declared for the owner's census line (it makes none of them in this step: the depth chain, the normal image and
    // the colour chain are still this class's, handed over at the end of Run). The debug-only G-buffer normals are asked for as the G-buffer is.
    const uint32_t normal = larecomp::settings::mcla_gpu_ao_gbuffer_normals.Get() ? screen::ProductBit(screen::kNormal) : 0u;
    const uint32_t depth = screen::ProductBit(screen::kLinDepth);
    screen_->Want(screen::Consumer::kAmbientOcclusion, mode_ != Mode::kOff ? depth | normal : 0u);
    screen_->Want(screen::Consumer::kContactShadows, contact_mode_ != Mode::kOff ? depth | screen::ProductBit(screen::kNormal) : 0u);
    screen_->Want(screen::Consumer::kBounceLight, gi_active_ ? depth | normal | screen::ProductBit(screen::kColourPre) : 0u);
    // A consumer outside the family (SSR, a debug view of the Hi-Z) wants the depth chain: this trigger runs the depth pass alone for it when the occlusion and the contact shadows are off
    // (OnResolve). Only once the depth pass's pipelines are made (a frame never waits for a compile).
    screen_wants_ = ready_ && screen_->NeedsDepthChain() && EnsureScreenDepthPipelines();
  }
  const bool gi_test = test && gi_active_;
  if (gi_test != gi_test_) {
    gi_test_ = gi_test;
    REXLOG_INFO("[gpu] ssgi: the bounce light test is {} (mcla_gpu_ssgi_test, live; it needs "
                "mcla_gpu_ao on)",
                gi_test ? "on" : "off");
  }
}

bool AmbientOcclusion::EnsureScreenDepthPipelines() {
  if (Extracting()) {
    // The shared screen-space system builds both the single-sample and multisample depth pipelines.
    return screen_->ChainReady(screen::extract::Bit(screen::extract::Kind::kDepth) | screen::extract::Bit(screen::extract::Kind::kDepthMs));
  }
  // The depth pass (plain and multisampled) is all a frame for the shared screen products records. At the start it was listed only where the occlusion, the contact shadows or the
  // census use it; the first frame that needs it without them lists it and makes it on a worker thread of its own (HoldUntilBuilt's way).
  const std::vector<uint32_t> variants = {kVDepth, kVDepthMs};
  std::vector<HostPrecache::Item> fresh;
  for (const uint32_t variant : variants) {
    if (!listed_[variant] && !pipelines_[variant]) {
      listed_[variant] = true;
      fresh.push_back({HostPrecache::Key(HostPrecache::kAmbientOcclusion, variant), VariantName(variant), [this, variant] { return MakePipeline(variant); }});
    }
  }
  if (!fresh.empty()) {
    const uint32_t count = passes_->precache().AddLive("shared screen products", std::move(fresh));
    REXLOG_INFO("[gpu] ao: the shared screen products want the depth chain with the occlusion off: {} depth pipelines are made in the background first, and the frames run from the frame they are done", count);
  }
  return VariantsReady(variants);
}

uint64_t AmbientOcclusion::HeldBytes() const {
  uint64_t bytes = 0;
  const auto add = [&bytes](const HostImage& image) {
    if (image.texture && !image.alias_bytes) {
      bytes += TextureBytes(image.width, image.height, 1, image.format);
    }
  };
  add(raw_);
  add(denoised_);
  add(contact_raw_);
  add(contact_dn_);
  add(contact_depth_);
  add(contact_normal_);
  for (const HostImage& image : contact_hist_.image) {
    add(image);
  }
  add(contact_skip_);
  add(contact_stat_);
  for (const HostImage& image : history_) {
    add(image);
  }
  add(weight_);
  add(gi_);
  add(gi_dn_);
  for (const HostImage& image : gi_hist_) {
    add(image);
  }
  add(gi_weight_);
  for (const HostImage& image : gi_depth_) {
    add(image);
  }
  for (const HostImage& image : gi_depth_mip_) {
    add(image);
  }
  add(gi_normal_);
  add(vehicle_table_);
  add(car_sun_lookup_);
  bytes += std::max({gi_.alias_bytes, raw_.alias_bytes, contact_raw_.alias_bytes});
  if (rt_ao_) {
    bytes += rt_ao_->HeldBytes();
  }
  if (city_shadow_) {
    bytes += city_shadow_->HeldBytes();
  }
  return bytes + RtAoHeldBytes();
}

void AmbientOcclusion::ReleaseImages() {
  if (!passes_) {
    return;
  }
  if (screen_) {
    screen_->ReleaseDepth();  // the depth chain and the full size depth: the owner's images
  }
  ReleaseNormalImages();
  passes_->ReleaseImage(raw_);
  passes_->ReleaseImage(denoised_);
  passes_->ReleaseImage(contact_raw_);
  passes_->ReleaseImage(contact_dn_);
  passes_->ReleaseImage(contact_depth_);
  passes_->ReleaseImage(contact_normal_);
  for (HostImage& image : contact_hist_.image) {
    passes_->ReleaseImage(image);
  }
  contact_hist_.valid = false;
  contact_hist_.cut = false;
  passes_->ReleaseImage(contact_skip_);
  passes_->ReleaseImage(contact_stat_);
  for (HostImage& image : history_) {
    passes_->ReleaseImage(image);
  }
  passes_->ReleaseImage(weight_);
  ReleaseGiImages();
  passes_->ReleaseImage(vehicle_table_);
  passes_->ReleaseImage(car_sun_lookup_);
  history_valid_ = false;
  history_cut_ = false;
  ++generation_;
}

// ---------------------------------------------------------------------------
// what the draws tell
// ---------------------------------------------------------------------------

void AmbientOcclusion::OnMainDraw(const MainDraw& draw, const ConstantBanks::Banks& banks) {
  frame_had_main_view_ = true;
  if (temporal::IsPauseView(draw.match.samples)) {
    ++view4x_draws_;  // the pause menu's, the race pause's and the map's world
    pause_view_ = true;
  } else {
    play_view_ = true;
  }
  if (anchor_seen_ || composite_seen_) {
    ++draws_at_anchor_;
    return;
  }
  // The vehicle IDs the main view's draws write before the anchor (the anchor's constants hold the
  // motion of those only).
  stencil_ids_ |= draw.stencil_ids;
  if (qualifying_resolves_ != 0) {
    ++draws_after_;
    if (draw.match.depth && draw.writes_depth) {
      ++depth_writes_after_;
    }
    return;
  }
  ++draws_before_;
  if (!draw.match.color) {
    return;
  }
  ++color_draws_before_;
  // The registers the banks of this draw hold (a draw whose shaders do not use them leaves what an
  // earlier one set: the value most colour draws carry is the frame's).
  LightRaw light;
  const uint8_t* ps = banks.ps.data();
  const uint8_t* vs = banks.vs.data();
  // A car's draws have no say in the frame's light and wetness (ao_light_rules.h).
  const float c16[3] = {BankFloat(vs, kVsSunDirection, 0), BankFloat(vs, kVsSunDirection, 1), BankFloat(vs, kVsSunDirection, 2)};
  // The wetness, for the contact shadows' gate and the ray tracing world frame's: counted in bins of 0.1 (PickWet).
  if (contact_mode_ != Mode::kOff || world_light_wanted_) {
    const float wet = BankFloat(vs, kVsReflectionParams, 0);
    if (std::isfinite(wet) && wet >= 0.0f && wet <= 4.0f) {
      ++wet_bins_[uint32_t(wet * 10.0f + 0.5f)];
      ++wet_draws_;
      if (ao_light::WorldsDraw(draw.stencil_ids, c16)) {
        ++wet_world_bins_[uint32_t(wet * 10.0f + 0.5f)];
        ++wet_world_draws_;
      }
    }
  }
  for (uint32_t i = 0; i < 3; ++i) {
    light.dwords[i] = LoadBe32(ps + kPsAmbient * 16 + i * 4);
    light.dwords[3 + i] = LoadBe32(ps + kPsSunColor * 16 + i * 4);
    light.dwords[6 + i] = LoadBe32(vs + kVsSunDirection * 16 + i * 4);
  }
  for (uint32_t r = 0; r < 4; ++r) {
    for (uint32_t c = 0; c < 4; ++c) {
      vs_view_inverse_[r * 4 + c] = BankFloat(vs, 12 + r, c);
    }
  }
  ++vs_view_inverse_draws_;
  vs_view_samples_ = draw.match.samples;
  if (draw.match.depth && draw.writes_depth &&
      trigger_cameras_.NeedsObservation(frame_, draw.match.samples, vs_view_inverse_)) {
    float bank[64] = {};
    for (uint32_t reg : {0u, 8u}) {
      for (uint32_t i = reg * 4; i < reg * 4 + 16; ++i) {
        bank[i] = BankFloat(vs, i / 4, i % 4);
      }
    }
    std::copy_n(vs_view_inverse_, 16, bank + 48);
    trigger_cameras_.Observe(frame_, draw.match.samples, bank);
  }
  if (light_votes_.all.draws == 0) {
    first_light_ = light;
  }
  last_light_ = light;
  light_votes_.Note(light, draw.stencil_ids, c16);
}

bool AmbientOcclusion::SunDirection(double to_sun[3]) const {
  LightRaw light;
  uint32_t with_it = 0;
  if (!PickLight(&light, &with_it)) {
    return false;
  }
  float ambient[3], sun[3], dir[3];
  DecodeLight(light, ambient, sun, dir);
  const double length = std::sqrt(double(dir[0]) * dir[0] + double(dir[1]) * dir[1] + double(dir[2]) * dir[2]);
  if (!std::isfinite(length) || length < 0.5) {
    return false;
  }
  for (int i = 0; i < 3; ++i) {
    to_sun[i] = -double(dir[i]) / length;  // c16 is the direction the light travels
  }
  return true;
}

bool AmbientOcclusion::GarageLit() {
  return view_context::UseStampedMenu() ? view_context::Current().garage : menu_world::GarageLighting();
}

uint64_t AmbientOcclusion::LightScene() const { return ao_light::SceneOf(world_clock::HourJumps(), pause_view_); }

bool AmbientOcclusion::PickLight(LightRaw* out, uint32_t* draws_with_it) const {
  return ao_light::Pick(light_votes_, light_held_, LightScene(), GarageLit(), out, draws_with_it);
}

void AmbientOcclusion::OnDepthClear(const EdramKey& key, float z) {
  if (temporal::MainDepthSamples(key) == 0) {
    return;
  }
  ++depth_clears_;
  depth_clear_z_ = z;
}

void AmbientOcclusion::OnAnchor(const ConstantBanks::Banks& banks, bool requested_cut) {
  anchor_seen_ = true;
  have_camera_ = false;
  vehicle_motion_.valid = 0;  // read again below, once this frame gives a camera
  vs_compare_valid_ = false;
  // The play view's camera and the pause/map world's (4x samples) are kept apart: the lens differs
  // (a field of view of 25 to 54 degrees), and the anchor draw runs in the 4x frames too with a
  // valid camera (918 of 918 frames in a recorded pause and map session). A frame with draws of
  // both kinds or of neither (the anchor without a main view) gives no camera; the frame after it
  // has none to use.
  if (play_view_ == pause_view_) {
    have_previous_ = false;
    have_last_step_ = false;
    vs_pose_trusted_ = false;
    return;
  }
  const bool pause = pause_view_;
  const uint8_t* ps = banks.ps.data();
  // The fetch size the camera test compares c62 against is c62 itself here: only the temporal
  // system knows the anchor's fetches, and a frame size that is not the main view's is caught by
  // the rectangle of the trigger (ao.cpp Judge).
  const float width = BankFloat(ps, 62, 0);
  const float height = BankFloat(ps, 62, 1);
  if (!(width >= 16.0f && width <= 16384.0f && height >= 16.0f && height <= 16384.0f)) {
    reject_ = temporal::Reject::kFrameSize;
    have_previous_ = false;
    have_last_step_ = false;
    vs_pose_trusted_ = false;
    return;
  }
  temporal::Camera camera;
  reject_ = temporal::ExtractCamera(ps, uint32_t(width + 0.5f), uint32_t(height + 0.5f), frame_,
                                    &camera);
  if (reject_ != temporal::Reject::kNone) {
    have_previous_ = false;
    have_last_step_ = false;
    vs_pose_trusted_ = false;
    if (rejects_logged_ < 8) {
      ++rejects_logged_;
      REXLOG_INFO("[gpu] ao: the anchor's constants gave no camera: {} (frame {}, logged {} of 8)",
                  temporal::RejectName(reject_), frame_, rejects_logged_);
    }
    return;
  }
  // Compare consecutive anchors for the temporal history and the census.
  lens_delta_valid_ = have_previous_ && previous_frame_ + 1 == frame_ && previous_pause_ == pause;
  if (lens_delta_valid_) {
    const auto rel = [](double a, double b) {
      return std::fabs(a - b) / std::max(1e-30, std::fabs(b));
    };
    lens_delta_[0] = rel(camera.fov_y, previous_.fov_y);
    lens_delta_[1] = rel(camera.aspect, previous_.aspect);
    lens_delta_[2] = rel(camera.near_plane, previous_.near_plane);
    lens_delta_[3] = rel(camera.far_plane, previous_.far_plane);
    double dx = 0.0;
    double dot = 0.0;
    for (int i = 0; i < 3; ++i) {
      const double d = camera.position[i] - previous_.position[i];
      dx += d * d;
      dot += camera.forward[i] * previous_.forward[i];
    }
    lens_delta_[4] = std::sqrt(dx);
    lens_delta_[5] = dot;
  }
  // The camera's motion from the frame before to this one, for the occlusion's history in the next
  // frame (FrameMotion): that frame is guessed to move the same way. A cut starts the history
  // again, and the step of a cut is not a motion to repeat.
  if (lens_delta_valid_) {
    const temporal::Cut cut =
        temporal::TestCut(camera, previous_, have_last_step_ ? last_step_ : nullptr);
    if (cut.fires || requested_cut) {
      quarter_history_.valid = false;
      history_valid_ = false;
      history_cut_ = true;
      if (rtao_) {
        rtao_->shared_history_valid_ = false;
      }
      have_last_step_ = false;
      last_motion_valid_ = false;
    } else {
      last_motion_ = temporal::Mul(previous_.view_inverse, camera.view);
      last_motion_valid_ = temporal::Finite(last_motion_);
      last_motion_frame_ = frame_;
      for (int i = 0; i < 3; ++i) {
        last_step_[i] = cut.step[i];
      }
      have_last_step_ = true;
    }
    // Whether the vertex constants of this frame's draws held this frame's view inverse (what the
    // census compares below): trusted once they did in a frame the camera moved in, dropped as
    // soon as they differ.
    if (vs_view_inverse_draws_ != 0) {
      temporal::Mat4 vertex;
      for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
          vertex.m[r][c] = double(vs_view_inverse_[r * 4 + c]);
        }
      }
      const double differs = temporal::MaxAbsDiff(vertex, camera.view_inverse);
      const double moved = temporal::MaxAbsDiff(camera.view_inverse, previous_.view_inverse);
      if (!(differs <= kVsMatch)) {
        vs_pose_trusted_ = false;
      } else if (moved >= kVsMoved) {
        vs_pose_trusted_ = true;
      }
    }
  } else {
    have_last_step_ = false;
    last_motion_valid_ = false;
    vs_pose_trusted_ = false;
  }
  // The vehicles' own motion over this frame, from the game's matrices in these constants, for the
  // next frame's history. The pause/map world has nothing that moves by itself: its vehicle pixels
  // take the camera's motion.
  if (!pause) {
    NoteVehicles(ps);
  }
  camera_ = camera;
  if (!pause && shadow_fit_wanted_) shadow_fit_depth_.NoteCamera(frame_, camera);
  have_camera_ = true;
  previous_ = camera;
  previous_pause_ = pause;
  have_previous_ = true;
  previous_frame_ = frame_;

  // The main view's vertex bank against the camera just read, for the census. If c12-c15 of a
  // vertex bank are the view inverse, the frame's own lens exists before the anchor.
  if (vs_view_inverse_draws_ != 0) {
    double worst = 0.0;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        const double d =
            std::fabs(double(vs_view_inverse_[r * 4 + c]) - camera.view_inverse.m[r][c]);
        worst = std::isfinite(d) ? std::max(worst, d) : HUGE_VAL;
      }
    }
    vs_compare_valid_ = true;
    vs_compare_diff_ = worst;
    ++vs_compared_[pause ? 1 : 0];
    if (worst <= 1e-4) {
      ++vs_equal_[pause ? 1 : 0];
    }
  }
}

// ---------------------------------------------------------------------------
// the trigger
// ---------------------------------------------------------------------------

uint32_t AmbientOcclusion::Judge(const ResolveRecord& record,
                                 const ResolveCache::Summary& summary) const {
  if (!summary.depth_copy) {
    return kRefusedNotDepthCopy;
  }
  uint32_t refused = 0;
  const uint32_t samples = temporal::MainDepthSamples(summary.source_key);
  if (samples == 0) {
    refused |= kRefusedNotMainDepth;
  }
  const bool pause = temporal::IsPauseView(samples);
  if (record.flags & kEventInsideEndTiling) {
    refused |= kRefusedEndTiling;
  }
  // The game resolves the picture in tiles. The first is the trigger, which covers the whole
  // picture (the frame is drawn once: the depth target is complete); the others of the same
  // picture are not triggers, whatever their rectangle.
  const bool later_tile = IsLaterTile(summary);
  if (later_tile) {
    refused |= kRefusedLaterTile;
  } else if (qualifying_resolves_ != 0) {
    refused |= kRefusedNotFirst;
  }
  if (anchor_seen_ || composite_seen_) {
    refused |= kRefusedAfterAnchor;
  }
  if (summary.dest_address != kTriggerDestination) {
    refused |= kRefusedDestination;
  }
  if (summary.clears_depth) {
    refused |= kRefusedClearsDepth;
  }
  if (!later_tile) {
    uint32_t width = 0;
    uint32_t height = 0;
    PictureSize(summary, &width, &height);
    // The play view's first tile starts at the origin (the rows 0-512 of two). The pause/map
    // view's three tiles come in an order nobody has looked at: any rectangle inside the picture
    // will do for it, the occlusion covers the whole picture whichever tile triggers.
    const bool origin = summary.x0 == 0 && summary.y0 == 0;
    if ((!pause && !origin) || summary.x0 < 0 || summary.y0 < 0 || summary.x1 <= summary.x0 ||
        summary.y1 <= summary.y0 || uint32_t(summary.x1) > width || uint32_t(summary.y1) > height) {
      refused |= kRefusedRectangle;
    }
    // The pause/map view's destination must be the whole picture (1280x720 within the 1280x736
    // target), not a tile's own texture: the passes cover what the destination's size says.
    // (mcla_gpu_ao_census prints every depth copy.)
    if (pause && summary.source &&
        (width != summary.source->width ||
         height + EdramTargets::kHeightAlignment <= summary.source->height)) {
      refused |= kRefusedNotWholePicture;
    }
  }
  return refused;
}

void AmbientOcclusion::PictureSize(const ResolveCache::Summary& summary, uint32_t* width,
                                   uint32_t* height) {
  *width = summary.dest_width;
  *height = summary.dest_height;
  if (summary.source) {
    *width = std::min(*width, summary.source->width);
    *height = std::min(*height, summary.source->height);
  }
}

bool AmbientOcclusion::IsLaterTile(const ResolveCache::Summary& summary) const {
  // The same picture (source, destination texture) as the frame's first qualifying resolve, and a
  // rectangle of its own: the same rectangle again is a second copy, not a tile.
  return qualifying_resolves_ != 0 && summary.source_key == trigger_source_ &&
         summary.dest_address == trigger_destination_ && summary.dest_format == trigger_format_ &&
         summary.dest_width == trigger_size_[0] && summary.dest_height == trigger_size_[1] &&
         (summary.x0 != trigger_rect_[0] || summary.y0 != trigger_rect_[1] ||
          summary.x1 != trigger_rect_[2] || summary.y1 != trigger_rect_[3]);
}

bool AmbientOcclusion::OnResolve(const ResolveRecord& record, const ResolveCache::Summary& summary,
                                 plume::RenderCommandList* list, bool upscaler_running) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kAmbientOcclusion);
  if (contact_mode_ != Mode::kOff || gi_active_ || body_shadow_.active()) {
    NoteMaskResolve(record);  // the bounce light reads the sun's shadow mask too (the albedo estimate)
    NoteCarSunResolve(record);  // and takes a car's sun from the car sun image, as the contact shadows do
  }
  if (!summary.depth_copy) {
    ++other_resolves_;
    return false;
  }
  const uint32_t refused = Judge(record, summary);
  const bool qualifies = (refused & ~uint32_t(kRefusedNotFirst)) == 0;
  const bool pause = temporal::IsPauseView(temporal::MainDepthSamples(summary.source_key));
  if (census_every_ != 0 && depth_resolves_.size() < 16) {
    DepthResolveNote note;
    note.caller = record.caller;
    note.flags = record.flags;
    note.source = summary.source_key;
    note.dest_address = summary.dest_address;
    note.dest_format = summary.dest_format;
    note.dest_width = summary.dest_width;
    note.dest_height = summary.dest_height;
    note.rect[0] = summary.x0;
    note.rect[1] = summary.y0;
    note.rect[2] = summary.x1;
    note.rect[3] = summary.y1;
    note.host_sample = summary.host_sample;
    note.host_samples = summary.source ? summary.source->host_samples : 0;
    note.inside_end_tiling = (record.flags & kEventInsideEndTiling) != 0;
    note.clears_depth = summary.clears_depth;
    note.refused = refused;
    note.draws_before = draws_before_ + draws_after_;
    note.anchor_before = anchor_seen_;
    depth_resolves_.push_back(note);
  }
  // A pause/map view's copy of the main depth that fails only on its destination: a build that
  // copies it elsewhere has no occlusion in that view, and the log says so once.
  if (pause && qualifying_resolves_ == 0 && refused == kRefusedDestination &&
      !pause_destination_logged_) {
    pause_destination_logged_ = true;
    REXLOG_INFO("[gpu] ao: a pause/map frame copies its main depth into {:08x} (format {}, {}x{}), "
                "not into {:08x} where the play view's mid-scene copy goes: no occlusion in that "
                "view (reported once; mcla_gpu_ao_census prints every copy)",
                summary.dest_address, summary.dest_format, summary.dest_width, summary.dest_height,
                kTriggerDestination);
  }
  if (qualifies) {
    if (qualifying_resolves_ == 0) {
      trigger_source_ = summary.source_key;
      trigger_destination_ = summary.dest_address;
      trigger_format_ = summary.dest_format;
      trigger_size_[0] = summary.dest_width;
      trigger_size_[1] = summary.dest_height;
      trigger_rect_[0] = summary.x0;
      trigger_rect_[1] = summary.y0;
      trigger_rect_[2] = summary.x1;
      trigger_rect_[3] = summary.y1;
    }
    ++qualifying_resolves_;
  } else if (refused & kRefusedLaterTile) {
    ++later_tiles_;
  }
  if (refused != 0 || !list || !ready_ || !summary.source) {
    return false;
  }
  if (!pause && shadow_fit_wanted_ && device_ && frames_ && passes_ && edram_ && pass_timing_) {
    uint32_t width = 0, height = 0;
    PictureSize(summary, &width, &height);
    auto& source = *summary.source;
    shadow_fit_depth_.Record(*device_, *frames_, *passes_, *edram_, *pass_timing_, list, source,
                             source.scale.Edge(width), source.scale.Edge(height), frame_);
  }

  // The trigger. The depth chain also runs, with the occlusion off, at the census's frames: its
  // statistic shows whether the depth convention holds (1 near, 0 far).
  trigger_pause_ = pause;
  const auto* camera = trigger_cameras_.Find(frame_, temporal::MainDepthSamples(summary.source_key));
  trigger_camera_valid_ = camera != nullptr;
  if (camera) {
    trigger_camera_ = *camera;
  }
  trigger_world_ =
      pause ? menu_world::Classify(true, menu_world::LensOf(camera),
                                   (view_context::UseStampedMenu() ? view_context::Current().garage : menu_world::GarageLighting()))
            : menu_world::World::kPlay;
  outcome_ = Outcome::kIdle;
  Plan plan;
  plan.mode = mode_;
  plan.occlusion = mode_ != Mode::kOff;
  // The AO comparison scissor can leave the old decal's footprint outside the
  // light apply. Keep the guest shadow for that view.
  plan.body_shadow = body_shadow_.active() && !split::PositionFor(split::kEffectAo) &&
                     !menu_world::GarageFxRuns(trigger_world_, pause_fx_);
  PlanContact(&plan, summary.stencil_slot != kNoSlot);
  const bool contact = plan.contact.mode != Mode::kOff;
  plan.contact_bend = contact_trace::BlockersFor(larecomp::settings::mcla_gpu_contact_blockers.Get()) == contact_trace::Blockers::kBend && contact_bend_ready_;
  if (contact_bend_ && (!contact || !plan.contact_bend)) contact_bend_->Release();
  plan.probe = census_every_ != 0 && (probes_done_ < 3 || frame_ % census_every_ == 0);
  // The occlusion and the contact shadows are off but a consumer of the shared screen products (screen_shared.h) wants the depth chain: a frame of the depth pass alone, at the traced size.
  plan.screen = screen_wants_ && !plan.occlusion && !contact && !plan.body_shadow;
  if (!plan.occlusion && !contact) {
    if (!plan.probe && !plan.screen && !plan.body_shadow) {
      return false;
    }
    plan.mode = Mode::kHigh;  // the cheaper size is enough for a statistic (and for the Hi-Z)
    plan.apply = plan.body_shadow;
  }
  plan.upscaler = upscaler_running;
  // Legacy march noise filtering: with no temporal upscaler the contact shadows' noise changes every frame and the contact image has a history of its own (ChooseContactHistory), as long as the occlusion's own
  // history length allows one (mcla_gpu_ao_history 2 and up) and no debug picture of the contact shadows is shown.
  plan.contact_history = contact && !plan.contact_bend && !upscaler_running && noise_resolve::ResolveOn(larecomp::settings::mcla_gpu_noise_resolve_no_upscaler.Get(), larecomp::settings::mcla_gpu_noise_resolve_contact.Get()) &&
                         larecomp::settings::mcla_gpu_ao_history.Get() >= 2 &&
                         larecomp::settings::mcla_gpu_contact_shadows_view.Get() == 0 && plan.contact.steps != 0;
  // The same conditions with the upscaler running: the frames the history's images are kept over (HistoryLifetime), not made again at every plain frame of an upscaler session.
  plan.contact_history_gap = contact && !plan.contact_bend && upscaler_running && noise_resolve::ResolveOn(larecomp::settings::mcla_gpu_noise_resolve_no_upscaler.Get(), larecomp::settings::mcla_gpu_noise_resolve_contact.Get()) &&
                             larecomp::settings::mcla_gpu_ao_history.Get() >= 2 &&
                             larecomp::settings::mcla_gpu_contact_shadows_view.Get() == 0 && plan.contact.steps != 0;
  plan.view = plan.occlusion ? uint32_t(std::clamp(larecomp::settings::mcla_gpu_ao_view.Get(), 0, 8)) : 0u;
  if (plan.view == 8u) {
    plan.view = kVehicleView;  // the contact shadows' views are 8 to 11
  }
  if (contact) {
    const int contact_view = std::clamp(larecomp::settings::mcla_gpu_contact_shadows_view.Get(), 0, 15);
    if (contact_view != 0) {
      // instead of the occlusion's; 5 (the car's shadow map's term) and 7 (the ray traced term) are shown as the contact visibility, which the march then holds;
      // 6 (the sun's visibility the share took) is the apply's view 13
      plan.contact.car_map_view = contact_view == kContactViewCarMap || contact_trace::CarMapDiagnostic(contact_view) != 0;
      plan.contact.diagnostic_car_map = contact_trace::CarMapDiagnostic(contact_view) != 0 &&
                                        !contact_diagnostic_shader_failed_;
      plan.contact.rt_view = contact_view == kContactViewRt;
      plan.view = contact_view == kContactViewCarSun
                      ? kVehicleSunView
                      : kContactViewBase + uint32_t(plan.contact.car_map_view || plan.contact.rt_view ? 2 : contact_view);
    }
  }
  if (contact && plan.contact_bend && std::clamp(larecomp::settings::mcla_gpu_contact_bend_view.Get(), 0, 2) != 0) plan.view = kContactViewBase + 2;
  //
  const auto published_view = gbuffer_ ? gbuffer_->published_pause_fx() : gbuffer::PauseFxView::kNone;
  const bool rt_ao_view = gbuffer::SupportsCityEffects(trigger_pause_, published_view);
  const bool legacy_rt = rtao_ && rtao_->selected_ && rt_ao_view &&
                         (rtao_->raw_ || !rtao_->want_shared_);
  const bool cheap_ao = plan.occlusion && !legacy_rt && !larecomp::settings::aa_custom_rt_lighting_fixes.Get() &&
                        larecomp::settings::mcla_gpu_ao_cheap.Get();
  if (cheap_ao) {
    plan.mode = Mode::kUltra;
  }
  PlanGi(&plan);
  plan.cheap = cheap_ao && !plan.gi.on;
  plan.phase = ao_rate::AoSamplePhase(uint32_t(frame_ - grid_epoch_));
  if (history_cut_ || (history_valid_ && history_frame_ + 1 != frame_)) {
    grid_epoch_ = frame_;
    plan.phase = 0;
  }
  // (The size of the passes is decided once the picture's size is known, below: ao_size.h.)
  if (!trigger_camera_valid_) {
    ++skipped_no_lens_;
    outcome_ = Outcome::kNoCamera;
    if (pause) {
      ++pause_skipped_no_lens_;
      if (!no_lens_pause_logged_) {
        no_lens_pause_logged_ = true;
        REXLOG_INFO("[gpu] ao: no occlusion in a pause/map frame whose main draws gave no camera; counted, logged once");
      }
    } else if (!no_lens_logged_) {
      no_lens_logged_ = true;
      REXLOG_INFO("[gpu] ao: no occlusion in a play frame whose main draws gave no camera; counted, logged once");
    }
    return false;
  }
  // The whole picture, not the tile this resolve copies (the game resolves it in two: the rows
  // 0-512 and 512-720), at the source's own host scale (the render scale, an upscaler's render
  // size): the target is complete now, so the occlusion covers all of it and the lens's field of
  // view spans the rows it was made for.
  uint32_t picture_width = 0;
  uint32_t picture_height = 0;
  PictureSize(summary, &picture_width, &picture_height);
  const Scale scale = summary.source->scale;
  plan.render[0] = scale.Edge(picture_width);
  plan.render[1] = scale.Edge(picture_height);
  if (plan.render[0] < kMinRenderSize || plan.render[1] < kMinRenderSize) {
    outcome_ = Outcome::kTooSmall;
    return false;
  }
  // The size of the passes (ao_size.h). The old rule: half the picture's size when nothing that is on asks for the whole of it (the
  // bounce light's ultra does, as the occlusion's and the contact shadows'). The new one, above 1080 lines of render height: the
  // occlusion's and the bounce light's images are traced at half size at every quality, and the contact shadows keep the size they had.
  {
    ao_size::Inputs in;
    in.render_height = plan.render[1];
    in.occlusion = plan.occlusion;
    in.occlusion_ultra = plan.mode == Mode::kUltra;
    in.contact = contact;
    in.contact_bend = plan.contact_bend;
    in.contact_ultra = contact && plan.contact.mode == Mode::kUltra;
    in.bounce = plan.gi.on;
    in.bounce_ultra = plan.gi.on && plan.gi.mode == Mode::kUltra;
    in.bounce_half = plan.gi.on && plan.gi.half;
    in.bounce_quarter = plan.gi.quarter;
    in.half_above_ao = larecomp::settings::mcla_gpu_ao_half_above_1080.Get();
    in.half_above_bounce = plan.gi.half_above;
    const bool rt_guide = rtao_ && rtao_->selected_ && rt_ao_view;
    const bool full_contact = contact && (plan.contact_bend || in.contact_ultra || in.render_height > ao_size::kHalfAboveLines);
    const ao_size::Choice choice = plan.cheap && !rt_guide
        ? ao_size::Choice{false, true, false, full_contact}
        : ao_size::Decide(in);
    plan.low = choice.low;
    plan.by_height = choice.by_height;
    plan.contact_full = choice.contact_full;
    const ao_size::Sizes sizes = ao_size::SizesOf(plan.render, choice);
    for (uint32_t axis = 0; axis < 2; ++axis) {
      plan.ao[axis] = sizes.ao[axis];
      plan.level[0][axis] = sizes.level0[axis];
      plan.level[1][axis] = sizes.level1[axis];
      plan.contact_size[axis] = sizes.contact[axis];
    }
  }
  const bool recorded = Run(summary, list, plan);
  outcome_ = recorded ? Outcome::kRecorded : Outcome::kNotRecorded;
  return recorded;
}

// ---------------------------------------------------------------------------
// the passes
// ---------------------------------------------------------------------------

bool AmbientOcclusion::ContactHistoryKeep(const Plan& plan) {
  const HostImage& first = contact_hist_.image[0];
  const HostImage& second = contact_hist_.image[1];
  const bool held = first.texture || second.texture;
  const bool size_ok = first.width == plan.contact_size[0] && first.height == plan.contact_size[1] && second.width == plan.contact_size[0] && second.height == plan.contact_size[1];
  return contact_life_.Frame(plan.contact_history && plan.apply, plan.contact_history_gap && plan.apply, held, size_ok) == noise_resolve::HistoryImages::kKeep;
}

bool AmbientOcclusion::CanAliasGiContact(const Plan& plan) const {
  return vram_quality::AliasBounceAndContact(
      larecomp::settings::mcla_gpu_vram_savings.Get(), plan.gi.on,
      plan.contact.mode != Mode::kOff, plan.apply, plan.gi.view != 0);
}

bool AmbientOcclusion::EnsureImages(const Plan& plan) {
  // The coarser depth levels are the occlusion's (and the census probe's); the contact shadows read
  // level 0 only. The two scratch images hold the occlusion's visibility passes and, after those,
  // the contact shadows'; the history is the occlusion's alone.
  const bool levels = plan.occlusion || plan.probe;
  const bool contact = plan.contact.mode != Mode::kOff;
  // The contact shadows have their own full size depth and images while the occlusion is traced at half size (Plan::SplitContact); else
  // the march and its filter use the occlusion's scratch images (raw_, denoised_), which the occlusion has finished with by then.
  const bool split = plan.SplitContact();
  const bool contact_scratch = plan.apply && contact && !split;
  const bool in_apply = plan.ContactFilterInApply();
  // The visibility passes' two images are read by the plain occlusion (the bounce light has its own images) and the contact shadows'
  // march and filter pass (the filter pass is not run where the apply does the filter): nothing else, so they are not held otherwise.
  const bool screen_ao = plan.occlusion && plan.rtao.screen_pass;
  const bool ao_scratch = plan.apply && screen_ao && !plan.SharedGi();
  const bool raw_needed = ao_scratch || contact_scratch;
  const bool denoised_needed = (ao_scratch && !plan.cheap) || (contact_scratch && !in_apply && !plan.contact_bend);
  // The depth chain's images (level 0, the coarser levels while the occlusion or the probe runs, the contact shadows' full size depth beside a half size trace) are the shared screen products'
  // the owner sizes them by the frame (screen_extract.h Frame, the same numbers), keeps them and gives the ones this frame does not need back.
  bool ok = screen_ && screen_->EnsureDepth(ExtractFrame(plan));
  if (ok && plan.SeparateContactDepth()) {
    ok = passes_->EnsureImage(contact_depth_, plan.ao[0], plan.ao[1], plume::RenderFormat::R32_FLOAT, "ao contact centred depth");
  } else if (!plan.SeparateContactDepth() && contact_depth_.texture) {
    passes_->ReleaseImage(contact_depth_);
  }
  // Reuse a prepared pair. PrepareGi owns creation, after its pipelines and
  // colour input are ready, so fallback AO frames never allocate a new pair.
  const HostImage& contact_scratch_image = split ? contact_raw_ : raw_;
  const bool aliased = CanAliasGiContact(plan) && gi_.alias_bytes && contact_scratch_image.alias_bytes &&
                       gi_.width == plan.ao[0] && gi_.height == plan.ao[1] &&
                       contact_scratch_image.width == plan.contact_size[0] &&
                       contact_scratch_image.height == plan.contact_size[1];
  if (!aliased && passes_ && gi_.alias_bytes) {
    passes_->ReleaseImage(gi_);
  }
  if (ok && raw_needed && !(aliased && !split)) {
    ok = passes_->EnsureImage(raw_, plan.ao[0], plan.ao[1], plume::RenderFormat::R16_FLOAT,
                              "ao visibility");
  } else if (!raw_needed && raw_.texture) {
    passes_->ReleaseImage(raw_);
  }
  if (ok && denoised_needed) {
    ok = passes_->EnsureImage(denoised_, plan.ao[0], plan.ao[1], plume::RenderFormat::R16_FLOAT,
                              "ao denoised visibility");
  } else if (!denoised_needed && denoised_.texture) {
    passes_->ReleaseImage(denoised_);
  }
  // The contact shadows' own images, at the picture's size (their full size depth is the owner's, made above with the chain).
  if (ok && split && plan.apply) {
    ok = aliased || passes_->EnsureImage(contact_raw_, plan.render[0], plan.render[1],
                                         plume::RenderFormat::R16_FLOAT, "ao contact visibility");
    if (ok && !in_apply && !plan.contact_bend) {
      ok = passes_->EnsureImage(contact_dn_, plan.render[0], plan.render[1], plume::RenderFormat::R16_FLOAT,
                                "ao contact filtered visibility");
    }
  }
  if ((!split || !plan.apply) && contact_raw_.texture) {
    passes_->ReleaseImage(contact_raw_);
  }
  if ((!split || !plan.apply || in_apply || plan.contact_bend) && contact_dn_.texture) {
    passes_->ReleaseImage(contact_dn_);
  }
  // per-frame noise filtering: the contact image's history, two R16G16_FLOAT images at the contact image's size (visibility, linear depth) while no temporal upscaler averages the contact shadows' noise; given
  // back with the setting off, or after an upscaler has run for kHistoryKeepFrames frames in a row (until then the images stay, so the plain frames of an upscaler session, a pause toggle, do not
  // make them again; the content is stale across the gap, ChooseContactHistory says kGap, and the first frame after has none: kFirst).
  if (ok && plan.contact_history && plan.apply) {
    ok = passes_->EnsureImage(contact_hist_.image[0], plan.contact_size[0], plan.contact_size[1], plume::RenderFormat::R16G16_FLOAT, "ao contact history 0") &&
         passes_->EnsureImage(contact_hist_.image[1], plan.contact_size[0], plan.contact_size[1], plume::RenderFormat::R16G16_FLOAT, "ao contact history 1");
  } else if (!plan.contact_history_keep) {
    bool released = false;
    for (HostImage& image : contact_hist_.image) {
      if (image.texture) {
        passes_->ReleaseImage(image);
        released = true;
      }
    }
    if (released) {
      contact_hist_.valid = false;
      contact_hist_.cut = false;
    }
  }
  // The bounce light test keeps its own history (RGBA16F, EnsureGiImages) and the occlusion's is not made
  // while it runs: a frame that turns out not to have the test asks again with the test off (Run).
  if (ok && screen_ao && !plan.SharedGi()) {
    const auto format = plume::RenderFormat::R16G16B16A16_FLOAT;
    ok = passes_->EnsureImage(history_[0], plan.ao[0], plan.ao[1], format, "ao history 0") &&
         passes_->EnsureImage(history_[1], plan.ao[0], plan.ao[1], format, "ao history 1");
  } else if (!plan.occlusion) {
    // The history is the occlusion's alone (66 MB at 3840x2160): with the occlusion off and the contact
    // shadows on it would stay until both were off. Its content is gone with it, so the next occlusion
    // frame starts a history again (ChooseHistory: kFirst).
    for (HostImage& image : history_) {
      if (image.texture) {
        passes_->ReleaseImage(image);
      }
    }
    history_valid_ = false;
    history_cut_ = false;
  }
  // The picture of debug view 6, made only while that view is shown.
  if (ok && screen_ao && !plan.SharedGi() && plan.view == 6u) {
    const auto format = plume::RenderFormat::R16G16B16A16_FLOAT;
    ok = passes_->EnsureImage(weight_, plan.ao[0], plan.ao[1], format,
                              "ao history weight");
  } else if (plan.rtao.screen_pass && weight_.texture) {
    passes_->ReleaseImage(weight_);
  }
  const uint32_t made_state = (split ? 1u : 0u) | (plan.low ? 2u : 0u);
  if (ok && (images_made_for_[0] != plan.ao[0] || images_made_for_[1] != plan.ao[1] || images_made_for_[2] != made_state)) {
    images_made_for_[0] = plan.ao[0];
    images_made_for_[1] = plan.ao[1];
    images_made_for_[2] = made_state;
    const char* what = plan.apply ? (plan.occlusion ? ModeName(plan.mode) : "contact shadows only")
                                  : "census probe only";
    const ao_size::Frame model = plan.SizeFrame();
    REXLOG_INFO("[gpu] ao: images at {}x{} for a {}x{} picture ({}{}): linear depth R32_FLOAT{}{}{}{}, "
                "{:.1f} MiB held (the model of ao_size.h: {:.1f} MiB, {:.1f} MiB at the size and with the images of the version "
                "before the height rule)",
                plan.ao[0], plan.ao[1], plan.render[0], plan.render[1], what,
                plan.by_height ? ", half size above 1080 lines: mcla_gpu_ao_half_above_1080 / mcla_gpu_ssgi_half"
                               : (plan.low ? ", half size by the quality's own rule" : ""),
                levels ? " with two coarser levels" : "",
                raw_needed ? (denoised_needed ? ", visibility R16_FLOAT x2" : ", visibility R16_FLOAT") : "",
                plan.occlusion && !plan.SharedGi() ? ", history R16G16B16A16_FLOAT x2" : "",
                split ? std::format(", the contact shadows keep the picture's size ({}x{}: their own depth R32_FLOAT and "
                                    "visibility R16_FLOAT{})",
                                    plan.render[0], plan.render[1], in_apply ? "" : " x2")
                      : std::string(),
                double(HeldBytes() + screen_->ChainBytes()) / (1024.0 * 1024.0), ao_size::Mib(ao_size::Bytes(model).Total()),
                ao_size::Mib(ao_size::BytesBefore(model).Total()));
    if (plan.occlusion) {
      const int radius = larecomp::settings::mcla_gpu_ao_stable.Get() ? ao_stable::DenoiseRadius(plan.ao[1]) : 1;
      REXLOG_INFO("[gpu] ao: the blur is {0}x{0} pixels and the wide blur of the pixels that have no history {1}x{1} "
                  "at {2} lines ({3}: it reaches {4:.2f} of what it does at 720 lines; ao_stable.h, "
                  "mcla_gpu_ao_stable)",
                  2 * radius + 1, 2 * ao_stable::WideRadius(radius) + 1, plan.ao[1],
                  radius == 1 && !larecomp::settings::mcla_gpu_ao_stable.Get() ? "the first version's, at every size"
                                                                  : "follows the image's height",
                  double(radius) * double(ao_stable::kReferenceHeight) / double(std::max(plan.ao[1], 1u)));
      if (!plan.gi.on) {
        // The cost model (ao_size.h Cost): the 5080's measured passes at 3840x2160 scaled by the pixels and the taps; the half size
        // numbers are not measured.
        const uint32_t taps = plan.mode == Mode::kHigh ? ao_fast::kHighSlices * ao_fast::kHighSteps
                                                       : ao_fast::kUltraSlices * ao_fast::kUltraSteps;
        ao_size::Choice before = plan.SizeChoice();
        before.low = plan.low && !plan.by_height;
        before.contact_full = false;
        const ao_size::Sizes sizes_before = ao_size::SizesOf(plan.render, before);
        const int radius_before = larecomp::settings::mcla_gpu_ao_stable.Get() ? ao_stable::DenoiseRadius(sizes_before.ao[1]) : 1;
        const ao_size::Sizes sizes_now = ao_size::SizesOf(plan.render, plan.SizeChoice());
        const ao_size::AoCost cost_now =
            ao_size::Cost(sizes_now, plan.render, taps, uint32_t(radius), split);
        const ao_size::AoCost cost_before =
            ao_size::Cost(sizes_before, plan.render, taps, uint32_t(radius_before), false);
        REXLOG_INFO("[gpu] ao: cost model for the occlusion at {}x{} ({}): visibility {:.3f} + blur {:.3f} + history {:.3f} + "
                    "depth {:.3f} + apply {:.3f} = {:.3f} ms on an RTX 5080, {:.3f} ms at the size before the height rule "
                    "(the passes' measured 4K numbers scaled by pixels and taps; not measured at this size)",
                    plan.ao[0], plan.ao[1], plan.low ? "traced at half the picture's size" : "traced at the picture's size",
                    cost_now.main_ms, cost_now.denoise_ms, cost_now.temporal_ms, cost_now.depth_ms, cost_now.apply_ms,
                    cost_now.Total(), cost_before.Total());
      }
    }
  }
  return ok;
}

void AmbientOcclusion::Bind(plume::RenderCommandList* list) const {
  list->setGraphicsPipelineLayout(layout_.get());
  for (uint32_t set = 0; set < 4; ++set) {
    list->setGraphicsDescriptorSet(heap_->texture_set(), set);
  }
  list->setGraphicsDescriptorSet(heap_->sampler_set(), 4);
}

void AmbientOcclusion::DrawPass(plume::RenderCommandList* list, HostImage& image,
                                const plume::RenderPipeline* pipeline, const Push& push) {
  // The same sequence as HostPasses::DrawInto, with this pass's own layout: 128 bytes of push
  // constants for the vertex and the pixel stage on both backends (the temporal motion pass uses
  // 80, the host passes' layout 48; Vulkan guarantees 128), and the host layout's texture sets and
  // sampler set bound again by Bind.
  const bool first_use = image.layout == plume::RenderTextureLayout::UNKNOWN;
  if (image.layout != plume::RenderTextureLayout::COLOR_WRITE) {
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(image.texture.get(),
                                               plume::RenderTextureLayout::COLOR_WRITE));
    image.layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  list->setFramebuffer(image.framebuffer.get());
  if (first_use) {
    // A new colour target is initialised before it is drawn into (D3D12 debug layer id 1422).
    list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
  }
  const plume::RenderViewport viewport{0.0f, 0.0f, float(image.width), float(image.height)};
  list->setViewports(&viewport, 1);
  const plume::RenderRect scissor(0, 0, int32_t(image.width), int32_t(image.height));
  list->setScissors(&scissor, 1);
  Bind(list);
  list->setPipeline(pipeline);
  list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  list->drawInstanced(3, 1, 0, 0);
  list->setFramebuffer(nullptr);
  list->barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderTextureBarrier(image.texture.get(),
                                             plume::RenderTextureLayout::SHADER_READ));
  image.layout = plume::RenderTextureLayout::SHADER_READ;
}

void AmbientOcclusion::UpdateLook() {
  const uint32_t index = ReadLookIndex();
  const LookDef& def = kLooks[index];
  look_.strength = def.strength;
  look_.radius = def.radius;
  look_.power = def.power;
  look_.direct = def.direct;
  look_.car_reach = float(std::clamp(larecomp::settings::mcla_gpu_ao_car_reach.Get(), 0.0, 1.0));
  look_.paint_code = ao_paint::CodeFor(larecomp::settings::mcla_gpu_ao_paint.Get());
  if (index != look_logged_index_) {
    look_logged_index_ = index;
    REXLOG_INFO("[gpu] ao: intensity {} (mcla_gpu_ao_intensity, live): strength {:.3g}, radius {:.3g} "
                "m, power {:.3g}, direct {:.3g}",
                def.name, look_.strength, look_.radius, look_.power, look_.direct);
  }
  if (look_.paint_code != paint_code_logged_) {
    paint_code_logged_ = look_.paint_code;
    REXLOG_INFO("[gpu] ao: a car's paint takes the occlusion raised to the power {:.4g} (mcla_gpu_ao_paint, live; 1 is the world's)",
                ao_paint::PowerOf(look_.paint_code));
  }
  if (look_.car_reach != car_reach_logged_) {
    car_reach_logged_ = look_.car_reach;
    if (ao_halo::CarReachLimits(look_.car_reach)) {
      REXLOG_INFO("[gpu] ao: a car blocks the sky light {:.3g} of the radius on the road ({:.3g} m at "
                  "this intensity; mcla_gpu_ao_car_reach, live)",
                  look_.car_reach, look_.car_reach * look_.radius);
    } else {
      REXLOG_INFO("[gpu] ao: a car blocks the sky light as far as anything else does "
                  "(mcla_gpu_ao_car_reach {:.3g})",
                  look_.car_reach);
    }
  }
}

void AmbientOcclusion::FillPush(Push* push, const ResolveCache::Summary& summary, const Plan& plan,
                                const LightRaw* light) const {
  std::memset(push, 0, sizeof(*push));
  push->slots[0] = summary.sample_slot;
  push->slots[1] = summary.host_sample;
  // The occlusion's own quality picks the slices and steps; the images are at half the picture's size
  // (the flag the shaders read) when nothing that is on asks for more (Plan::low).
  // (the bounce light's own quality when it runs: its main pass is the occlusion's)
  const bool ao_fewer = plan.SharedGi() ? plan.gi.fewer : plan.mode == Mode::kHigh;
  const bool low = plan.low;
  // (the counts the main pass's pipelines have compiled in: ao_fast.h, MainVariant and MainGiVariant pick the one that fits)
  const uint32_t slices = ao_fewer ? ao_fast::kHighSlices : ao_fast::kUltraSlices;
  const uint32_t steps = ao_fewer ? ao_fast::kHighSteps : ao_fast::kUltraSteps;
  // The noise changes every frame (hlsl/ao_main_ps.hlsl). The denoise's radius follows the image's height, so that
  // the blur reaches as far in the picture at 4K as at 720 lines (ao_stable.h: 1, 2 or 3); the first version's
  // 3x3 at every size is mcla_gpu_ao_stable false.
  const uint32_t denoise_radius =
      larecomp::settings::mcla_gpu_ao_stable.Get() ? uint32_t(ao_stable::DenoiseRadius(plan.ao[1])) : 1u;
  // While a scene runs the noise follows the scene's update number plus the frames a held update has been shown (scene_noise.h NoiseIndex), so the same scene frame has the same noise in every run and a pinned still goes on varying. Bit 29 says which per-pixel
  // noise the passes that have noise draw: the blue noise tile (blue_noise.h) or, with mcla_gpu_ao_blue_noise off, the first version's interleaved gradient noise.
  const bool use_blue_noise = larecomp::settings::mcla_gpu_ao_blue_noise.Get();
  push->slots2[1] = uint32_t(scene_noise::NoiseIndex(frame_) & 1023) | (use_blue_noise ? ao_stable::kBlueNoiseFlag : 0u);
  push->slots2[2] = plan.view | (slices << 8) | (steps << 12) | ((low ? 1u : 0u) << 16) |
                    (denoise_radius << 17);

  // The lens: the trigger's projection (row vectors, view space to clip, the camera looking
  // down -z): tan of the half field of view from its x and y scales, the depth rows for the
  // linearisation (t = (P32 - ndc P33) / (P22 - ndc P23), ndc = 1 - stored depth).
  const temporal::Mat4& p = trigger_camera_.projection;
  const float radius = look_.radius * (plan.SharedGi() ? plan.gi.radius : 1.0f);
  const float fade_end = float(std::clamp(larecomp::settings::mcla_gpu_ao_fade_end.Get(), 20.0, 1000.0));
  push->lens[0] = float(1.0 / std::max(std::fabs(p.m[0][0]), 1e-9));
  push->lens[1] = float(1.0 / std::max(std::fabs(p.m[1][1]), 1e-9));
  push->lens[2] = radius;
  push->lens[3] = kFalloffRatio;
  push->lin[0] = float(p.m[2][2]);
  push->lin[1] = float(p.m[2][3]);
  push->lin[2] = float(p.m[3][2]);
  push->lin[3] = float(p.m[3][3]);
  push->shape[0] = look_.power;
  push->shape[1] = kMinVisibility;
  push->shape[2] = look_.strength;
  push->shape[3] = 0.5f * fade_end;
  push->extra[1] = fade_end;
  push->extra[2] = look_.direct;

  // The light: the ambient and the sun as lumas, and the direction to the sun in this renderer's
  // view space (x right, y up, z forward). The game's view space looks along -z, so z changes
  // sign. c16 is the direction the light travels (at noon y is -0.867: the sun is overhead), so the
  // direction to the sun is -c16. No light constants or no direction: no sun, the whole light is
  // ambient.
  if (light) {
    float ambient[3], sun[3], dir[3];
    DecodeLight(*light, ambient, sun, dir);
    push->light[3] = Luma(ambient);
    push->extra[0] = Luma(sun);
    double view[3] = {};
    for (int j = 0; j < 3; ++j) {
      for (int i = 0; i < 3; ++i) {
        view[j] += double(std::isfinite(dir[i]) ? dir[i] : 0.0f) * trigger_camera_.view.m[i][j];
      }
    }
    view[2] = -view[2];
    const double length = std::sqrt(view[0] * view[0] + view[1] * view[1] + view[2] * view[2]);
    if (std::isfinite(length) && length > 1e-6) {
      for (int i = 0; i < 3; ++i) {
        push->light[i] = float(-view[i] / length);
      }
    }
  }
}

const char* AmbientOcclusion::HistoryWhyName(HistoryWhy why) {
  switch (why) {
    case HistoryWhy::kUsed: return "used";
    case HistoryWhy::kFirst:
      return "none yet (the first frame, the occlusion just turned on)";
    case HistoryWhy::kGap: return "not the frame after the one that made it";
    case HistoryWhy::kView: return "the other kind of view (play against pause/map)";
    case HistoryWhy::kSize: return "another image size";
    case HistoryWhy::kKind: return "the history of the other kind (the bounce light test switched)";
    case HistoryWhy::kCut: return "a cut of the camera";
    case HistoryWhy::kRtAo: return "RTAO frame";
    case HistoryWhy::kCap: return "mcla_gpu_ao_history is 1";
    case HistoryWhy::kCount: break;
  }
  return "?";
}

const char* AmbientOcclusion::PoseName(Pose pose) {
  switch (pose) {
    case Pose::kStill: return "standing still (no step measured)";
    case Pose::kPredicted: return "the last step repeated";
    case Pose::kVertexBank: return "the frame's own view inverse from the vertex constants";
  }
  return "?";
}

bool AmbientOcclusion::FrameMotion(temporal::Mat4* motion, Pose* source, bool* cut, uint32_t samples) const {
  *cut = false;
  const bool pause = samples ? temporal::IsPauseView(samples) : trigger_pause_;
  const auto* draw = samples ? trigger_cameras_.Find(frame_, samples) :
                    (trigger_camera_valid_ ? &trigger_camera_ : nullptr);
  if (draw) {
    if (!have_previous_ || previous_frame_ + 1 != frame_ || previous_pause_ != pause) {
      return false;
    }
    *motion = temporal::Mul(draw->view_inverse, previous_.view);
    *source = Pose::kVertexBank;
    *cut = temporal::TestCut(*draw, previous_, have_last_step_ ? last_step_ : nullptr).fires;
    return temporal::Finite(*motion);
  }
  // The frame's own camera, from the vertex constants of the draws before the trigger, once it is
  // known that they hold it (OnAnchor): the motion is exact then, as in any renderer with a
  // camera of its own. v_history = v_world * V_history, v_world = v_now * W_now.
  if (vs_pose_trusted_ && vs_view_inverse_draws_ != 0 && (!samples || vs_view_samples_ == samples)) {
    temporal::Mat4 world;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        world.m[r][c] = double(vs_view_inverse_[r * 4 + c]);
      }
    }
    if (PoseSane(world)) {
      *motion = temporal::Mul(world, previous_.view);
      *source = Pose::kVertexBank;
      temporal::Camera now;
      for (int i = 0; i < 3; ++i) {
        now.position[i] = world.m[3][i];
        now.forward[i] = -world.m[2][i];
      }
      now.fov_y = previous_.fov_y;
      *cut = temporal::TestCut(now, previous_, have_last_step_ ? last_step_ : nullptr).fires;
      return temporal::Finite(*motion);
    }
  }
  // The last step repeated: T took the view space of the frame before the previous one to the
  // previous one's, and the frame now is guessed to take the previous one's to its own, so what
  // moves a point of this frame's view space back into the previous one's is the inverse of T.
  if (last_motion_valid_ && last_motion_frame_ == previous_frame_) {
    temporal::Mat4 inverse;
    if (temporal::Inverse(last_motion_, &inverse)) {
      *motion = inverse;
      *source = Pose::kPredicted;
      return true;
    }
  }
  *motion = temporal::Identity();
  *source = Pose::kStill;
  return true;
}

bool AmbientOcclusion::FrameCameraNow(FrameCameraOut* out, uint32_t samples) const {
  *out = FrameCameraOut{};
  if (!temporal::IsMainSamples(samples)) return false;
  ao_gbuffer::Rows rows;
  const ao_gbuffer::Camera camera = FrameCameraRows(&rows, samples);
  if (camera == ao_gbuffer::Camera::kVertexBank || camera == ao_gbuffer::Camera::kPrevious) {
    out->have_rows = true;
    for (int i = 0; i < 3; ++i) {
      out->right[i] = rows.x[i];
      out->up[i] = rows.y[i];
      out->forward[i] = rows.z[i];
    }
  }
  if (have_previous_ && previous_pause_ == (temporal::IsPauseView(samples))) {
    temporal::Mat4 motion;
    Pose pose = Pose::kStill;
    bool cut = false;
    if (FrameMotion(&motion, &pose, &cut, samples) && !cut) {
      // The same three rows ChooseHistory's caller hands the accumulation pass (FillPush): in this renderer's view space the game's motion is S G S, S = diag(1, 1, -1, 1), and the shader's row r is
      // column r of it.
      for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 4; ++k) {
          const double sign = ((k == 2) != (r == 2)) ? -1.0 : 1.0;
          out->motion[r * 4 + k] = float(sign * motion.m[k][r]);
        }
      }
      out->have_motion = true;
      out->motion_still = pose == Pose::kStill;
    }
  }
  return out->have_rows || out->have_motion;
}

bool AmbientOcclusion::VehicleTableNow(VehicleTableOut* out) const {
  *out = VehicleTableOut{};
  if (vehicle_table_frame_ != frame_ || vehicle_table_ids_ == 0 || vehicle_table_slot_ == kNoSlot) {
    return false;
  }
  out->slot = vehicle_table_slot_;
  out->ids = vehicle_table_ids_;
  return true;
}

bool AmbientOcclusion::RecordReflectionVehicleTable(plume::RenderCommandList* list, VehicleTableOut* out) {
  if (!list || !out || !passes_ || !have_previous_ || previous_frame_ + 1 != frame_ || previous_pause_ != trigger_pause_) {
    return false;
  }
  HistoryUse use;
  bool cut = false;
  use.on = FrameMotion(&use.motion, &use.pose, &cut) && !cut;
  uint32_t slot = kNoSlot;
  return RecordVehicleTable(list, use, &slot) != 0 && VehicleTableNow(out);
}

AmbientOcclusion::HistoryUse AmbientOcclusion::ChooseHistory(const Plan& plan) const {
  HistoryUse use;
  use.cap = uint32_t(std::clamp(larecomp::settings::mcla_gpu_ao_history.Get(), 1, 64));
  use.motion = temporal::Identity();
  if (plan.rtao.on && !plan.rtao.screen_pass) {
    use.why = HistoryWhy::kRtAo;
  } else if (use.cap < 2) {
    use.why = HistoryWhy::kCap;
  } else if (!history_valid_) {
    use.why = history_cut_ ? HistoryWhy::kCut : HistoryWhy::kFirst;
  } else if (history_frame_ + 1 != frame_) {
    use.why = HistoryWhy::kGap;
  } else if (history_pause_ != trigger_pause_) {
    use.why = HistoryWhy::kView;
  } else if (history_size_[0] != plan.ao[0] || history_size_[1] != plan.ao[1]) {
    use.why = HistoryWhy::kSize;
  } else if (history_gi_ != plan.SharedGi() || history_cheap_ != plan.cheap || history_rotated_ != plan.rotating) {
    use.why = HistoryWhy::kKind;
  } else if (plan.SharedGi() && history_gi_cabin_id_ != plan.gi.cabin_id) {
    use.why = HistoryWhy::kView;
  } else {
    bool cut = false;
    if (!FrameMotion(&use.motion, &use.pose, &cut)) {
      use.why = HistoryWhy::kFirst;
      use.pose = Pose::kStill;
      use.motion = temporal::Identity();
    } else if (cut) {
      use.why = HistoryWhy::kCut;
    } else {
      use.on = true;
      use.why = HistoryWhy::kUsed;
      use.age = history_age_;
    }
  }
  return use;
}

void AmbientOcclusion::NoteHistory(const HistoryUse& use) {
  history_why_ = use.why;
  history_pose_ = use.pose;
  if (use.on) {
    ++history_used_;
    ++pose_frames_[size_t(use.pose)];
    if (!history_logged_) {
      history_logged_ = true;
      REXLOG_INFO("[gpu] ao: the first frame that averages over a history: {} frames at most "
                  "(mcla_gpu_ao_history), the camera's motion into the last frame from {}; one "
                  "denoise pass instead of two, the wide blur only where the history does not "
                  "hold (reported once)",
                  use.cap, PoseName(use.pose));
    }
  } else {
    ++history_resets_[size_t(use.why)];
  }
}

void AmbientOcclusion::NoteVehicles(const uint8_t* ps_bank) {
  const temporal::VehicleStats s =
      temporal::ReadVehicleMotion(ps_bank, stencil_ids_, &vehicle_motion_);
  vehicle_motion_frame_ = frame_;
  // Whether any vehicle moved at all: with none for a while the accumulation is not asked to look (nothing to find, and the reads are saved).
  const temporal::Mat4 still = temporal::Identity();
  for (uint32_t k = 1; k < temporal::kVehicleIds; ++k) {
    if (!(vehicle_motion_.valid & (1u << k))) continue;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        if (std::abs(vehicle_motion_.world[k].m[r][c] - still.m[r][c]) > 1e-4) vehicles_moved_frame_ = frame_;
      }
    }
  }
  VehicleCounts& v = vehicles_;
  ++v.anchors;
  if (s.asked != 0) {
    ++v.anchors_with_ids;
    v.ids_asked += s.asked;
    v.ids_taken += s.taken;
    v.not_sane += s.not_sane;
    v.not_rigid += s.not_rigid;
    v.max_asked = std::max(v.max_asked, s.asked);
  }
  v.no_world += s.no_world ? 1 : 0;
}

uint32_t AmbientOcclusion::RecordVehicleTable(plume::RenderCommandList* list, const HistoryUse& use,
                                              uint32_t* slot, bool include_camera) {
  if (!slot) {
    return 0;
  }
  *slot = kNoSlot;
  // The pause/map view's vehicles take the camera's motion (no table); a motion that is not the last
  // frame's anchor's (a frame with no camera in between) is not used.
  const bool have_vehicles = !trigger_pause_ && vehicle_motion_.valid != 0 && vehicle_motion_frame_ + 1 == frame_;
  if (!use.on || (!include_camera && !have_vehicles)) {
    return 0;
  }
  plume::RenderPipeline* pipeline = Pipeline(kVVehicleTable);
  if (!pipeline ||
      !passes_->EnsureImage(vehicle_table_, kVehicleTableWidth, temporal::kVehicleIds,
                            kVehicleTableFormat, "ao vehicle table")) {
    return 0;
  }
  // For a point of vehicle k, this frame's game view space into the last frame's: the camera's motion
  // `use.motion` is v_now W_now V_prev for the world; the vehicle's own step T_k takes this frame's world
  // position of the point to its position in the last frame (vehicle_motion.h), so the point goes
  // v_now W_now T_k V_prev = use.motion * W_prev * T_k * V_prev (V_prev W_prev is the identity: previous_
  // is the camera the history was made with). Then into this renderer's view space (x right, y up, z
  // forward: S M S with S = diag(1, 1, -1, 1), as the camera's rows of the push block), three columns of
  // four floats the shader takes as rows.
  // CHECK: the direction of T_k (this frame's world to the last frame's, as BuildVehicleTable uses it
  // between clip_now and clip_prev) and the repeat of last frame's step for this frame; a car that
  // drives away from its own history in debug view 6 (black on a moving car) says one of them is wrong.
  const temporal::Mat4 to_world = temporal::Mul(use.motion, previous_.view_inverse);
  struct Row {
    uint32_t id;
    float columns[12];
  };
  static_assert(sizeof(Row::columns) == 48);  // the host pass layout's push range is 64 bytes
  Row rows[temporal::kVehicleIds];
  uint32_t count = 0;
  uint32_t mask = 0;
  for (uint32_t k = include_camera ? 0u : 1u; k < temporal::kVehicleIds; ++k) {
    if (k != 0u && (!have_vehicles || !(vehicle_motion_.valid & (1u << k)))) {
      continue;
    }
    const temporal::Mat4 m = k == 0u ? use.motion :
        temporal::Mul(temporal::Mul(to_world, vehicle_motion_.world[k]), previous_.view);
    if (!temporal::Finite(m)) {
      continue;
    }
    Row& row = rows[count++];
    row.id = k;
    for (int c = 0; c < 3; ++c) {
      for (int r = 0; r < 4; ++r) {
        const double sign = ((r == 2) != (c == 2)) ? -1.0 : 1.0;
        row.columns[c * 4 + r] = float(sign * m.m[r][c]);
      }
    }
    mask |= k != 0u ? 1u << k : 0u;
  }
  if (count == 0) {
    return 0;
  }
  // One draw a vehicle over the four texels of its row (hlsl/temporal_vehicle_table_ps.hlsl); the
  // image is cleared first, so the row of an ID nobody drew reads as not usable.
  // CHECK: the same sequence as TemporalMotion::RecordVehicleTable (host pass layout, 4 x 1 viewports
  // and scissors, a clear every frame) in this frame's list between two of the occlusion's own passes.
  HostImage& image = vehicle_table_;
  if (image.layout != plume::RenderTextureLayout::COLOR_WRITE) {
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(image.texture.get(),
                                               plume::RenderTextureLayout::COLOR_WRITE));
    image.layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  list->setFramebuffer(image.framebuffer.get());
  list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
  passes_->Bind(list);
  list->setPipeline(pipeline);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t id = rows[i].id;
    const plume::RenderViewport viewport{0.0f, float(id), float(kVehicleTableWidth), 1.0f};
    list->setViewports(&viewport, 1);
    const plume::RenderRect scissor(0, int32_t(id), int32_t(kVehicleTableWidth), int32_t(id + 1));
    list->setScissors(&scissor, 1);
    list->setGraphicsPushConstants(0, rows[i].columns, 0, sizeof(rows[i].columns));
    list->drawInstanced(3, 1, 0, 0);
  }
  list->setFramebuffer(nullptr);
  list->barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderTextureBarrier(image.texture.get(),
                                             plume::RenderTextureLayout::SHADER_READ));
  image.layout = plume::RenderTextureLayout::SHADER_READ;
  *slot = image.slot;
  vehicle_table_frame_ = frame_;
  vehicle_table_ids_ = mask;
  vehicle_table_slot_ = image.slot;
  return mask;
}

void AmbientOcclusion::LogVehicleSummary() {
  const VehicleCounts& v = vehicles_;
  if (v.anchors_with_ids == 0 && v.frames_with_ids == 0 && v.pause_with_ids == 0) {
    return;  // no vehicle seen yet
  }
  const uint64_t seen = v.history_frames + v.pause_frames;
  if (seen == vehicles_logged_at_) {
    return;
  }
  vehicles_logged_at_ = seen;
  REXLOG_INFO("[gpu] ao: vehicle history, totals so far: of {} play frames that averaged over a history, "
              "{} had vehicle IDs in the stencil; {} of those {} IDs had a motion row ({:.1f}%), a "
              "table was drawn in {} frames ({} rows); the anchors' own constants gave a usable "
              "matrix to {} of {} IDs in {} of {} anchors (up to {} IDs an anchor; not sane {}, not "
              "rigid {}, c69 unusable in {} anchors); pause/map view: {} of {} history frames had "
              "vehicle IDs (up to {} a frame), which take the camera's motion like the world",
              v.history_frames, v.frames_with_ids, v.ids_with_row, v.ids_now,
              v.ids_now ? 100.0 * double(v.ids_with_row) / double(v.ids_now) : 0.0, v.table_frames,
              v.table_rows, v.ids_taken, v.ids_asked, v.anchors_with_ids, v.anchors, v.max_asked,
              v.not_sane, v.not_rigid, v.no_world, v.pause_with_ids, v.pause_frames,
              v.pause_max_ids);
}

// ---------------------------------------------------------------------------
// the G-buffer's normals (ao_gbuffer.h, hlsl/ao_normal_ps.hlsl)
// ---------------------------------------------------------------------------

ao_gbuffer::Camera AmbientOcclusion::FrameCameraRows(ao_gbuffer::Rows* rows, uint32_t samples) const {
  const auto* draw = samples ? trigger_cameras_.Find(frame_, samples) :
                    (trigger_camera_valid_ ? &trigger_camera_ : nullptr);
  if (draw) {
    return ao_gbuffer::RowsFromViewInverse(draw->view_inverse.m, rows)
               ? ao_gbuffer::Camera::kVertexBank : ao_gbuffer::Camera::kNone;
  }
  ao_gbuffer::CameraFacts facts;
  const bool pause = samples ? temporal::IsPauseView(samples) : trigger_pause_;
  facts.have_previous = have_previous_ && previous_pause_ == pause;
  temporal::Mat4 bank;
  if (vs_view_inverse_draws_ != 0 && (!samples || vs_view_samples_ == samples)) {
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        bank.m[r][c] = double(vs_view_inverse_[r * 4 + c]);
      }
    }
    facts.bank_present = true;
    facts.bank_trusted = vs_pose_trusted_;
    facts.bank_sane = PoseSane(bank);
    if (facts.have_previous && facts.bank_sane) {
      facts.bank_difference = ao_gbuffer::RotationDifference(bank.m, previous_.view_inverse.m);  // the rotations: the camera's position moves with the car
    }
  }
  const ao_gbuffer::Camera camera = ao_gbuffer::ChooseCamera(facts);
  if (camera == ao_gbuffer::Camera::kVertexBank) {
    return ao_gbuffer::RowsFromViewInverse(bank.m, rows) ? camera : ao_gbuffer::Camera::kNone;
  }
  if (camera == ao_gbuffer::Camera::kPrevious) {
    return ao_gbuffer::RowsFromViewInverse(previous_.view_inverse.m, rows) ? camera : ao_gbuffer::Camera::kNone;
  }
  return camera;
}

bool AmbientOcclusion::EnsureNormalShader(bool multisampled) {
  const Pass pass = multisampled ? kPassNormalMs : kPassNormal;
  if (shaders_[pass]) {
    return true;
  }
  if (normal_shaders_failed_ || !passes_ || !ready_) {
    return false;
  }
  // Made here on the render thread (a short call; no worker reads the slot before NormalPipelineReady lists the pipeline after this), as EnsureContactShader's.
  const HostShaderBlob blob = AmbientOcclusionPixelShader(pass);
  shaders_[pass] = passes_->CreateShader(blob.data, blob.size, blob.name);
  if (!shaders_[pass]) {
    normal_shaders_failed_ = true;
    REXLOG_ERROR("[gpu] ao: the normal pass's shader could not be made: the passes take the depth's normals this session");
    return false;
  }
  return true;
}

bool AmbientOcclusion::NormalPipelineReady(bool multisampled) {
  if (Extracting()) {
    // The shared normal pipeline is queued on first request with a G-buffer plane. The frame continues without it while it compiles.
    return screen_->ChainReady(screen::extract::Bit(multisampled ? screen::extract::Kind::kNormalMs : screen::extract::Kind::kNormal));
  }
  const uint32_t variant = multisampled ? kVNormalMs : kVNormal;
  if (pipelines_[variant]) {
    return true;
  }
  if (pipeline_failed_[variant] || !EnsureNormalShader(multisampled)) {
    return false;
  }
  if (!listed_[variant]) {
    // The first frame that could use the plane: the pipeline is made on a worker of the host builder, and the passes take the depth's normals until it is (a frame never waits for a
    // compile). The G-buffer's own pipelines are the Scene's.
    listed_[variant] = true;
    std::vector<HostPrecache::Item> fresh;
    fresh.push_back({HostPrecache::Key(HostPrecache::kAmbientOcclusion, variant), VariantName(variant), [this, variant] { return MakePipeline(variant); }});
    passes_->precache().AddLive("the G-buffer's normals", std::move(fresh));
    if (!normal_pending_logged_) {
      normal_pending_logged_ = true;
      REXLOG_INFO("[gpu] ao: the first frame with the G-buffer's normal plane: the normal pass's pipeline is made in the background, and the passes take the depth's normals until it is "
                  "done (logged once)");
    }
  }
  if (!passes_->precache().Ready(HostPrecache::Key(HostPrecache::kAmbientOcclusion, variant))) {
    return false;
  }
  return Pipeline(variant) != nullptr;
}

ao_gbuffer::Why AmbientOcclusion::PlanNormals(const ResolveCache::Summary& summary, const Plan& plan, NormalPlan* out) {
  *out = NormalPlan{};
  ao_gbuffer::FrameFacts facts;
  facts.pause_fx = trigger_pause_ && gbuffer_ && gbuffer::IsPauseFx(gbuffer_->published_pause_fx());
  const bool occlusion_normals = ao_gbuffer::OcclusionNormals(larecomp::settings::mcla_gpu_ao_gbuffer_normals.Get(), facts.pause_fx);
  facts.setting = ao_gbuffer::WantNormals(occlusion_normals, plan.contact.mode != Mode::kOff);
  facts.gbuffer_present = gbuffer_ != nullptr;
  facts.play_view = !trigger_pause_;
  facts.render_width = plan.render[0];
  facts.render_height = plan.render[1];
  const gbuffer::GBufferFrame* frame = gbuffer_ ? &gbuffer_->frame() : nullptr;
  if (frame) {
    // The plane has the main colour's samples and the depth the same ones (one colour target and its depth): the sample the depth is read at is the plane's too.
    const bool same_view = trigger_pause_ == gbuffer::IsPauseFx(gbuffer_->published_pause_fx());
    facts.frame_has_normal = same_view && frame->Has(gbuffer::kPlaneNormal) && summary.source &&
                             frame->host_samples == summary.source->host_samples && frame->sample0 == summary.host_sample;
    facts.plane_width = frame->width;
    facts.plane_height = frame->height;
  }
  if (summary.source) {
    // The sidecar is made at the main colour target's host size (GBuffer::OnResolve: scale.Edge of the target's width and height: 1920x1104 at 1.5x), the picture (the resolve's rectangle) is the
    // part of it at the top left corner (1920x1080), and the depth target the passes read has the same pitch: the widths say whether the plane is at the scale of this frame's depth.
    facts.target_width = summary.source->scale.Edge(summary.source->width);
  }
  facts.camera = FrameCameraRows(&out->rows);
  out->camera = facts.camera;
  facts.pipeline_ready = true;
  ao_gbuffer::Why why = ao_gbuffer::Decide(facts);
  if (why == ao_gbuffer::Why::kUsed) {
    // Everything else holds: the pipeline is what is asked (and listed with the host builder the first time).
    facts.pipeline_ready = NormalPipelineReady(frame->host_samples > 1);
    why = ao_gbuffer::Decide(facts);
  }
  ++normal_why_frames_[size_t(why)];
  if (why != normal_why_) {
    normal_why_ = why;
    if (why == ao_gbuffer::Why::kUsed) {
      REXLOG_INFO("[gpu] ao: the passes take the G-buffer's normals where a pixel has one (mcla_gpu_ao_gbuffer_normals, live): the plane {}x{}, {} host sample{} (read at sample {}), "
                  "turned into view space with {}; a normal image {}x{} R16G16_UNORM is made by one pass after the depth chain{}; the depth's normal is the fallback of every pixel the "
                  "plane holds no data for, and of every frame that has none",
                  frame->width, frame->height, frame->host_samples, frame->host_samples == 1 ? "" : "s", frame->sample0,
                  out->camera == ao_gbuffer::Camera::kVertexBank ? "the frame's own view inverse (the vertex constants)" : "the last frame's camera", plan.ao[0], plan.ao[1],
                  plan.SplitContact() ? std::format(" (and one {}x{} for the contact shadows, which keep the picture's size)", plan.render[0], plan.render[1]) : std::string());
    } else {
      REXLOG_INFO("[gpu] ao: the passes take the depth's normals: {} (logged when it changes)", ao_gbuffer::WhyName(why));
    }
  }
  if (why != ao_gbuffer::Why::kUsed) {
    return why;
  }
  out->on = true;
  out->occlusion = occlusion_normals;
  out->pause_fx = facts.pause_fx;
  out->plane_slot = frame->slot[gbuffer::kPlaneNormal];
  // The material plane marks characters (ao_gbuffer.h CharacterMarkPlanes asks for it under a car's sun shadow; reflections and bounce light ask too).
  if (frame->Has(gbuffer::kPlaneMaterial) && frame->slot[gbuffer::kPlaneMaterial] < kBindlessTextureCount) {
    out->material_code = frame->slot[gbuffer::kPlaneMaterial] + 1u;
  }
  out->plane_samples = frame->host_samples;
  out->plane_sample0 = frame->sample0;
  out->plane_size[0] = frame->width;
  out->plane_size[1] = frame->height;
  // The agreement cosine: the rule's own value unless the diagnostic setting moves it (to see what the check costs at an edge; ao_gbuffer.h kAgreeCos).
  out->agree_cos = float(std::clamp(larecomp::settings::mcla_gpu_ao_gbuffer_agree.Get(), -1.0, 1.0));
  return why;
}

bool AmbientOcclusion::EnsureNormalImages(const Plan& plan, const NormalPlan& normals) {
  const ao_gbuffer::Images images = ao_gbuffer::ImagesFor(normals.on, plan.ao[0], plan.ao[1], plan.render[0], plan.render[1], plan.SplitContact(), plan.apply);
  bool ok = true;
  if (images.ao) {
    ok = screen_ && screen_->EnsureNormal(plan.ao[0], plan.ao[1]);
  }
  if (ok && images.full) {
    ok = screen_->EnsureNormalFull(plan.render[0], plan.render[1]);
  } else if (!images.full && screen_) {
    screen_->ReleaseNormalFull();
  }
  if (ok && normals.on && plan.SeparateContactDepth()) {
    ok = passes_->EnsureImage(contact_normal_, plan.ao[0], plan.ao[1], plume::RenderFormat::R16G16_UNORM, "ao contact centred normals");
  } else if ((!normals.on || !plan.SeparateContactDepth()) && contact_normal_.texture) {
    passes_->ReleaseImage(contact_normal_);
  }
  if (ok && images.ao &&
      (normal_images_for_[0] != plan.ao[0] || normal_images_for_[1] != plan.ao[1] || normal_images_for_[2] != plan.render[0] || normal_images_for_[3] != plan.render[1])) {
    normal_images_for_[0] = plan.ao[0];
    normal_images_for_[1] = plan.ao[1];
    normal_images_for_[2] = plan.render[0];
    normal_images_for_[3] = plan.render[1];
    REXLOG_INFO("[gpu] ao: normal images: {}x{} R16G16_UNORM{} ({:.1f} MiB; given back {} frames after the G-buffer's plane was last used)", plan.ao[0], plan.ao[1],
                images.full ? std::format(" and {}x{} for the contact shadows", plan.render[0], plan.render[1]) : std::string(), double(images.bytes) / (1024.0 * 1024.0),
                ao_gbuffer::kReleaseAfterFrames);
  }
  return ok;
}

void AmbientOcclusion::ReleaseNormalImages() {
  if (!passes_) {
    return;
  }
  if (screen_) {
    screen_->ReleaseNormals();  // the owner's images
  }
  passes_->ReleaseImage(contact_normal_);
  normal_images_for_[0] = normal_images_for_[1] = normal_images_for_[2] = normal_images_for_[3] = 0;
}

void AmbientOcclusion::RecordNormals(plume::RenderCommandList* list, const Plan& plan, const Push& base, const NormalPlan& normals) {
  plume::RenderPipeline* pipeline = pipelines_[normals.plane_samples > 1 ? kVNormalMs : kVNormal].get();  // made: PlanNormals asked NormalPipelineReady
  if (!pipeline) {
    return;
  }
  // The traced size image, from the depth chain's level 0 (it carries the vehicle mark and, at half size, the source of each pixel). Push fields: hlsl/ao_normal_ps.hlsl.
  pass_timing_->Mark(list, "ao normals");
  Push push = base;
  push.slots[0] = normals.plane_slot;
  push.slots[1] = normals.plane_sample0;
  push.slots[2] = Depth(0).slot;
  push.slots[3] = normals.material_code;
  push.sizes[0] = float(plan.ao[0]);
  push.sizes[1] = float(plan.ao[1]);
  push.sizes[2] = float(normals.plane_size[0]);
  push.sizes[3] = float(normals.plane_size[1]);
  push.lens[2] = normals.agree_cos;
  for (int k = 0; k < 4; ++k) {
    push.lin[k] = normals.rows.x[k];
    push.shape[k] = normals.rows.y[k];
    push.light[k] = normals.rows.z[k];
  }
  DrawPass(list, NormalImage(), pipeline, push);
  if (plan.SplitContact() && NormalFullImage().texture) {
    // The contact shadows keep the picture's size beside a half size occlusion, with their own depth: their normal image is from that (no half size block to choose from).
    pass_timing_->Mark(list, "ao contact normals");
    push.slots[2] = DepthFull().slot;
    push.sizes[0] = float(plan.render[0]);
    push.sizes[1] = float(plan.render[1]);
    push.slots2[2] &= ~(1u << 16);
    DrawPass(list, NormalFullImage(), pipeline, push);
  }
}

bool AmbientOcclusion::Run(const ResolveCache::Summary& summary, plume::RenderCommandList* list,
                           const Plan& requested) {
  // The frame's plan, which the SSGI test may take its part out of (PrepareGi).
  if (!summary.source || !list) {
    return false;
  }
  Plan plan = requested;
  EdramTargets::Target& depth_target = *summary.source;
  const bool ms = depth_target.host_samples > 1;
  plan.gi.sample_key = (depth_target.host_samples << 8) | summary.host_sample;
  RtAo::Inputs rtao_in;
  const bool plan_rtao = rtao_ && rtao_scene_ && plan.occlusion && rtao_->selected_;
  if (plan_rtao) {
    UpdateLook();
    const CarRtView& top_level = rtao_scene_->View();
    const float camera[3] = {};
    const auto published_view = gbuffer_ ? gbuffer_->published_pause_fx() : gbuffer::PauseFxView::kNone;
    rtao_->view_supported_ = gbuffer::SupportsCityEffects(trigger_pause_, published_view);
    rtao_in.render[0] = plan.render[0];
    rtao_in.render[1] = plan.render[1];
    rtao_in.stencil_ms = ms;
    rtao_in.fade_end = float(std::clamp(larecomp::settings::mcla_gpu_ao_fade_end.Get(), 20.0, 1000.0));
    rtao_in.look_radius = look_.radius;
    rtao_in.interior = rtao::InsideBox(camera, top_level.player_box, rtao::kCabinPad);
    rtao_in.cockpit = interior_camera::IsCockpit(CurrentRenderedCameraRig());
    rtao_in.frame = frame_;
    rtao_in.paired_distance = rtao_->WantsNrd();
    plan.rtao = rtao_->PlanFrame(rtao_in, top_level, plan.SharedGi());
  }
  const bool screen_ao = plan.occlusion && plan.rtao.screen_pass;
  // Everything that can fail before anything is recorded. The coarser depth levels are the
  // occlusion's (and the census probe's); the contact shadows need the depth pass, their own march
  // and the denoise pass the occlusion uses.
  const bool levels = plan.occlusion || plan.probe;
  const bool contact = plan.contact.mode != Mode::kOff;
  if (!screen_) {
    return false;  // the depth chain, the normals and the colour chain are the shared screen products' (no owner: no occlusion)
  }
  // Depth consumers outside the AO family use centred sample coordinates.
  plan.rotating = ao_rate::RotatingGrid(larecomp::settings::mcla_gpu_ao_rotating_grid.Get(), plan.cheap, plan.low, plan.rtao.on, screen_->NeedsDepthChain());
  // The depth chain is recorded by the shared screen products (ScreenShared::RecordDepth, with their own pipelines) unless mcla_gpu_screen_extract is off: then by this class with its own.
  const bool extract = Extracting();
  plume::RenderPipeline* depth_pipeline = extract ? nullptr : Pipeline(ms ? kVDepthMs : kVDepth);
  plume::RenderPipeline* mip_pipeline = (!extract && levels) ? Pipeline(kVMip) : nullptr;
  plume::RenderPipeline* main_pipeline = nullptr;
  plume::RenderPipeline* denoise_pipeline = nullptr;
  plume::RenderPipeline* temporal_pipeline = nullptr;
  plume::RenderPipeline* contact_pipeline = nullptr;
  // Both forms of the occlusion's history keep four channels (the fourth holds the moving car's stamp); the same shader is kVTemporal for the contact shadows' two.
  const uint32_t temporal_variant = ms ? kVTemporalCheapMs : kVTemporalCheap;
  if (screen_ao) {
    // The plain pass with the occlusion's own counts compiled in (also the frame whose bounce light cannot run, below).
    main_pipeline = MainPipeline(!plan.cheap && plan.mode == Mode::kHigh);
    temporal_pipeline = Pipeline(temporal_variant);
  }
  if (plan.apply && ((screen_ao && !plan.cheap) || (contact && !plan.contact_bend))) {
    denoise_pipeline = Pipeline(kVDenoise);
  }
  if (contact) {
    contact_pipeline = Pipeline(plan.contact.diagnostic_car_map ? kVContactDiagnostic : kVContact);
  }
  // per-frame noise filtering: the noise moves only on a frame whose history pass runs (Varies). The pass cannot run while its pipeline is not made: this frame has no history for the contact image, and its noise holds. A
  // depth target with no stencil plane view is not a reason (the pass reads no vehicle then), nor is a first frame, a gap or a size change (the pass runs with its history off): noise_resolve.h ContactHistoryRuns.
  plan.contact_history = plan.contact_history && noise_resolve::ContactHistoryRuns(true, Pipeline(ms ? kVTemporalMs : kVTemporal) != nullptr);
  if ((extract ? !screen_->ChainReady(screen::extract::KindsFor(true, levels, false, false, ms, false)) : (!depth_pipeline || (levels && !mip_pipeline))) ||
      (screen_ao && (!main_pipeline || !temporal_pipeline)) ||
      (plan.apply && ((screen_ao && !plan.cheap) || (contact && !plan.contact_bend)) && !denoise_pipeline) || (contact && !contact_pipeline)) {
    return false;
  }
  plan.contact_history_keep = ContactHistoryKeep(plan);
  if (!EnsureImages(plan)) {
    if (!images_failed_logged_) {
      images_failed_logged_ = true;
      REXLOG_ERROR("[gpu] ao: the images could not be made: no occlusion while that lasts (asked "
                   "again every frame)");
    }
    return false;
  }
  // The bounce light test: its pipelines, the main view's colour target and its images. A frame
  // that cannot have it is the plain occlusion; with the test off its images go back.
  EdramTargets::Target* gi_colour = nullptr;
  uint32_t gi_colour_slot = kNoSlot;
  if (plan.gi.on) {
    if (PrepareGi(summary, list, plan, &gi_colour, &gi_colour_slot)) {
      gi_idle_frames_ = 0;
      if (plan.SharedGi()) {
        quarter_history_.valid = false;
        for (HostImage& image : history_) {
          if (image.texture) {
            passes_->ReleaseImage(image);
          }
        }
        if (weight_.texture) {
          passes_->ReleaseImage(weight_);
        }
      }
    } else {
      // This frame is the plain occlusion: its history is what EnsureImages left out for the test.
      plan.gi = GiPlan{};
      if (plan_rtao && rtao_->view_supported_) {
        plan.rtao.screen_pass = rtao::ScreenPassInPlay(rtao_->screen_, plan.rtao.on, rtao_->cabin_screen_);
      }
      if (gi_apply_) {
        gi_apply_->NoteSsgiRan(0.0f);  // the colour chain did not run after all: the probe field takes the frame's whole share
      }
      if (!EnsureImages(plan)) {
        return false;
      }
    }
  } else if (!gfx_preset::retain_scene_resources.load(std::memory_order_relaxed) && ++gi_idle_frames_ >= kGiReleaseAfterFrames) {
    // A frame without the bounce light (the map, a setting turned off): its images are kept for a while, so
    // that a visit to the map does not make them again.
    ReleaseGiImages();
  }
  if (screen_) {
    // Only world lights use the screen-space capture pair.
    screen_->WantLights(plan.gi.on && plan.gi.lights);
  }
  // The G-buffer's normal plane: whether this frame's passes read the normal image, and the images it needs. Without it every push below carries no slot and every pass
  // takes the depth's normal as it did.
  normals_ = NormalPlan{};
  {
    NormalPlan normals;
    // (The census's probe-only frame, which has no apply and no consumer, asks nothing of the plane.)
    const ao_gbuffer::Why why = plan.apply ? PlanNormals(summary, plan, &normals) : ao_gbuffer::Why::kNoNormalPlane;
    if (why == ao_gbuffer::Why::kUsed && !EnsureNormalImages(plan, normals)) {
      normals = NormalPlan{};
      if (!normal_images_failed_logged_) {
        normal_images_failed_logged_ = true;
        REXLOG_ERROR("[gpu] ao: the normal image could not be made: the passes take the depth's normals while that lasts (asked again every frame)");
      }
    }
    normals_ = normals;
    if (normals_.on) {
      normal_idle_frames_ = 0;
      ++normal_frames_;
    } else if (!gfx_preset::retain_scene_resources.load(std::memory_order_relaxed) && ++normal_idle_frames_ == ao_gbuffer::kReleaseAfterFrames) {
      ReleaseNormalImages();
    }
  }
  LightRaw light;
  uint32_t with_it = 0;
  const bool have_light = PickLight(&light, &with_it);
  if (!plan_rtao)
    UpdateLook();
  Push base;
  FillPush(&base, summary, plan, plan.contact.held_light ? &contact_map_light_ : (have_light ? &light : nullptr));
  const bool match_gi_samples = plan.gi.on && ssgi_cabin_samples_;
  // Tag the player's body and wheel proxies when this frame confirmed them,
  // so the under-car probe can distinguish those pixels from traffic.
  const uint32_t player_depth_id = car_frame_ ? car_frame_->PlayerDepthId() : 0u;
  const uint32_t player_depth_stencil_mask =
      car_frame_ && summary.stencil_slot != kNoSlot ? car_frame_->PlayerDepthStencilMask() : 0u;
  const bool player_depth_tagged = contact_pass::PlayerDepthTagReady(
      summary.stencil_slot != kNoSlot, player_depth_id, player_depth_stencil_mask);
  if ((contact || match_gi_samples) && car_frame_ && summary.stencil_slot != kNoSlot) {
    // Play and pause draws both collect a fresh CarFrame against their own stencil writes.
    const auto& car = car_frame_->Current();
    //
    // The stencil covers visible player-car body panels, including the hood.
    //
    plan.gi.cabin_id = match_gi_samples ? cabin_shadow::CabinPlayerId(CurrentRenderedCameraRig(), car.valid, car.player_id) : 0u;
    plan.cabin_player_id = contact ? cabin_shadow::CabinContactPlayerId(ContactCabinView(), car.valid, car.player_id) : 0u;
    if (plan.cabin_player_id != 0u) {
      plan.cabin_shadow_mode = cabin_shadow_mode_;
    }
    if (player_depth_stencil_mask != 0u &&
        (plan.gi.cabin_id != 0u || cabin_shadow::CabinSourceMode(plan.cabin_shadow_mode) != 0u ||
         plan.contact.under_vehicle > 0.0f)) {
      base.slots[3] = player_depth_stencil_mask;  // Depth tagging only; the depth push is discarded after resolve.
    }
  }
  if (normals_.on) {
    // The slot of the image each kind of pass reads (ao_gbuffer.h ContactReads, ApplyReads): the traced size one for the occlusion's and the bounce light's passes, the contact
    // shadows' own size one beside a half size occlusion, and for the apply the picture's size one where there is one (else it takes the depth's normal, as before).
    const bool split = plan.SplitContact() && NormalFullImage().texture;
    normals_.ao_slot = normals_.occlusion ? NormalImage().slot : 0u;
    normals_.contact_slot = ao_gbuffer::ContactReads(split) == ao_gbuffer::Which::kFull ? NormalFullImage().slot : NormalImage().slot;
    if (plan.SeparateContactDepth()) normals_.contact_slot = contact_normal_.slot;
    const ao_gbuffer::Which apply_reads = ao_gbuffer::ApplyReads(split, plan.low);
    normals_.apply_slot = apply_reads == ao_gbuffer::Which::kFull ? NormalFullImage().slot : (apply_reads == ao_gbuffer::Which::kAo ? NormalImage().slot : 0u);
  }
  normals_.depth_source_bits = plan.low && (plan.cheap || normals_.on || plan.rtao.on || plan.gi.cabin_id != 0u);
  // The bounce's a-trous passes: the setting's number at 720 lines, one more for each doubling of the image's height
  // (ssgi_stable.h), so that the filter reaches as much of the picture at 4K as at 720 lines.
  if (plan.SharedGi() && larecomp::settings::mcla_gpu_ao_stable.Get()) {
    plan.gi.atrous = uint32_t(ssgi_stable::AtrousIterations(int(plan.gi.atrous), plan.ao[1]));
  }

  // The depth plane is read as a texture by every pass and by the apply (after the resolve it is
  // already there: the call records a barrier only when it is elsewhere).
  edram_->Transition(list, depth_target, plume::RenderTextureLayout::SHADER_READ);

  stencil_slot_ = summary.stencil_slot;  // the contact image's history reads the vehicles' IDs from it
  stencil_ms_ = ms;
  Push push = base;
  const screen::extract::Frame chain = ExtractFrame(plan);
  // RT composition, vendor inputs and the bounce light keep their existing depth grid.
  const uint32_t grid = plan.rotating ? ao_rate::GridFlags(plan.phase) : 0u;
  Push depth_base = base;
  if (player_depth_stencil_mask != 0u) {
    depth_base.slots[3] = player_depth_stencil_mask;
  }
  depth_base.slots2[2] |= grid;
  if (extract) {
    // Step 2 of the frame's order (frame_order.h): the depth chain, recorded by the shared screen products (screen_extract.h): level 0 from the depth target and its stencil plane, the coarser levels, the
    // contact shadows' full size depth. At half size with the G-buffer's normals the pass also records which sample of each 2x2 block it took (normals_.depth_source_bits).
    screen_->RecordDepth(list, chain, depth_base, summary.stencil_slot, normals_.depth_source_bits, ms);
  } else {
    // The old path (mcla_gpu_screen_extract false): this class records the same passes into the same images, with its own pipelines.
    pass_timing_->Mark(list, "ao depth");
    push = depth_base;
    push.sizes[0] = float(plan.ao[0]);
    push.sizes[1] = float(plan.ao[1]);
    push.sizes[2] = float(plan.render[0]);
    push.sizes[3] = float(plan.render[1]);
    // The depth target's stencil plane (the vehicles' IDs): the pass marks the vehicles' pixels.
    push.slots[2] = summary.stencil_slot;
    // At half size with the G-buffer's normals the pass also records which sample of each 2x2 block it took (slots2.w; hlsl/ao_depth_ps.hlsl, ao_gbuffer_normal.hlsli).
    push.slots2[3] = normals_.depth_source_bits ? 1u : 0u;
    DrawPass(list, Depth(0), depth_pipeline, push);
    if (levels) {
      // The coarser levels.
      push.slots[2] = Depth(0).slot;
      push.sizes[0] = float(plan.level[0][0]);
      push.sizes[1] = float(plan.level[0][1]);
      push.sizes[2] = float(plan.ao[0]);
      push.sizes[3] = float(plan.ao[1]);
      DrawPass(list, Depth(1), mip_pipeline, push);
      push.slots[2] = Depth(1).slot;
      push.sizes[0] = float(plan.level[1][0]);
      push.sizes[1] = float(plan.level[1][1]);
      push.sizes[2] = float(plan.level[0][0]);
      push.sizes[3] = float(plan.level[0][1]);
      DrawPass(list, Depth(2), mip_pipeline, push);
    }
    if (plan.SplitContact()) {
      // The occlusion is traced at half size and the contact shadows keep the picture's: their march and filter read this full size
      // linear depth (the depth pass again, without the half size flag; the vehicle bit is in it as in level 0).
      pass_timing_->Mark(list, "ao contact depth");
      push = base;
      push.slots2[2] &= ~(1u << 16);
      push.slots[2] = summary.stencil_slot;
      push.sizes[0] = push.sizes[2] = float(plan.render[0]);
      push.sizes[1] = push.sizes[3] = float(plan.render[1]);
      DrawPass(list, DepthFull(), depth_pipeline, push);
    }
  }
  if (plan.SeparateContactDepth()) {
    const Push centred = screen::extract::ContactDepthPush(depth_base, chain, summary.stencil_slot, normals_.depth_source_bits);
    if (extract) {
      if (!screen_->RecordContactDepth(list, contact_depth_, centred, ms)) return false;
    } else {
      pass_timing_->Mark(list, "ao contact depth");
      DrawPass(list, contact_depth_, depth_pipeline, centred);
    }
  }
  base.slots[3] = 0u;
  capture_depth_tag_mask_ = vis::DepthTagMask(depth_base.slots[3] != 0, cabin_shadow::kCabinDepthBit);
  capture_depth_grid_ = vis::DepthGridFor(plan.SplitContact() || !plan.low, plan.rotating);
  capture_depth_phase_ = plan.phase;
  capture_depth_render_width_ = plan.render[0];
  capture_depth_render_height_ = plan.render[1];
  CaptureTermNow(list, vis::kDepth, VisualSource::Image(plan.SplitContact() ? &DepthFull() : &Depth(0)));
  if (normals_.on) {
    if (extract) {
      screen_->RecordNormals(list, chain, depth_base, NormalRecipeFor(normals_));
    } else {
      RecordNormals(list, plan, depth_base, normals_);
    }
    if (plan.SeparateContactDepth()) {
      Push centred = screen::extract::NormalPush(depth_base, chain, NormalRecipeFor(normals_), contact_depth_.slot);
      centred.slots2[2] &= ~ao_rate::kGrid;
      if (extract) {
        if (!screen_->RecordContactNormal(list, contact_normal_, centred, normals_.plane_samples > 1)) return false;
      } else {
        pass_timing_->Mark(list, "ao contact normals");
        DrawPass(list, contact_normal_, pipelines_[normals_.plane_samples > 1 ? kVNormalMs : kVNormal].get(), centred);
      }
    }
  }
  uint32_t gi_normal_slot = 0;
  if (plan.gi.on && gi_colour) {
    if (plan.gi.quarter) {
      gi_normal_slot = RecordGiGuides(list, summary, plan, base);
    }
    if (extract) {
      // The bounce light's colour chain (colour_pre, capped), recorded by the shared screen products too: the colour_pre step of frame_order.h's table.
      screen_->RecordColourPre(list, GiFrame(plan), base, *gi_colour, ColourRecipeFor(plan, base, *gi_colour, gi_colour_slot, gi_normal_slot));
    } else {
      // The old path: the capture is the shared screen products' (they keep the chain's images and count it made this frame: screen_shared.h CapturePre); the pass body, its pipelines and its
      // constants are this class's, so what is recorded, and where, is what it was.
      screen_->CapturePre([&] { RecordColourChain(list, plan, base, *gi_colour, gi_colour_slot); });
    }
  }

  // The ray traced occlusion and sun terms around the player's car and the cars beside it (car_rt_ao.h): one compute pass over the level 0 depth,
  // against this frame's top level structure (built before these passes: scene.cpp OnResolve calls CarRtScene::OnResolve first), into an image the
  // visibility pass (the plain one and the bounce light's) and the contact march read. Nothing recorded: they are as they were.
  CarRtAo::Result rt;
  const HostImage* rt_contact_image = nullptr;
  RtDenoise::VisibilityFrame visibility_motion;
  const bool denoise_visibility = RtDenoise::V2Enabled();
  if (denoise_visibility && ((rt_ao_ && rt_ao_->wanted()) || (city_shadow_ && city_shadow_->wanted() && contact))) {
    FrameCameraOut camera;
    FrameCameraNow(&camera, temporal::MainDepthSamples(summary.source_key));
    visibility_motion.motion_valid = camera.have_motion;
    std::copy_n(camera.motion, 12, visibility_motion.motion.begin());
  }
  rt_contact_slot_ = kNoSlot;
  // A dented player car: its traced structure is undamaged, so its own pixels take their own shadow from the car's map.
  const bool dent_skip = contact && !plan.contact.indoor && car_shadow_map_ &&
                         car_shadow_map::SkipOwnCarRays(car_shadow_map_->View().valid, car_shadow_map_->View().world_caster,
                                                        car_shadow_map_->View().dented);
  const auto record_car = [&](bool rtao_runs) {
    if (!rt_ao_ || !rt_ao_->wanted())
      return;
    CarRtAo::Inputs in;
    in.depth = &Depth(0);
    in.tan_x = base.lens[0];
    in.tan_y = base.lens[1];
    in.fade_end = base.extra[1];
    const bool blend_car = rtao_ && rtao_->blend_car_;
    // An RTAO frame records the car pass's SUN TERM only (the world trace sees the same triangles from every pixel); the A/B arm mcla_gpu_rtao_blend_car also keeps its occlusion,
    // which the screen-space pass (where it runs) and the compose (below, the car term) take the darker of.
    in.occlusion = car_rt_ao::OcclusionOn(plan.occlusion, rtao_runs, blend_car);
    in.compute_read = (rtao_runs && in.occlusion) || (contact && city_shadow_ && city_shadow_->wanted());
    in.contact = contact;
    in.cabin_sun = cabin_shadow::CabinTraceCarSun(plan.cabin_shadow_mode);
    in.dent_skip = dent_skip;
    in.ultra = plan.mode == Mode::kUltra;
    for (int i = 0; i < 3; ++i) {
      in.to_sun[i] = base.light[i];
    }
    // The traced occlusion's noise is the main pass's (the same frame shift, and the blue noise tile unless mcla_gpu_ao_blue_noise is off: hlsl/car_rt_ao_noise.hlsli), the frame number the scene's
    // while a scene runs, counting the frames a held scene stays on one number (scene_noise.h NoiseIndex).
    in.noise_code = ao_stable::NoiseCode(scene_noise::NoiseIndex(frame_), larecomp::settings::mcla_gpu_ao_stable.Get(), larecomp::settings::mcla_gpu_ao_blue_noise.Get());
    // The sun ray's sample moves every frame when something averages it: a temporal upscaler, or the contact image's own history, which the traced term goes through with the march. Else a fixed (blue) pattern, as the march's.
    in.sun_frame = noise_resolve::Varies(plan.upscaler, plan.contact_history || denoise_visibility) ? uint32_t(scene_noise::NoiseIndex(frame_) & 1023) : 0u;
    in.frame = frame_;
    in.denoise = visibility_motion;
    rt = rt_ao_->Record(list, in);
    if (rt.recorded && rt.contact) {
      rt_contact_slot_ = rt.slot;
      rt_contact_image = rt.image;
    }
  };
  record_car(plan.rtao.on);
  // Trace the sun's shadows from city geometry and cars into a contact mask (city_rt_shadow.h).
  // Combine with the car mask where present, keeping the darker result. The contact march then reads the combined mask.
  const bool film = city_shadow_ && city_shadow_->wanted() && CutscenePlaying();
  if (film && !larecomp::settings::mcla_gpu_city_rt_films.Get()) city_shadow_->StandAside();  // the game's own sun shadows light a film (city_rt_shadow_rules.h SunTraced)
  if (city_shadow_ && city_rt_shadow::SunTraced(city_shadow_->wanted(), contact, plan.contact.indoor, film,
                                                larecomp::settings::mcla_gpu_city_rt_films.Get())) {
    CityRtShadow::Inputs city_in;
    city_in.depth = &Depth(0);  // Depth(0) is the first image of the shared screen-space depth chain.
    city_in.tan_x = base.lens[0];
    city_in.tan_y = base.lens[1];
    for (int i = 0; i < 3; ++i) {
      city_in.to_sun[i] = base.light[i];
    }
    // Use the scene noise index when an upscaler, contact history or the visibility denoiser can resolve the noise. Otherwise keep the pattern fixed. Bit 29 selects the blue-noise tile
    // (mcla_gpu_ao_blue_noise, hlsl/city_rt_shadow_noise.hlsli). The alternative is gradient noise.
    city_in.sun_frame = (noise_resolve::Varies(plan.upscaler, plan.contact_history || denoise_visibility) ? uint32_t(scene_noise::NoiseIndex(frame_) & 1023) : 0u) | (larecomp::settings::mcla_gpu_ao_blue_noise.Get() ? ao_stable::kBlueNoiseFlag : 0u);
    city_in.car_slot = (rt.recorded && rt.contact) ? rt.raw_slot : CityRtShadow::kNoSlot;
    city_in.cabin_sun = plan.cabin_shadow_mode == cabin_shadow::kCabinOwnCar;
    city_in.dent_skip = dent_skip;
    city_in.frame = frame_;
    city_in.denoise = visibility_motion;
    city_in.camera = trigger_camera_valid_ ? &trigger_camera_ : nullptr;
    city_in.camera_cut = history_cut_;
    std::copy_n(frame_jitter_, 2, city_in.raster_jitter);
    std::copy_n(plan.render, 2, city_in.render_size);
    const CityRtShadow::Result city = city_shadow_->Record(list, city_in);
    if (city.recorded) {
      rt_contact_slot_ = city.slot;
      rt_contact_image = city.image;
    }
    if (city.receiver_range > kContactFadeEnd) {
      // CHECK: Read both ranges in the shadow coverage ledger during sector transitions.
      plan.contact.fade_end = city.receiver_range;
      plan.contact.fade_start = city_rt_shadow::CoverageFadeStart(city.receiver_range);
    }
  }

  if (plan.rtao.on) {
    rtao_in.depth = &Depth(0);
    rtao_in.normal_slot = normals_.occlusion ? normals_.ao_slot : kNoSlot;
    rtao_in.stencil_slot = summary.stencil_slot;
    rtao_in.stencil_sample = summary.host_sample;
    rtao_in.tan_x = base.lens[0];
    rtao_in.tan_y = base.lens[1];
    rtao_in.look_power = base.shape[0];
    rtao_in.look_floor = base.shape[1];
    rtao_in.car_reach = look_.car_reach;
    rtao_in.noise_index = scene_noise::NoiseIndex(frame_);
    rtao_in.noise_code = ao_stable::NoiseCode(rtao_in.noise_index, larecomp::settings::mcla_gpu_ao_stable.Get(),
                                               larecomp::settings::mcla_gpu_ao_blue_noise.Get());
    auto* shared_pipeline = rtao_->shared_ ? Pipeline(kVTemporalCheap) : nullptr;
    const bool shared = shared_pipeline && rtao_->EnsureSharedHistory();
    HistoryUse rt_history;
    rt_history.motion = temporal::Identity();
    bool rt_cut = false;
    const uint32_t rt_cap = shared ? std::min(rtao_denoise::ReadHistoryCap(), ao_rate::kMaxAge) : 1u;
    if (shared) {
      const bool camera = FrameMotion(&rt_history.motion, &rt_history.pose, &rt_cut);
      rt_history.on = rtao::KeepHistory(rtao_->shared_history_valid_,
          rtao_->shared_history_frame_ + 1 == frame_,
          rtao_->shared_configuration_ == rtao_->SharedConfiguration(rtao_in), camera,
          rt_cut || rt_cap < 2 || rt_cap != rtao_->shared_cap_ || rtao_->shared_cabin_screen_ != rtao_->cabin_screen_ ||
          rtao_->shared_mesh_epoch_ != rtao_->mesh_epoch_ ||
          std::abs(rtao_->shared_range_ - plan.rtao.range) > plan.rtao.reach);
      if (rt_history.on) {
        RecordVehicleTable(list, rt_history, &rtao_in.motion_slot, true);
        if (rtao_in.motion_slot != kNoSlot && vehicle_table_.texture) {
          list->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                         plume::RenderTextureBarrier(vehicle_table_.texture.get(), plume::RenderTextureLayout::SHADER_READ));
        }
        if (rtao_in.motion_slot != kNoSlot && rt_history.pose != Pose::kStill && rtao_->view_ == 0 &&
            rtao_->check_ == 0 && rtao_->rays_ == 0) {
          auto& history = rtao_->shared_history_[rtao_->shared_history_index_];
          if (history.texture) {
            list->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                           plume::RenderTextureBarrier(history.texture.get(), plume::RenderTextureLayout::SHADER_READ));
            rtao_in.history_slot = history.slot;
          }
        }
      }
    }
    RtAo::FilterInputs rtao_filter_in;
    rtao_filter_in.ours = !rtao_->raw_frame() && !shared && !rtao_in.paired_distance;
    rtao_filter_in.nrd = rtao_in.paired_distance;
    rtao_filter_in.nrd_camera = trigger_camera_valid_ ? &trigger_camera_ : nullptr;
    std::copy_n(frame_jitter_, 2, rtao_filter_in.jitter);
    if (rtao_filter_in.ours || rtao_filter_in.nrd) {
      FrameCameraNow(&rtao_filter_in.camera, temporal::MainDepthSamples(summary.source_key));
      HistoryUse motion;
      motion.on = FrameMotion(&motion.motion, &motion.pose, &rtao_filter_in.cut) && !rtao_filter_in.cut;
      if (motion.on) {
        uint32_t slot = kNoSlot;
        RecordVehicleTable(list, motion, &slot);
        if (VehicleTableNow(&rtao_filter_in.vehicles)) {
          rtao_filter_in.vehicle_table = &vehicle_table_;
          list->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                         plume::RenderTextureBarrier(vehicle_table_.texture.get(), plume::RenderTextureLayout::SHADER_READ));
        }
      }
    }
    // CHECK: the stencil plane shares the target's layout and is read at the compute stage here.
    const plume::RenderTextureBarrier trace_reads[] = {
        {depth_target.texture.get(), plume::RenderTextureLayout::SHADER_READ},
        {normals_.occlusion ? NormalImage().texture.get() : depth_target.texture.get(), plume::RenderTextureLayout::SHADER_READ},
    };
    list->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE, nullptr, 0, trace_reads, normals_.occlusion ? 2u : 1u);
    if (rtao_->RecordTrace(list, rtao_in)) {
      if (shared) {
        rtao_->CloseSpan(list);
        pass_timing_->Mark(list, "ao temporal (rtao)");
        auto& input = rtao_->shared_history_[rtao_->shared_history_index_];
        auto& output = rtao_->shared_history_[1u - rtao_->shared_history_index_];
        Push filter = base;
        filter.slots[0] = rtao_in.motion_slot;
        filter.slots[1] = rtao_->normal_.slot;
        filter.slots[2] = rtao_->signal_.slot;
        filter.slots[3] = rtao_->depth_[rtao_->parity_].slot;
        filter.slots2[0] = rt_history.on ? input.slot : filter.slots[3];
        filter.slots2[1] = rtao_->id_share_.slot;
        filter.slots2[2] = rtao::SharedFilterFlags(rt_history.on, trigger_pause_);
        filter.sizes[0] = filter.sizes[2] = float(output.width);
        filter.sizes[1] = filter.sizes[3] = float(output.height);
        filter.lens[2] = float(rt_cap);
        for (int k = 0; k < 4; ++k) {
          const double sign = k == 2 ? -1.0 : 1.0;
          filter.lin[k] = float(sign * rt_history.motion.m[k][0]);
          filter.shape[k] = float(sign * rt_history.motion.m[k][1]);
          filter.light[k] = float(-sign * rt_history.motion.m[k][2]);
        }
        filter.extra[0] = rtao_->previous_tan_[0];
        filter.extra[2] = rtao_->previous_tan_[1];
        const plume::RenderTextureBarrier guides[] = {
            {rtao_->signal_.texture.get(), plume::RenderTextureLayout::SHADER_READ},
            {rtao_->depth_[rtao_->parity_].texture.get(), plume::RenderTextureLayout::SHADER_READ},
            {rtao_->normal_.texture.get(), plume::RenderTextureLayout::SHADER_READ},
            {rtao_->id_share_.texture.get(), plume::RenderTextureLayout::SHADER_READ},
        };
        list->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE, guides, 4);
        // CHECK: typed UAV-to-pixel handoff and motion noise on both backends.
        DrawPass(list, output, shared_pipeline, filter);
        denoiser::Outcome shared_route;
        shared_route.owned = true;
        rtao_->TrackRoute(shared_route);
        rtao_->filtered_ = &output;
        rtao_->shared_history_index_ ^= 1u;
        rtao_->shared_history_valid_ = true;
        rtao_->shared_history_frame_ = frame_;
        rtao_->shared_mesh_epoch_ = rtao_->mesh_epoch_;
        rtao_->shared_cabin_screen_ = rtao_->cabin_screen_;
        rtao_->shared_range_ = plan.rtao.range;
        rtao_->shared_cap_ = rt_cap;
        rtao_->shared_configuration_ = rtao_->SharedConfiguration(rtao_in);
        std::copy_n(rtao_->tan_, 2, rtao_->previous_tan_);
        rtao_->previous_ours_ = false;
        list->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                       plume::RenderTextureBarrier(output.texture.get(), plume::RenderTextureLayout::SHADER_READ));
      } else {
        rtao_->shared_history_valid_ = false;
        rtao_->RecordFilter(list, rtao_filter_in);
      }
    }
    if (!plan.rtao.screen_pass) {
      NoteHistory(ChooseHistory(plan));
      history_valid_ = false;
    }
  }

  // The visibility image the apply pass reads for the occlusion's term (the depth image stands in
  // while the term is off: the apply pass does not read it then).
  uint32_t ao_slot = Depth(0).slot;
  // The test's images the debug views show: the bounce's history, and the bounce after the a-trous
  // filter (the history itself when there is no filtering).
  HostImage* gi_history = nullptr;
  HostImage* gi_bounce = nullptr;
  const HostImage* screen_term = nullptr;
  const auto record_visibility = [&] {
    const HistoryUse use = ChooseHistory(plan);
    NoteHistory(use);
    const uint32_t out_index = 1 - history_index_;
    HostImage* history_pair = plan.SharedGi() ? gi_hist_ : history_;
    HostImage& history_in = history_pair[history_index_];
    HostImage& history_out = history_pair[out_index];
    // The visibility from the chain.
    if (!plan.SharedGi() && larecomp::settings::mcla_gpu_ao_bitmask.Get() &&
        main_pipeline != pipelines_[kVMain3].get() && main_pipeline != pipelines_[kVMain2].get()) {
      pass_timing_->Mark(list, "ao bitmask visibility");
    } else {
      pass_timing_->Mark(list, plan.SharedGi() ? "ssgi visibility" : "ao visibility");
    }
    push = base;
    // The normal image's slot (0: none): in lin.y for the main pass (a number, as the traced image's in lin.x; the pass reads no projection row) and in slots2.w for the denoise passes
    // below (hlsl/ao_common.hlsli AoPush); the bounce light's push copy sets its own slots2.w after this.
    push.lin[1] = float(normals_.ao_slot);
    push.slots2[3] = normals_.ao_slot;
    push.slots[2] = Depth(0).slot;
    push.slots[3] = Depth(1).slot;
    push.slots2[0] = Depth(2).slot;
    push.sizes[0] = push.sizes[2] = float(plan.ao[0]);
    push.sizes[1] = push.sizes[3] = float(plan.ao[1]);
    // How far a car's samples reach on the road, as a share of the radius (extra.x, the sun's luma that the apply
    // reads and this pass does not; extra.w is the bounce light's far reach, set below).
    push.extra[0] = look_.car_reach;
    // The visibility thickness is independent of the bounce light's colour and strength.
    push.shape[2] = ao_visibility::kThickness;
    if (plan.cheap) {
      push.slots2[2] |= ao_rate::kFilter | grid;
      push.slots[0] = use.on && use.pose != Pose::kStill && temporal::MaxAbsDiff(use.motion, temporal::Identity()) <= 1e-6 ? history_in.slot : kNoSlot;
      push.slots[1] = uint32_t(scene_noise::NoiseIndex(frame_));
    }
    // The frame's shift of the noise: the phase of a lattice of 13 frames (ao_stable.h NoiseCode: its own slot, the
    // contact shadows' pass keeps the frame number base carries), or the first version's frame number.
    const bool use_blue_noise = larecomp::settings::mcla_gpu_ao_blue_noise.Get();
    push.slots2[1] = ao_stable::NoiseCode(scene_noise::NoiseIndex(frame_), larecomp::settings::mcla_gpu_ao_stable.Get(), use_blue_noise);
    // The traced occlusion (hlsl/ao_main_ps.hlsl THE TRACED TERM), for the plain pass and the bounce light's alike: flag bit 31 says so and lin.x carries the
    // image's bindless slot as a number (the depth pass's projection rows are not read by the main pass; every uint of the bounce light's push is taken).
    if (rt.recorded && rt.occlusion) {
      push.lin[0] = float(rt.slot);
      push.slots2[2] |= car_rt_ao::kMainFlag;
    }
    // The bounce light test's main pass is the same pass as a visibility bitmask: it reads the colour
    // chain too (slots.x, slots.y, slots2.w; the plain pass leaves them alone), the thickness and the
    // facing weight (shape.z, shape.w), and writes (visibility, bounce) into gi_, whose x channel the
    // first denoise pass below reads in place of raw_.
    HostImage* main_out = &raw_;
    if (plan.SharedGi()) {
      Push gi_push = push;
      gi_push.slots[0] = Colour(0).slot;
      gi_push.slots[1] = Colour(1).slot;
      gi_push.slots2[3] = Colour(2).slot;
      gi_push.lin[2] = plan.gi.cabin_id != 0u ? 1.0f : 0.0f;
      gi_push.lin[3] = larecomp::settings::mcla_gpu_ao_bitmask.Get() ? ao_visibility::kThickness : 0.0f;
      gi_push.shape[2] = plan.gi.thickness;
      gi_push.shape[3] = plan.gi.facing;
      // The far ring: its reach and its steps (hlsl/ao_main_ps.hlsl; none: the near samples only).
      const uint32_t far_steps = plan.gi.reach > 0.0f ? std::min(plan.gi.far_steps, ssgi_light::kFarStepsMax) : 0u;
      gi_push.extra[3] = far_steps != 0 ? plan.gi.reach : 0.0f;
      gi_push.slots2[2] = (gi_push.slots2[2] & ~kGiFarStepsMask) | ((far_steps << kGiFarStepsShift) & kGiFarStepsMask);
      if (larecomp::settings::mcla_gpu_ssgi_fast_gather.Get()) {
        gi_push.slots2[2] |= kGiFastGatherFlag;
      }
      // The pipeline with the slices, steps and ring steps this frame sends compiled in (FillPush sent the quality's; PrepareGi made it).
      if (passes_) {
        passes_->ActivateAliasedTarget(list, gi_);
      }
      DrawPass(list, gi_, MainGiPipeline(plan.gi), gi_push);
      main_out = &gi_;
    } else {
      passes_->ActivateAliasedTarget(list, raw_);
      DrawPass(list, raw_, main_pipeline, push);
    }
    push.lin[0] = base.lin[0];  // the denoise passes below take the push as it was
    push.slots2[2] &= ~car_rt_ao::kMainFlag;
    // The denoise: once with a history to average into, twice (the second pass back into the first
    // one's input image) without. It is never left out, whatever the quality or the upscaler.
    if (plan.SharedGi() || !plan.cheap) {
      pass_timing_->Mark(list, plan.SharedGi() ? "ssgi denoise" : "ao denoise");
    }
    push.slots[2] = main_out->slot;
    push.slots[3] = Depth(0).slot;
    HostImage* visibility = nullptr;
    if (plan.SharedGi()) {
      // The same blur over the four channels. The test's second pass (a frame with no history) goes into
      // the history's idle image: nothing reads it this frame before the accumulation writes the other.
      plume::RenderPipeline* denoise_gi = Pipeline(kVDenoiseGi);
      DrawPass(list, gi_dn_, denoise_gi, push);
      visibility = &gi_dn_;
      if (!use.on) {
        push.slots[2] = gi_dn_.slot;
        DrawPass(list, history_in, denoise_gi, push);
        visibility = &history_in;
      }
    } else if (plan.cheap) {
      visibility = main_out;
    } else {
      DrawPass(list, denoised_, denoise_pipeline, push);
      visibility = &denoised_;
      if (!use.on) {
        push.slots[2] = denoised_.slot;
        DrawPass(list, raw_, denoise_pipeline, push);
        visibility = &raw_;
      }
    }
    // The accumulation over frames: this frame's visibility with the history's into the other
    // history image, which is the next frame's history and what the apply reads.
    // The two R16G16_FLOAT history images are render targets and shader resources in turn
    // (DrawPass's barriers and first use clear); the pass also reads the stencil plane view of the
    // depth target (Texture2D<uint4> / Texture2DMS<uint4>) in the depth target's SHADER_READ
    // layout. The census line "history:" counts the frames that used a history against the resets
    // and where the camera's motion came from.
    pass_timing_->Mark(list, plan.SharedGi() ? "ssgi temporal" : "ao temporal");
    push = base;
    push.slots[1] = ao_gbuffer::PackHigh(base.slots[1], normals_.ao_slot);  // the host sample, and the normal image's slot in the high half
    push.slots[2] = visibility->slot;
    push.slots[3] = Depth(0).slot;
    // Without a history the slot is any readable image: the shader does not read it.
    push.slots2[0] = use.on ? history_in.slot : Depth(0).slot;
    if (plan.SharedGi()) {
      // The test's accumulation: the last frame's depth is the image the depth pass wrote then (slots2.y
      // carried the frame number, which this pass does not read), the weight the bounce's history keeps
      // (its own number of frames) and the width of its clip.
      push.slots2[1] = use.on ? DepthPrev().slot : Depth(0).slot;
      push.lens[2] =
          use.on ? float(1.0 - 1.0 / double(std::min(use.age + 2, plan.gi.history))) : 0.0f;
      push.lens[3] = plan.gi.clamp_width;
      push.slots2[2] |= (ssgi_stable::ClipHistoryCode(plan.gi.clip_history) << ssgi_stable::kClipHistoryShift) &
                        ssgi_stable::kClipHistoryMask;
    }
    push.slots2[2] |= use.on ? kHistoryFlag : 0u;
    const bool cars_moving = frame_ - vehicles_moved_frame_ <= kCarsMovedFrames;
    push.slots2[2] |= larecomp::settings::mcla_gpu_ao_uncovered_road.Get() && cars_moving ? 0u : kOldUncoveredRoadFlag;
    if (!plan.SharedGi() && larecomp::settings::aa_custom_cpu_perf.Get()) {
      push.slots2[2] |= 1u << 25;  // custom fixes: reuse recent moving-car stamp before re-probing
    }
    if (plan.cheap) {
      push.slots2[2] |= ao_rate::kFilter | grid | ((history_grid_ >> ao_rate::kPhaseShift) << ao_rate::kPreviousPhaseShift);
      push.lens[2] = float(std::min(use.cap, ao_rate::kMaxAge));
    }
    push.slots2[3] = summary.stencil_slot;
    // The vehicles' rows: the vehicle table is drawn first (the list is outside any pass here), and the
    // pause/map view's vehicle pixels take the camera's motion instead.
    // CHECK: that nothing moves by itself in the pause/map view (the cars there are still, as the
    // world is): a car that did move in a pause spell would be reprojected as still and fail the
    // plane, depth or clamp test (the wide blur, ghosts held to the clamp's margin). The census's
    // "vehicles" line and the summary line count the pause frames that had vehicle IDs.
    uint32_t vehicle_slot = kNoSlot;
    VehicleTableOut drawn_vehicles;
    uint32_t vehicle_rows;
    if ((plan.rtao.on || plan.gi.quarter) && use.on && VehicleTableNow(&drawn_vehicles)) {
      vehicle_slot = drawn_vehicles.slot;
      vehicle_rows = drawn_vehicles.ids;
    } else {
      vehicle_rows = RecordVehicleTable(list, use, &vehicle_slot);
    }
    push.slots[0] = vehicle_slot;
    push.slots2[2] |= trigger_pause_ ? kVehiclesAsWorldFlag : 0u;
    if (use.on) {
      // What the log says: the vehicle IDs the main view had written by now and how many had a row.
      const uint32_t ids_now = stencil_ids_ & ~1u & ((1u << temporal::kVehicleIds) - 1u);
      const uint32_t count_now = uint32_t(std::popcount(ids_now));
      VehicleCounts& v = vehicles_;
      if (trigger_pause_) {
        ++v.pause_frames;
        if (count_now != 0) {
          ++v.pause_with_ids;
          v.pause_max_ids = std::max(v.pause_max_ids, count_now);
        }
      } else {
        ++v.history_frames;
        if (count_now != 0) {
          ++v.frames_with_ids;
          v.ids_now += count_now;
          v.ids_with_row += uint32_t(std::popcount(ids_now & vehicle_rows));
        }
        if (vehicle_rows != 0) {
          ++v.table_frames;
          v.table_rows += uint32_t(std::popcount(vehicle_rows));
        }
      }
    }
    push.sizes[0] = float(plan.render[0]);
    push.sizes[1] = float(plan.render[1]);
    push.sizes[2] = float(plan.ao[0]);
    push.sizes[3] = float(plan.ao[1]);
    // The motion in this renderer's view space (x right, y up, z forward): the game's looks along
    // -z, so the matrix is S G S with S = diag(1, 1, -1, 1). The shader takes the columns as rows.
    const auto motion = [&use](int i, int j) {
      const double sign = ((i == 2) != (j == 2)) ? -1.0 : 1.0;
      return float(sign * use.motion.m[i][j]);
    };
    for (int k = 0; k < 4; ++k) {
      push.lin[k] = motion(k, 0);
      push.shape[k] = motion(k, 1);
      push.light[k] = motion(k, 2);
    }
    push.extra[0] = history_tan_[0];
    push.extra[2] = history_tan_[1];
    push.extra[3] = use.on ? float(1.0 - 1.0 / double(std::min(use.age + 2, use.cap))) : 0.0f;
    // Debug view 6 shows how much history each pixel kept: the pass runs once more into an image of
    // its own, so that the history that goes on to the next frame is the normal one whatever the
    // view.
    // The test's weight picture is also what its debug view 9 shows.
    plume::RenderPipeline* accumulate =
        plan.SharedGi() ? Pipeline(ms ? kVTemporalGiMs : kVTemporalGi) : temporal_pipeline;
    HostImage& weight_image = plan.SharedGi() ? gi_weight_ : weight_;
    if (plan.view == 6u || (plan.SharedGi() && plan.gi.view == 9u)) {
      push.slots2[2] = (push.slots2[2] & ~0xFFu) | 6u;
      DrawPass(list, weight_image, accumulate, push);
    }
    push.slots2[2] &= ~0xFFu;  // the frame's own run writes no debug picture
    DrawPass(list, history_out, accumulate, push);
    if (plan.SharedGi()) {
      // The a-trous filter of the bounce over the history, into the two images nothing needs now (the
      // denoised image and the history's idle one), each iteration reading the last one's output: the
      // history itself is never filtered.
      gi_history = &history_out;
      gi_bounce = &history_out;
      if (plan.gi.atrous != 0) {
        pass_timing_->Mark(list, "ssgi a-trous");
        plume::RenderPipeline* atrous = Pipeline(kVAtrous);
        HostImage* scratch[2] = {&gi_dn_, &history_in};
        //
        const bool fast_plane = larecomp::settings::mcla_gpu_ssgi_fast_filter_plane.Get();
        for (uint32_t i = 0; i < plan.gi.atrous; ++i) {
          Push filter = base;
          filter.slots2[3] = normals_.ao_slot;
          filter.slots2[2] &= ~0xFFu;
          if (fast_plane) {
            filter.slots2[2] |= kGiFastFilterPlaneFlag;
          }
          filter.slots[2] = gi_bounce->slot;
          filter.slots[3] = Depth(0).slot;
          filter.slots2[0] = 1u << i;  // the taps' distance in pixels
          filter.sizes[0] = filter.sizes[2] = float(plan.ao[0]);
          filter.sizes[1] = filter.sizes[3] = float(plan.ao[1]);
          HostImage& target = *scratch[i & 1];
          DrawPass(list, target, atrous, filter);
          gi_bounce = &target;
        }
      }
      if (use.on) {
        ++gi_history_runs_;
      }
    }
    history_index_ = out_index;
    history_valid_ = true;
    history_cut_ = false;
    history_frame_ = frame_;
    history_pause_ = trigger_pause_;
    history_size_[0] = plan.ao[0];
    history_size_[1] = plan.ao[1];
    history_tan_[0] = base.lens[0];
    history_tan_[1] = base.lens[1];
    // The test's bounce averages over more frames than the visibility does: its age runs on to its cap.
    history_age_ =
        use.on ? std::min(use.age + 1, plan.SharedGi() ? std::max(use.cap, plan.gi.history) : use.cap)
               : 0u;
    history_gi_ = plan.SharedGi();
    history_cheap_ = plan.cheap;
    history_grid_ = grid;
    history_rotated_ = grid != 0u;
    history_gi_cabin_id_ = plan.gi.cabin_id;
    screen_term = &(plan.view == 6u ? weight_image : history_out);
    ao_slot = screen_term->slot;
  };
  if (plan.occlusion && plan.rtao.screen_pass)
    record_visibility();
  uint32_t rtao_slot = kNoSlot;
  if (plan.rtao.on) {
    const HostImage* compose_screen = rtao_->screen_ == rtao::Screen::kOff ? nullptr : gi_bounce ? gi_bounce : screen_term;
    if (const HostImage* input = gi_bounce ? gi_bounce : compose_screen) {
      list->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                     plume::RenderTextureBarrier(input->texture.get(), plume::RenderTextureLayout::SHADER_READ));
    }
    const RtAo::ComposeInputs rtao_compose_in = {
        .plan_ao = {plan.ao[0], plan.ao[1]},
        .screen_term_slot = compose_screen ? compose_screen->slot : kNoSlot,
        .bounce_slot = gi_bounce ? gi_bounce->slot : kNoSlot,
        .power = rtao_in.look_power, .floor = rtao_in.look_floor, .view = rtao_->view_,
        .car_term_slot = rt.recorded && rt.occlusion && rtao_->blend_car_ ? rt.slot : kNoSlot,
    };
    rtao_slot = rtao_->RecordCompose(list, rtao_compose_in);
    if (rtao_slot != kNoSlot) {
      ao_slot = rtao_slot;
    } else if (!screen_term && rtao_->screen_ != rtao::Screen::kOff) {
      // Record() may fail to acquire the compose image after the trace already
      // succeeded. The Ultra passes were listed for the setting's fallback.
      plan.rtao.on = false;
      plan.rtao.screen_pass = true;
      main_pipeline = MainPipeline(!plan.cheap && plan.mode == Mode::kHigh);
      temporal_pipeline = Pipeline(temporal_variant);
      denoise_pipeline = plan.cheap ? nullptr : Pipeline(kVDenoise);
      if (main_pipeline && temporal_pipeline && (plan.cheap || denoise_pipeline) && EnsureImages(plan)) {
        const uint32_t city_sun = rt_contact_slot_;
        const HostImage* city_image = rt_contact_image;
        record_car(false);
        if (city_sun != kNoSlot) {
          rt_contact_slot_ = city_sun;
          rt_contact_image = city_image;
        }
        record_visibility();
      }
    }
  }
  if (plan.gi.on && plan.gi.quarter) {
    //
    const HistoryUse use = ChooseQuarterHistory(plan);
    uint32_t vehicle_slot = kNoSlot;
    VehicleTableOut vehicles;
    if (use.on && VehicleTableNow(&vehicles)) {
      vehicle_slot = vehicles.slot;
    } else {
      RecordVehicleTable(list, use, &vehicle_slot);
    }
    RecordQuarterGi(list, plan, base, summary.stencil_slot, ms, gi_normal_slot, vehicle_slot, gi_history, gi_bounce);
    if (screen_ && gi_bounce) {
      screen_->SetQuarterLightGuide(gi_depth_[quarter_history_.index].slot, summary.host_sample);
    }
  }
  const bool screen_disabled = plan_rtao && rtao_->view_supported_ && rtao_->screen_ == rtao::Screen::kOff;
  const bool has_ao_term = plan.occlusion && (rtao_slot != kNoSlot || (screen_term && !screen_disabled));
  uint32_t body_shadow_slot = kNoSlot;
  if (plan.body_shadow && rt.recorded && rt.contact && rt.slot != kNoSlot && rtao_scene_ &&
      !plan.contact.indoor && plan.view == 0u && plan.gi.view == 0u && plan.gi.apply_view == 0u) {
    float inverse[16];
    if (TriggerViewInverse(temporal::MainDepthSamples(summary.source_key), inverse)) {
      temporal::Mat4 camera;
      for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) camera.m[r][c] = inverse[r * 4 + c];
      }
      double sun[3]{};
      if (have_light && base.extra[0] > 0.0f) SunDirection(sun);
      uint32_t material = kNoSlot;
      if (gbuffer_ && summary.source) {
        const auto& frame = gbuffer_->frame();
        // The attachment can have padded rows beyond the displayed viewport.
        if (frame.Has(gbuffer::kPlaneMaterial) && frame.CoversPicture(plan.render[0], plan.render[1]) &&
            frame.host_samples == summary.source->host_samples && frame.sample0 == summary.host_sample) {
          material = frame.slot[gbuffer::kPlaneMaterial];
        }
      }
      body_shadow_slot = body_shadow_.Record(*device_, *passes_, *upload_, *pass_timing_, *list, frames_->slot(),
          base, camera, {float(sun[0]), float(sun[1]), float(sun[2])}, summary.stencil_slot, material,
          rtao_scene_->View(), rt.slot, rtao_slot != kNoSlot ? rtao_->plan_.range : 0.0f,
          plan.render[0], plan.render[1], ms);
    }
  }
  // Contact composition uses the Bend mask or the legacy march and filter, into scratch images the occlusion has finished with.
  uint32_t contact_slot = kNoSlot;
  uint32_t mask_slot = kNoSlot;
  if (contact) {
    // The game's sun shadow mask is found first: with mcla_gpu_contact_shadows_fast the march leaves out the pixels
    // under it that the apply cannot use (RecordContact). The apply gets the very same slot.
    const uint32_t contact_mask = plan.contact.indoor ? kNoSlot : FindMaskSlot(list);
    if (rt_contact_slot_ != kNoSlot) CaptureTermNow(list, vis::kShadowRtSun, VisualSource::Image(rt_contact_image));
    if (body_shadow_slot != kNoSlot) CaptureTermNow(list, vis::kShadowCar, VisualSource::Image(body_shadow_.Image()));
    const auto contact_source = RecordContact(list, plan, base, contact_mask, body_shadow_slot, player_depth_tagged);
    if (contact_source.image && contact_source.image->slot != kNoSlot) {
      contact_slot = contact_source.image->slot;
      mask_slot = contact_mask;
      if (CaptureTermNow(list, vis::kShadowContact, VisualSource::Image(contact_source.image))) {
        capture_contact_stage_ = contact_source.stage;
        capture_contact_sampling_ = contact_source.sampling;
      }
    }
  }
  if (mask_slot == kNoSlot && plan.gi.apply && !menu_world::GarageFxRuns(trigger_world_, pause_fx_)) {
    mask_slot = FindMaskSlot(list);  // the bounce light's albedo estimate takes the sun's shadow into account
  }
  if (mask_slot == kNoSlot && body_shadow_slot != kNoSlot) mask_slot = FindMaskSlot(list);
  const bool contact_applied = contact_slot != kNoSlot;
  // The game's car sun image, for the apply's vehicle pixels (contact_trace.h "a car's own sun visibility"): the image's slot and the lookup that takes a
  // view-space point to its place in it. A frame without the image (night, rain, 6 h, 18 h), without a pose or with the setting at 0 leaves
  // kNoSlot, and a vehicle's pixel takes a sun visibility of 1.
  uint32_t material_code = 0;
  if (plan.apply && plan.gi.apply && gi_bounce && gbuffer_ != nullptr && pbr_screen::Enabled()) {
    const auto& frame = gbuffer_->frame();
    if (frame.Has(gbuffer::kPlaneMaterial) && frame.CoversPicture(plan.render[0], plan.render[1]) &&
        summary.source != nullptr && frame.host_samples == summary.source->host_samples && frame.sample0 == summary.host_sample &&
        frame.slot[gbuffer::kPlaneMaterial] < kBindlessTextureCount) {
      material_code = frame.slot[gbuffer::kPlaneMaterial] + 1u;
    }
  }
  uint32_t car_sun_slot = kNoSlot;
  uint32_t car_sun_lookup_slot = kNoSlot;
  float lookup_columns[12] = {};
  if (plan.apply && (contact_applied || plan.gi.apply) && !menu_world::GarageFxRuns(trigger_world_, pause_fx_) &&
      larecomp::settings::mcla_gpu_contact_shadows_car_sun.Get() != 0) {
    car_sun_slot = FindCarSunSlot();
    if (car_sun_slot != kNoSlot && !CarSunLookupColumns(lookup_columns)) car_sun_slot = kNoSlot;
  }
  // The direct read shares the car sun lookup's camera axes, which come from the trigger camera: without a valid one they are not the normal pass's.
  const bool direct = ao_gbuffer::DirectApply(contact_applied, normals_.on, normals_.pause_fx, ao_gbuffer::ApplyReads(plan.SplitContact(), plan.low)) &&
                      (car_sun_slot == kNoSlot || trigger_camera_valid_);
  contact_lamps::Set lamps;
  if (plan.apply && contact_applied && plan.contact.strength > 0.0f && !plan.contact.indoor && trigger_camera_valid_) {
    lamps = GatherContactLamps();
  }
  if (direct || car_sun_slot != kNoSlot || lamps.count != 0) {
    // The bounce light reads this only under kApplyMaterialFlag; the direct normal read takes it for a character's blend.
    lookup_columns[8] = float(material_code != 0u || !direct ? material_code : normals_.material_code);
    if (direct) {
      // The car sun lookup already carries the camera's world X and Z axes in view space.
      // Without the sun image, supply them from the normal pass instead.
      const auto& rows = normals_.rows;
      if (car_sun_slot == kNoSlot) {
        for (int i : {0, 2}) {
          lookup_columns[2 * i] = rows.x[i];
          lookup_columns[2 * i + 1] = rows.y[i];
          lookup_columns[2 * i + 2] = rows.z[i];
        }
      }
      lookup_columns[9] = float(normals_.plane_slot);
      lookup_columns[10] = normals_.agree_cos;
      // Include handedness for reflected views.
      const auto* a = lookup_columns;
      const auto* b = lookup_columns + 4;
      const float sign = (a[1]*b[2] - a[2]*b[1])*rows.x[1] + (a[2]*b[0] - a[0]*b[2])*rows.y[1] +
                         (a[0]*b[1] - a[1]*b[0])*rows.z[1];
      lookup_columns[11] = sign < 0 ? -1.0f : 1.0f;
    }
    car_sun_lookup_slot = RecordCarSunLookup(list, lookup_columns, lamps);
    if (car_sun_lookup_slot == kNoSlot) {
      car_sun_slot = kNoSlot;
      lamps.count = 0;
    }
  }
  bool applied = false;
  if (plan.apply) {
    // The apply into the scene colour: the occlusion's term and the contact shadows' in one factor.
    push = base;
    push.slots[2] = ao_slot;
    push.slots[3] = ao_gbuffer::PackHigh(Depth(0).slot, normals_.apply_slot);  // slots.w: the depth image's slot; the high half is the normal image's slot, 0x8000 | the lookup's slot to read the plane itself, or 0 (depth normal)
    static_assert(kBindlessTextureCount <= 0x8000u);
    if (direct && car_sun_lookup_slot != kNoSlot)
      push.slots[3] = ao_gbuffer::PackHigh(Depth(0).slot, 0x8000u | car_sun_lookup_slot);
    if (normals_.on && !normals_.occlusion) push.slots[3] |= ao_gbuffer::kApplyBounceDepthNormalFlag;
    // The apply's slots.x and slots.y: the depth plane's slot and the host sample as the base push has them, and in their high halves the car sun
    // image's slot and its lookup's (hlsl/ao_apply_ps.hlsl ApplyLoadStored).
    push.slots[0] = base.slots[0] & 0xFFFFu;
    push.slots[1] = base.slots[1] & 0xFFu;
    if (car_sun_slot != kNoSlot) {
      push.slots[0] |= car_sun_slot << kCarSunSlotShift;
      push.slots[1] |= kCarSunOnFlag | (car_sun_lookup_slot << kCarSunSlotShift);
    }
    if (material_code != 0u) {
      push.slots[1] |= ao_gbuffer::kApplyMaterialFlag;
      if (car_sun_slot == kNoSlot) push.slots[1] = ao_gbuffer::PackHigh(push.slots[1], material_code);
    }
    // With lamps the high half is the lookup's slot whatever else it is for; the material code is in its texel (2, 0).
    if (lamps.count != 0 && car_sun_slot == kNoSlot) push.slots[1] = ao_gbuffer::PackHigh(push.slots[1] & 0xFFFFu, car_sun_lookup_slot);
    push.sizes[0] = float(plan.render[0]);
    push.sizes[1] = float(plan.render[1]);
    push.sizes[2] = float(plan.ao[0]);
    push.sizes[3] = float(plan.ao[1]);
    // The paint power's code (ao_paint.h, hlsl/ao_apply_ps.hlsl AoPaintPower), over the denoise's radius bits which this pass does not read.
    push.slots2[2] = (push.slots2[2] & ~ao_paint::kCodeMask) | (look_.paint_code << ao_paint::kCodeShift);
    // The contact filter's flag (bit 25) tells the apply that slots2.x is the march's own image and that it does the
    // 3x3 filter itself (mcla_gpu_contact_shadows_fast); without it the image is the denoise pass's output.
    push.slots2[2] |= (has_ao_term ? kApplyOcclusionFlag : 0u) |
                      (contact_applied ? kApplyContactFlag : 0u) |
                      (contact_applied && plan.ContactFilterInApply() ? kContactFilterFlag : 0u) |
                      (mask_slot != kNoSlot ? kApplyMaskFlag : 0u);
    push.slots2[0] = contact_applied ? contact_slot : 0u;
    push.slots2[3] = mask_slot != kNoSlot ? mask_slot : 0u;
    if (contact_applied && plan.cabin_shadow_mode == cabin_shadow::kCabinFill) {
      push.slots[1] |= plan.cabin_player_id << cabin_shadow::kCabinApplyIdShift;
      push.slots2[3] |= summary.stencil_slot << 16;
    }
    // slots2.y: the bounce colour slot (low 16 bits) and a separate contact depth, full-size or centred half-size (high 16 bits).
    push.slots2[1] = 0u;
    if (contact_applied && plan.SplitContact()) {
      push.slots2[2] |= kApplyContactFullFlag;
      push.slots2[1] = DepthFull().slot << kApplyHighSlotShift;
    } else if (contact_applied && plan.SeparateContactDepth()) {
      push.slots2[1] = contact_depth_.slot << kApplyHighSlotShift;
    }
    push.lens[2] = plan.contact.fade_start;
    push.lens[3] = plan.contact.fade_end;
    // shape.w of the apply is the lights' colours (hlsl/ao_apply_ps.hlsl SunShareRgb; the distance fade's start is half of extra.y): grey where the contact shadows are not planned.
    push.shape[3] = std::bit_cast<float>(((contact_applied && plan.contact.light_chroma != 0u) ? plan.contact.light_chroma : contact_trace::kNeutralChroma) |
                                         (lamps.count != 0 ? contact_lamps::kApplyLampsBit : 0u));
    push.shape[0] = plan.contact.mask_gain;
    push.extra[3] = plan.contact.strength;
    // The active apply packs the box visibility slot and the AO's direct-light share in one lane.
    if (body_shadow_slot != kNoSlot && plan.gi.view == 0u && plan.gi.apply_view == 0u) {
      const uint32_t direct = uint32_t(std::clamp(push.extra[2], 0.0f, 1.0f) * 65535.0f + 0.5f);
      push.extra[2] = std::bit_cast<float>(0x80000000u | (body_shadow_slot << 16) | direct);
    }
    if (plan.cheap && rtao_slot == kNoSlot) {
      // CHECK: AO stream FLIP on moving poles, kerbs, tyres and cockpit trim.
      push.slots2[2] |= ao_rate::kThinApply | grid;
    }
    if (plan.gi.apply && gi_bounce) {
      // The bounce light's apply (hlsl/ao_apply_ps.hlsl, AO_GI): the filtered image holds the visibility
      // (x, as the history kept it) and the bounce, the colour chain's level 0 the pixel's own colour (and
      // whether it is a source of light); the strength rides in shape.y, the gain limit in the flags' bits 8-15 and
      // the cap (the ceiling) in bits 26-31.
      if (plan.gi.quarter) {
        push.slots[1] |= ssgi_level::kQuarterApplyFlag;
        push.slots[2] = ao_gbuffer::PackHigh(ao_slot, gi_bounce->slot);
        push.slots2[0] = ao_gbuffer::PackHigh(push.slots2[0], gi_depth_[quarter_history_.index].slot);
        push.slots2[3] = ao_gbuffer::PackHigh(push.slots2[3], summary.stencil_slot & 0xFFFFu);
      } else {
        push.slots[2] = rtao_slot != kNoSlot ? rtao_slot : gi_bounce->slot;
      }
      push.slots2[1] |= Colour(0).slot;
      push.shape[1] = plan.gi.strength;
      push.slots2[2] = (push.slots2[2] & ~(ssgi_light::kLimitMask | ssgi_light::kCapMask)) |
                       ((ssgi_light::LimitCode(plan.gi.limit) << ssgi_light::kLimitShift) & ssgi_light::kLimitMask) |
                       ((ssgi_light::CapCode(plan.gi.cap) << ssgi_light::kCapShift) & ssgi_light::kCapMask);
      if (plan.gi.apply_view != 0) {
        push.slots2[2] = (push.slots2[2] & ~0xFFu) | (kGiApplyViewBase + plan.gi.apply_view);
      }
    }
    if (plan.gi.on && plan.gi.view != 0 && gi_history && gi_bounce) {
      // The test's debug picture in place of the apply: an image of the test over the colour target
      // (hlsl/ao_color_ps.hlsl pass 2): 1 the bounce, 2-4 the chain's levels, 5 the bounce cleaned,
      // 6 the visibility.
      const uint32_t v = plan.gi.view;
      const HostImage& shown = (v >= 2 && v <= 4) ? Colour(v - 2)
                               : v == 7           ? *gi_history
                               : v == 8           ? *gi_bounce
                               : v == 9           ? gi_weight_
                               : v == 6 && plan.gi.quarter && screen_term ? *screen_term
                                                  : gi_;
      push = base;
      push.slots[2] = shown.slot;
      push.sizes[0] = float(plan.render[0]);
      push.sizes[1] = float(plan.render[1]);
      push.sizes[2] = float(shown.width);
      push.sizes[3] = float(shown.height);
      push.slots2[2] = (v == 1 || v == 7 || v == 8) ? kGiViewBounce
                       : v == 5                      ? kGiViewBounceMean
                       : (v == 6 || v == 9)          ? kGiViewGrey
                                                     : kGiViewRgb;
      // The weight is shown at full white for 1 (the other pictures at 0.3 of their value).
      push.shape[0] = plan.gi.view_gain * (v == 9 ? 1.0f / kGiViewScale : 1.0f);
    }
    if (!contact && body_shadow_slot != kNoSlot && plan.gi.view == 0u && plan.gi.apply_view == 0u) {
      CaptureTermNow(list, vis::kShadowCar, VisualSource::Image(body_shadow_.Image()));
    }
    applied = RecordApply(list, summary, plan, push);
    body_shadow_.Applied(applied && body_shadow_slot != kNoSlot && plan.gi.view == 0u && plan.gi.apply_view == 0u);
    applied_this_frame_ = applied;
    // What the probe field's apply reads of this occlusion (FrameOcclusionNow): the image whose x channel is the denoised visibility (the bounce light's own when it ran, else the plain
    // occlusion's), at the traced size.
    occlusion_view_ = OcclusionView{};
    if (applied && plan.view == 0u && plan.gi.view == 0u && plan.gi.apply_view == 0u) {  // not under one of the occlusion's own debug pictures
      occlusion_view_.valid = true;
      occlusion_view_.has_visibility = has_ao_term;
      occlusion_view_.visibility_slot = rtao_slot != kNoSlot ? rtao_slot : (plan.SharedGi() && plan.gi.apply && gi_bounce) ? gi_bounce->slot : ao_slot;
      occlusion_view_.traced[0] = plan.ao[0];
      occlusion_view_.traced[1] = plan.ao[1];
      occlusion_view_.render[0] = plan.render[0];
      occlusion_view_.render[1] = plan.render[1];
      occlusion_view_.low = plan.low;
      occlusion_view_.strength = look_.strength;
      occlusion_view_.fade_end = push.extra[1];
      occlusion_view_.paint_power = ao_paint::PowerOf(look_.paint_code);
      capture_ao_ = !has_ao_term ? nullptr
                    : rtao_slot != kNoSlot && rtao_ ? rtao_->ComposedImage(rtao_slot)
                    : plan.SharedGi() && plan.gi.apply && gi_bounce ? gi_bounce : screen_term;
      capture_bounce_ = plan.gi.apply && gi_bounce
                            ? (plan.SharedGi() && rtao_slot != kNoSlot && rtao_ ? rtao_->ComposedImage(rtao_slot) : gi_bounce)
                            : nullptr;
    }
  }
  if (plan.gi.on) {
    if (gi_runs_ == 0 && !plan.gi.quarter) {
      REXLOG_INFO("[gpu] ssgi: the first frame of the bounce light test: the colour chain {}x{} and "
                  "two coarser levels (RGBA16F) from the {}-sample main colour target, the "
                  "visibility bitmask in place of the GTAO horizons ({}), thickness {:.2f} ({}), a "
                  "sample's radiance capped at {:.2f} x (ambient + sun) and at least {:.2f}, facing "
                  "weight {:.2f}, debug view {}, {:.1f} MiB held by all the occlusion's images",
                  plan.ao[0], plan.ao[1], depth_target.host_samples, ModeName(plan.mode),
                  plan.gi.thickness, plan.gi.thickness > 0.0f ? "a slab" : "a solid", plan.gi.cap,
                  kGiCapFloor, plan.gi.facing, plan.gi.view, double(HeldBytes()) / (1024.0 * 1024.0));
      REXLOG_INFO("[gpu] ssgi: the bounce has its own history and denoise: the occlusion's 3x3 blur over "
                  "the four channels, an accumulation over frames (RGBA16F history, the last frame's depth "
                  "in an R32_FLOAT image of its own; the same camera motion, vehicle rows and tests as the "
                  "occlusion's history; the bounce over {} frames at most, its history clipped to {:.2f} "
                  "deviations of this frame's 3x3 neighbourhood, {:.0f}% of its own value wider on each side) "
                  "and {} a-trous iteration(s) of the history's copy at {} lines (the picture's bounce comes from "
                  "it; the history is never filtered; ssgi_stable.h, mcla_gpu_ao_stable). "
                  "The occlusion's own RG16F history is not made while the test is on; the visibility "
                  "comes from the x channel of the new history (reported once)",
                  plan.gi.history, plan.gi.clamp_width, 100.0 * double(plan.gi.clip_history), plan.gi.atrous,
                  plan.ao[1]);
    }
    if (plan.gi.apply && !plan.gi.quarter && !gi_apply_logged_) {
      gi_apply_logged_ = true;
      REXLOG_INFO("[gpu] ssgi: the bounce light is added to the picture ({} from {}): {} slices and {} steps "
                  "at {}x{} for the {}x{} picture, plus {} far ring step(s) a side out to {:.1f} m, strength "
                  "{:.2f}, gain limit {:.2f}, cap {:.2f} x the frame's light, near search radius x{:.2f} of "
                  "the occlusion's; the sun's shadow mask {} (without it the albedo estimate takes the sun as "
                  "unshadowed); the pause menu's and the map's world runs the plain occlusion",
                  ModeName(plan.gi.mode), plan.gi.test ? "the debug override mcla_gpu_ssgi_test" : "mcla_gpu_ssgi",
                  plan.gi.fewer ? 2 : 3, plan.gi.fewer ? 2 : 3, plan.ao[0],
                  plan.ao[1], plan.render[0], plan.render[1], plan.gi.reach > 0.0f ? plan.gi.far_steps : 0u,
                  plan.gi.reach, plan.gi.strength, plan.gi.limit, plan.gi.cap, plan.gi.radius,
                  mask_slot != kNoSlot ? "found" : "not found in this frame");
    }
    ++gi_runs_;
  }
  if (contact_applied) {
    contact_mask_ = mask_slot != kNoSlot;
    ++(car_sun_slot != kNoSlot ? car_sun_frames_ : car_sun_none_frames_);
    if (car_sun_slot != kNoSlot && !car_sun_logged_) {
      car_sun_logged_ = true;
      REXLOG_INFO("[gpu] contact shadows: a vehicle's pixel takes the sun's visibility from the game's car sun image ({}x{} texels at page {:#x}, the 256 m "
                  "top-down image every car shader reads; the lookup from {} pose; mcla_gpu_contact_shadows_car_sun 1, view 6 shows it): a car in a "
                  "building's shade gets no sun contact shadow; a frame without the image takes 1 (reported once)",
                  car_sun_key_.width, car_sun_key_.height, car_sun_key_.base_page << 12,
                  "the frame's own");
    }
    if (contact_runs_ == 0) {
      if (city_shadow_ && city_shadow_->wanted()) {
        REXLOG_INFO("[gpu] contact shadows: the ray-traced city sun replaces the screen-space march");
      } else if (plan.contact_bend) {
        REXLOG_INFO("[gpu] contact shadows: Bend at {}x{}, {} samples, strength {:.2f}",
                    plan.contact_size[0], plan.contact_size[1],
                    contact_bend::Samples(plan.render[1], plan.contact.mode == Mode::kUltra), plan.contact.strength);
      } else {
        REXLOG_INFO("[gpu] contact shadows: the first frame: {} at {}x{} (images {}x{}), {} steps over "
                    "{:.2f} m (thickness {:.2f} m, full over the first {:.0f}% of the ray), strength "
                    "{:.2f}, the game's shadow mask {} (the sun's visibility is 1 where it is not "
                    "found), {}",
                    ModeName(plan.contact.mode), plan.render[0], plan.render[1], plan.contact_size[0],
                    plan.contact_size[1], plan.contact.steps, plan.contact.length, plan.contact.thickness,
                    100.0f * plan.contact.end_fade_start, plan.contact.strength,
                    contact_mask_ ? "found" : "not found",
                    plan.occlusion ? "with the occlusion" : "without the occlusion");
      }
      const contact_trace::Vec3 up = contact_trace::UpInView(trigger_camera_.view.m);
      REXLOG_INFO("[gpu] contact shadows: the ground under a car {} (strength {:.2f}, "
                  "the world's up in view space {:+.2f} {:+.2f} {:+.2f}, "
                  "the cars' pixels from the depth pass's vehicle bit; it excludes the tagged player and "
                  "fades around the traffic cutoff {:.1f} m from the camera)",
                  plan.contact.under_vehicle > 0.0f && contact_trace::Dot(up, up) > 0.5f ? "is shadowed"
                                                                                           : "is as it was",
                  plan.contact.under_vehicle, up.x, up.y, up.z,
                  plan.contact.under_vehicle_stand_aside);
      REXLOG_INFO("[gpu] contact shadows: player depth tag {} (body ID {}, stencil mask {:#010x})",
                  player_depth_tagged ? "ready" : "not ready", player_depth_id, player_depth_stencil_mask);
    }
    const uint32_t cost_mode = (plan.contact.fast ? 1u : 0u) | (plan.ContactFilterInApply() ? 2u : 0u);
    if (!plan.contact_bend && !(city_shadow_ && city_shadow_->wanted()) &&
        (contact_cost_logged_[0] != plan.contact_size[0] || contact_cost_logged_[1] != plan.contact_size[1] ||
         contact_cost_logged_[2] != plan.contact.steps || contact_cost_logged_[3] != cost_mode)) {
      // The cost model (contact_trace.h CostModel), once per size, step count and lever state: the march
      // reads the depth `steps` times a pixel of the images, the filter is one 3x3 pass. The numbers are the
      // RTX 5080's measured at 3840x2160 and scale with the pixels and the steps; the first version's two
      // filter passes are shown for comparison, and with mcla_gpu_contact_shadows_fast on the model of the
      // cheaper path (not measured) next to the plain one.
      contact_cost_logged_[0] = plan.contact_size[0];
      contact_cost_logged_[1] = plan.contact_size[1];
      contact_cost_logged_[2] = plan.contact.steps;
      contact_cost_logged_[3] = cost_mode;
      const contact_trace::Cost plain =
          contact_trace::CostModel(plan.contact_size[0], plan.contact_size[1], plan.contact.steps, 1, true);
      const contact_trace::Cost before =
          contact_trace::CostModel(plan.contact_size[0], plan.contact_size[1], plan.contact.steps, 2, false);
      REXLOG_INFO("[gpu] contact shadows: cost model for {}x{} ({:.2f} megapixels, {}): the march "
                  "reads the depth {:.1f} million times ({:.3f} ms) and one filter pass runs over "
                  "all of it ({:.3f} ms), {:.3f} ms in all on an RTX 5080 (the first version, two "
                  "plain filter passes: {:.3f} ms); the images are the render size: a higher "
                  "render scale traces more pixels, so the edges stay as sharp in pixels",
                  plan.contact_size[0], plan.contact_size[1], plain.megapixels,
                  plan.contact_size[0] < plan.render[0] ? "half the render size"
                                                        : (plan.low ? "the render size, beside an occlusion traced at half size"
                                                                    : "the render size"),
                  plain.mega_steps, plain.march_ms, plain.filter_ms, plain.total_ms, before.total_ms);
      if (plan.contact.fast) {
        const contact_trace::Cost fast = contact_trace::CostModelFast(plan.contact_size[0], plan.contact_size[1], plan.contact.steps, true);
        const bool adaptive = contact_trace::AdaptiveOnAt(plan.contact_size[1]);
        REXLOG_INFO("[gpu] contact shadows: the cheaper path is on (mcla_gpu_contact_shadows_fast): {}, {}: model {:.3f} ms in all ({:.3f} + {:.3f}) "
                    "against {:.3f} ms with it off; not measured",
                    adaptive ? std::format("the march keeps {:.0f}% of the steps on average (a ray that is short on the screen needs fewer; the "
                                           "model's street average for this size)",
                                           100.0 * contact_trace::AdaptiveStepShare(plan.contact_size[1]))
                             : std::string("the march keeps every step (the adaptive count is used up to 1080 lines of picture)"),
                    plan.ContactFilterInApply() ? "the filter is done inside the apply pass (no pass, no target write)"
                                                : "the filter pass stays (the passes run at half the picture's size)",
                    fast.total_ms, fast.march_ms, fast.filter_ms, plain.total_ms);
        if (plan.ContactFilterInApply()) {
          // The skip under the game's own shadow (a frame that has the mask; the model's shadowed shares, not measured).
          const contact_trace::Cost lit =
              contact_trace::CostModelFast(plan.contact_size[0], plan.contact_size[1], plan.contact.steps, true, 0.0);
          const contact_trace::Cost third =
              contact_trace::CostModelFast(plan.contact_size[0], plan.contact_size[1], plan.contact.steps, true, 0.3);
          const contact_trace::Cost half =
              contact_trace::CostModelFast(plan.contact_size[0], plan.contact_size[1], plan.contact.steps, true, 0.5);
          REXLOG_INFO("[gpu] contact shadows: with the game's sun shadow mask in the frame the march also skips the "
                      "pixels the game's own shadow covers (the picture is unchanged): model {:.3f} ms of march + {:.3f} ms of block pass with none of "
                      "the pixels in shadow, {:.3f} ms at 30% and {:.3f} ms at 50% in shadow (a frame without "
                      "the mask: {:.3f} ms; the plain march {:.3f} ms); only if the game's shade stores exactly 0 "
                      "(mcla_gpu_contact_skip_stat says); not measured",
                      lit.march_ms, lit.block_ms, third.march_ms, half.march_ms, fast.march_ms, plain.march_ms);
        }
      }
    }
    ++contact_runs_;
    ++(contact_mask_ ? contact_mask_frames_ : contact_no_mask_frames_);
  }
  if (plan.probe) {
    RecordProbe(list, plan);
  }
  // The depth image of this frame is the next frame's depth history with the bounce light: level 0 and the history trade places now that nothing of this frame reads level 0 again (the next frame's
  // depth pass writes the other); this frame's linear depth, for the passes that read it after these (FrameLinearDepth), is the history image then. The owner keeps both.
  screen_->EndDepthChain(plan.SharedGi());
  linear_depth_image_ = screen_->FrameDepth0();
  linear_depth_tan_[0] = base.lens[0];
  linear_depth_tan_[1] = base.lens[1];
  ran_this_frame_ = true;
  PublishScreen(list, summary, plan, base);
  if (plan.occlusion && applied) {
    if (runs_ == 0) {
      REXLOG_INFO("[gpu] ao: the first occlusion pass: {} at {}x{} (visibility {}x{}), {} depth, "
                  "{}{}",
                  ModeName(plan.mode), plan.render[0], plan.render[1], plan.ao[0], plan.ao[1],
                  ms ? "multisampled" : "single-sampled",
                  plan.upscaler ? "noise rotating every frame, a temporal upscaler running too"
                                : "noise rotating every frame",
                  plan.view ? ", debug view" : "");
    }
    ++runs_;
    if (trigger_pause_) {
      if (pause_runs_ == 0) {
        const temporal::Camera& c = trigger_camera_;
        REXLOG_INFO("[gpu] ao: the first occlusion pass in a pause/map view: {} at {}x{} "
                    "(visibility {}x{}), {} host samples of the depth (guest sample 0 = host "
                    "sample {}), the lens from the current main draws: vertical "
                    "field of view {:.3f} deg, aspect {:.4f}, near {:.4f}, far {:.1f}",
                    ModeName(plan.mode), plan.render[0], plan.render[1], plan.ao[0], plan.ao[1],
                    depth_target.host_samples, summary.host_sample,
                    c.fov_y * 180.0 / 3.14159265358979323846, c.aspect, c.near_plane, c.far_plane);
      }
      ++pause_runs_;
    }
  }
  return true;
}

void AmbientOcclusion::PublishScreen(plume::RenderCommandList* list, const ResolveCache::Summary& summary, const Plan& plan, const Push& base) {
  if (!screen_) {
    return;
  }
  // The images this frame's passes made, as they are NOW (the bounce light's ping-pong swap of the depth image is done: linear_depth_image_ is this frame's level 0). The coarser levels
  // are made by the occlusion and the census's probe only; the normal image while the frame used the G-buffer's plane; the full size depth beside a half size trace. (The bounce light's colour
  // chain is owned by ScreenShared. CapturePre reports when it is ready.)
  //
  //
  ScreenShared::Adopted adopted;
  adopted.levels = plan.occlusion || plan.probe;
  adopted.depth_full = plan.SplitContact();
  adopted.normal = normals_.occlusion;
  adopted.render[0] = plan.render[0];
  adopted.render[1] = plan.render[1];
  adopted.host_samples = summary.source ? summary.source->host_samples : 1u;
  adopted.sample0 = summary.host_sample;
  adopted.pause_view = trigger_pause_;
  adopted.owner_generation = generation_;
  // Publish the same camera the passes used (FillPush).
  screen::ScreenCamera& camera = adopted.camera;
  camera.tan_half_fov[0] = base.lens[0];
  camera.tan_half_fov[1] = base.lens[1];
  for (int i = 0; i < 4; ++i) {
    camera.lin[i] = base.lin[i];
  }
  if (trigger_camera_valid_) {
    camera.flags = screen::kCameraValid;
    camera.near_plane = float(trigger_camera_.near_plane);
    camera.far_plane = float(trigger_camera_.far_plane);
    for (int row = 0; row < 4; ++row) {
      for (int col = 0; col < 4; ++col) {
        camera.view_projection[row * 4 + col] = float(trigger_camera_.view_projection.m[row][col]);
        camera.view_inverse[row * 4 + col] = float(trigger_camera_.view_inverse.m[row][col]);
      }
    }
  }
  screen_->Publish(list, adopted);
}

bool AmbientOcclusion::RecordApply(plume::RenderCommandList* list,
                                   const ResolveCache::Summary& summary, const Plan& plan,
                                   const Push& push) {
  EdramTargets::Target& depth = *summary.source;
  // The main view's colour: the identity of the draws that wrote the depth, at the same samples and
  // scale (the depth key's layer is 0 while the scene phase is open, the colour's is always 0).
  EdramKey key;
  key.base_tiles = temporal::kMainColorBase;
  key.pitch = temporal::kMainPitch;
  key.depth = 0;
  key.format = uint8_t(xe::ColorRenderTargetFormat::k_2_10_10_10_FLOAT);
  key.samples = summary.source_key.samples;
  const EdramTargets::Target* found = edram_->Find(key);
  if (!found || !found->texture || found->host_samples != depth.host_samples ||
      found->scale != depth.scale) {
    if (!refused_target_logged_) {
      refused_target_logged_ = true;
      REXLOG_ERROR("[gpu] ao: the main view's colour target {} {} (depth: {} host samples at {}x): "
                   "no occlusion applied (reported once)",
                   DescribeEdramKey(key),
                   !found ? "does not exist" : (!found->texture ? "has no texture" : "differs"),
                   depth.host_samples, depth.scale);
    }
    return false;
  }
  uint32_t variant = ApplyVariant(plan.view != 0, depth.host_samples);
  if (plan.gi.on && plan.gi.view != 0) {
    variant = GiViewVariant(depth.host_samples);
  } else if (plan.gi.apply) {
    variant = GiApplyVariant(plan.gi.apply_view != 0, depth.host_samples);
  }
  plume::RenderPipeline* pipeline = Pipeline(variant);
  if (!pipeline) {
    return false;
  }
  bool unset = false;
  EdramTargets::Target* colour = edram_->Get(key, found->height, found->scale, 0, list, &unset);
  if (!colour) {
    return false;
  }
  // The scene's own sequence for a target it draws into: the layout, a framebuffer of that target
  // alone (no depth: nothing here tests or writes it). It is a colour-only render pass on the main
  // target in the middle of the frame: the depth plane stays in SHADER_READ, the colour goes to
  // COLOR_WRITE as for any draw, and the next draw of the game moves the depth back to DEPTH_WRITE
  // itself.
  edram_->Transition(list, *colour, plume::RenderTextureLayout::COLOR_WRITE);
  EdramTargets::Target* only[1] = {colour};
  plume::RenderFramebuffer* framebuffer = edram_->Framebuffer(only, 1, nullptr);
  if (!framebuffer) {
    return false;
  }
  pass_timing_->Mark(list, plan.gi.apply ? "ssgi apply" : "ao apply");
  list->setFramebuffer(framebuffer);
  const plume::RenderViewport viewport{0.0f, 0.0f, float(plan.render[0]), float(plan.render[1])};
  list->setViewports(&viewport, 1);
  // The before/after split (split.h, mcla_gpu_split): the occlusion is applied left of it only, so the scissor ends at its column and
  // the pixels right of it are left as the game drew them. Off (the default): the whole target, nothing computed.
  uint32_t apply_columns = plan.render[0];
  if (const std::optional<double> cut = split::PositionFor(split::kEffectAo)) {
    apply_columns = split::EffectColumns(*cut, plan.render[0]);
  }
  const plume::RenderRect scissor(0, 0, int32_t(apply_columns), int32_t(plan.render[1]));
  list->setScissors(&scissor, 1);
  Bind(list);
  list->setPipeline(pipeline);
  list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  list->drawInstanced(3, 1, 0, 0);
  list->setFramebuffer(nullptr);
  return true;
}

// ---------------------------------------------------------------------------
// the contact shadows
// ---------------------------------------------------------------------------

bool AmbientOcclusion::PickWet(float* value) const {
  if (wet_draws_ == 0) {
    return false;
  }
  const auto& bins = wet_world_draws_ != 0 && !GarageLit() ? wet_world_bins_ : wet_bins_;
  uint32_t best = 0;
  for (uint32_t i = 1; i < kWetBins; ++i) {
    if (bins[i] > bins[best]) {
      best = i;
    }
  }
  *value = 0.1f * float(best);
  return true;
}

void AmbientOcclusion::PlanContact(Plan* plan, bool stencil_available) {
  plan->contact = ContactPlan{};
  const contact_pass::Decision terms = ContactDecision(&traffic_frame_);
  ContactState state = ContactState::kOff;
  const bool garage = menu_world::GarageFxRuns(trigger_world_, pause_fx_);
  const bool map_owns = !garage && car_shadow_map_ && car_shadow_map_->View().world_caster;
  if (map_owns != contact_map_owned_) {
    contact_hist_.valid = false;
    contact_map_owned_ = map_owns;
  }
  const auto finish = [&] {
    if (contact_pass::ShouldLogRadiusFallback(terms, &traffic_frame_, plan->contact.under_vehicle > 0.0f,
                                             traffic_radius_fallback_logged_)) {
      REXLOG_WARN("[gpu] contact shadows: traffic frame or cutoff unavailable; using the configured traffic radius");
    }
    contact_state_ = state;
    if (uint32_t(state) != contact_state_logged_) {
      contact_state_logged_ = uint32_t(state);
      switch (state) {
        case ContactState::kOff:
          break;
        case ContactState::kNoLight:
          REXLOG_INFO("[gpu] contact shadows: no usable light constants before the trigger: none "
                      "this frame (logged when the state changes)");
          break;
        case ContactState::kGated:
          REXLOG_INFO("[gpu] contact shadows: none now: the sun is at {:.1f} degrees (gate {:.2f}, "
                      "off at {:.0f} and below, full from {:.0f}) and the wetness is {:.1f} (gate "
                      "{:.2f}) (logged when the state changes)",
                      contact_elevation_, contact_gate_sun_, kGateOffDegrees, kGateFullDegrees,
                      contact_wet_, contact_gate_wet_);
          break;
        case ContactState::kActive:
          if (garage) {
            REXLOG_INFO("[gpu] contact shadows: on with the garage key light, strength {:.2f}", contact_strength_);
            break;
          }
          REXLOG_INFO("[gpu] contact shadows: on: the sun is at {:.1f} degrees (gate {:.2f}), the "
                      "wetness {:.1f} (gate {:.2f}), strength {:.2f} (logged when the state "
                      "changes)",
                      contact_elevation_, contact_gate_sun_, contact_wet_, contact_gate_wet_,
                      contact_strength_);
          break;
      }
    }
  };
  if (contact_mode_ == Mode::kOff && !map_owns) {
    finish();
    return;
  }
  LightRaw light;
  uint32_t with_it = 0;
  float ambient[3] = {}, sun[3] = {}, dir[3] = {};
  if (PickLight(&light, &with_it)) {
    DecodeLight(light, ambient, sun, dir);
  }
  const double length = Length3(dir);
  const bool has_direction = std::isfinite(length) && length >= 0.5;
  // VS c16 is the direction the light travels, so the sun's height above the horizon is -c16.y: noon
  // is +0.867 (60 degrees), 19 h 2.5 degrees, the night's light points up (negative here).
  const double sin_elevation = has_direction ? std::clamp(-double(dir[1]) / length, -1.0, 1.0) : -1.0;
  const double elevation = std::asin(sin_elevation) * 180.0 / 3.14159265358979323846;
  float wet = 0.0f;
  PickWet(&wet);  // none readable: dry
  contact_elevation_ = elevation;
  contact_wet_ = wet;
  contact_gate_sun_ = Smoothstep(kGateOffDegrees, kGateFullDegrees, elevation);
  contact_gate_wet_ = 1.0f - std::clamp((wet - kWetDry) / kWetSpan, 0.0f, 1.0f);
  contact_strength_ = contact_trace::LightStrength(1.0f, contact_gate_sun_, contact_gate_wet_, garage);
  const bool lit = has_direction && Luma(sun) > 1e-4f;
  const bool active = contact_mode_ != Mode::kOff && lit && contact_strength_ > 0.002f;
  state = active ? ContactState::kActive : has_direction ? ContactState::kGated : ContactState::kNoLight;
  if (!active && !map_owns) {
    finish();
    return;
  }
  ContactPlan& c = plan->contact;
  if (terms.map) {
    contact_pass_level_ = host_plan::Level(uint8_t(terms.level));
  } else if (!map_owns) {
    contact_pass_level_ = host_plan::Level::kOff;
  }
  c.mode = Mode(uint8_t(contact_pass::KeepMapLevelDuringDrain(
      terms.level, contact_pass::Level(uint8_t(contact_pass_level_)), map_owns)));
  c.map_owns = map_owns;
  c.march_strength = active ? contact_strength_ : 0.0f;
  c.strength = car_shadow_map::CoverageStrength(map_owns, c.march_strength);
  // A submitted map caster can outlive the row that qualified it. Use the last usable sun until the guest resumes.
  c.held_light = map_owns && (!lit || elevation < kGateOffDegrees);
  if (c.held_light) {
    DecodeLight(contact_map_light_, ambient, sun, dir);
  } else if (!garage && lit && elevation >= kGateOffDegrees) {
    contact_map_light_ = light;
  }
  c.indoor = garage;
  // The ray grows with a low sun (its shadows are long): 0.7 / tan(elevation), 1 to 3 times.
  c.length = float(std::clamp(larecomp::settings::mcla_gpu_contact_shadows_length.Get(), 0.1, 3.0) *
                   (garage ? 1.0 : contact_trace::LengthGrow(elevation)));
  c.thickness = float(std::clamp(larecomp::settings::mcla_gpu_contact_shadows_thickness.Get(), 0.05, 3.0));
  c.steps = contact_trace::BlockerSteps(contact_trace::BlockersFor(larecomp::settings::mcla_gpu_contact_blockers.Get()),
                                       c.mode == Mode::kHigh ? contact_trace::kStepsHigh : contact_trace::kStepsUltra);
  c.end_fade_start = float(std::clamp(larecomp::settings::mcla_gpu_contact_shadows_fade.Get(),
                                      double(contact_trace::kFadeStartMin),
                                      double(contact_trace::kFadeStartMax)));
  c.fade_start = kContactFadeStart;
  c.fade_end = kContactFadeEnd;
  if (!garage && city_shadow_ && !larecomp::settings::mcla_gpu_city_rt_car_coverage.Get() && city_shadow_->FadeRange() > kContactFadeEnd) {
    // The ray-traced sun term extends to the end of the city's high-detail coverage (city_rt_shadow.h FadeRange).
    // A short contact march covers pixels inside the extended fade.
    c.fade_end = city_shadow_->FadeRange();
    c.fade_start = 0.5f * c.fade_end;
  }
  c.mask_gain = float(std::clamp(larecomp::settings::mcla_gpu_contact_shadows_mask_gain.Get(), 0.5, 4.0));
  // Without a player draw there is no body ID to exclude. Traffic still needs
  // its term; a missing stencil image, however, cannot identify any caster.
  contact_pass::SetUnderVehicleWeight(c, terms, active, stencil_available);
  c.under_vehicle_stand_aside = terms.under_vehicle_stand_aside;
  c.light_chroma = contact_trace::ShadowChroma(ambient, sun, garage);  // outdoors the sun's colour, in a garage a grey share (contact_trace.h)
  c.fast = larecomp::settings::mcla_gpu_contact_shadows_fast.Get();
  finish();
}

void AmbientOcclusion::NoteMaskResolve(const ResolveRecord& record) {
  // A colour copy (not a depth one, not a clear alone) into the mask's page, as the lit shaders fetch
  // it: k_8_8_8_8, the picture's size, level 0.
  const uint32_t source = record.resolve_flags & 7;
  if (source >= 4 || (record.resolve_flags & 0x2000) != 0 || record.dest_level != 0 ||
      !(record.flags & kEventHasDest) || (record.flags & kEventDestUnreadable)) {
    return;
  }
  uint32_t dwords[6];
  for (uint32_t i = 0; i < 6; ++i) {
    dwords[i] = LoadBe32(record.dest_header + guest::kTextureFetchOffset + 4 * i);
  }
  const TextureFetch dest = ReadTextureFetch(dwords);
  if (!vis::IsNativeShadowMask(dest.is_texture, dest.key.base_page, dest.key.format, dest.key.width)) {
    return;
  }
  mask_key_ = dest.key;
  mask_frame_ = frame_;
}

bool AmbientOcclusion::CaptureTermNow(plume::RenderCommandList* list, vis::Buffer buffer, const VisualSource& source) {
  if (!(capture_copy_mask_ & vis::Bit(buffer)) || !passes_) return false;
  capture_terms_read_ |= vis::Bit(buffer);
  if (buffer == vis::kShadowMask && (capture_terms_valid_ & vis::Bit(buffer))) return true;
  const auto i = uint32_t(buffer) - uint32_t(vis::kShadowMask);
  if (i >= capture_terms_.size() || !SnapshotVisualSource(list, *passes_, source, capture_terms_[i])) return false;
  capture_terms_valid_ |= vis::Bit(buffer);
  if (buffer == vis::kShadowMask) {
    capture_mask_channel_ = source.channel_offset;
    capture_mask_current_ = vis::SameFrame(mask_frame_, frame_);
  }
  return true;
}

bool AmbientOcclusion::CaptureMaskPending() const {
  return vis::CapturePending(capture_copy_mask_, capture_terms_valid_, vis::kShadowMask);
}

void AmbientOcclusion::CaptureGameMask(plume::RenderCommandList* list, const uint32_t dwords[6], uint32_t bound_slot) {
  if (!CaptureMaskPending()) return;
  capture_mask_read_ = true;
  if (!resolve_ || !device_ || !heap_) return;
  const TextureFetch fetch = ReadTextureFetch(dwords);
  auto* product = resolve_->Find(fetch.key, fetch.image_base_page);
  const auto host = format::TextureHost(fetch.key.format);
  if (!product || !vis::MaskProductReadable(bool(product->texture), product->depth_source, fetch.gamma,
      host.status == format::Status::kOk && product->format == plume::RenderFormat::R8G8B8A8_UNORM)) return;
  const uint16_t swizzle = GuestToHostSwizzle(fetch.swizzle, host.host_swizzle);
  const uint32_t channel = swizzle & 7u;
  if (!vis::MaskChannelValid(channel)) return;
  xe::TextureFetch raw;
  std::memcpy(&raw, dwords, sizeof(raw));
  const bool mag = raw.mag_filter == xe::TextureFilter::kLinear;
  const bool min = raw.min_filter == xe::TextureFilter::kLinear;
  // A resolved mask keeps the guest's sampler filtering.
  const uint32_t game_aniso = uint32_t(std::min(raw.aniso_filter, xe::AnisoFilter::kMax161));
  const auto sampling = vis::MaskSampling(game_aniso, mag, min);
  const auto capture = [&](plume::RenderTexture* texture, plume::RenderFormat format,
                           plume::RenderTextureLayout layout, uint32_t width, uint32_t height) {
    if (CaptureTermNow(list, vis::kShadowMask, {texture, format, layout, width, height, channel})) {
      capture_mask_sampling_ = sampling;
      capture_mask_current_ = vis::MaskProvenance(capture_mask_current_, fetch.key == mask_key_);
    }
  };
  const uint32_t product_slot = product->views.Slot(*device_, *heap_, *product->texture, product->format,
                                                    fetch.key.levels(), swizzle, "visual mask product view");
  if (vis::MaskSlotMatches(product_slot, bound_slot)) {
    capture(product->texture.get(), product->format, product->layout,
            product->scale.Edge(fetch.key.width), product->scale.Edge(fetch.key.height));
    return;
  }
  for (const auto& reduced : product->reduced) {
    if (!reduced || !vis::MaskReducedFresh(bool(reduced->image.texture), reduced->made_from, product->writes)) continue;
    const uint32_t slot = reduced->views.Slot(*device_, *heap_, *reduced->image.texture, reduced->image.format,
                                              fetch.key.levels(), swizzle, "visual mask reduced view");
    if (vis::MaskSlotMatches(slot, bound_slot)) {
      capture(reduced->image.texture.get(), reduced->image.format, reduced->image.layout,
              reduced->image.width, reduced->image.height);
      return;
    }
  }
}

vis::Absence AmbientOcclusion::CaptureTermAbsence(vis::Buffer buffer) const {
  const bool read = (capture_terms_read_ & vis::Bit(buffer)) != 0;
  switch (buffer) {
  case vis::kShadowMask: return vis::MaskAbsence(read || capture_mask_read_);
  case vis::kShadowCar: return vis::TermAbsence(body_shadow_.active(), read);
  case vis::kShadowRtSun:
    return vis::TermAbsence((city_shadow_ && city_shadow_->wanted()) || (rt_ao_ && rt_ao_->wanted()), read);
  case vis::kShadowContact:
    return vis::ContactAbsence(contact_mode_ != Mode::kOff, ContactGated(), read);
  default: return vis::TermAbsence(true, read);
  }
}

uint32_t AmbientOcclusion::FindMaskSlot(plume::RenderCommandList* list) {
  // Only a resolve of this frame made the mask: at night, at 6 h and 18 h and in rain none comes,
  // and the page then holds the last frame's depth copy (the same key, a depth source), which is
  // not a mask. The game's sun shadow is then not there to leave out: the visibility is 1.
  if (!resolve_ || mask_frame_ != frame_) {
    return kNoSlot;
  }
  ResolveCache::Product* product = resolve_->Find(mask_key_, mask_key_.base_page);
  if (!product || !product->texture || product->depth_source ||
      product->layout != plume::RenderTextureLayout::SHADER_READ) {
    if (!mask_why_logged_) {
      mask_why_logged_ = true;
      REXLOG_INFO("[gpu] contact shadows: a resolve into the mask's page came this frame but the "
                  "product is {}: no mask, the sun's visibility is 1 (reported once)",
                  !product ? "not found"
                           : (!product->texture ? "without a texture"
                              : (product->depth_source ? "a depth copy"
                                                       : "not in the shader-read layout")));
    }
    return kNoSlot;
  }
  const uint32_t slot =
      product->views.Slot(*device_, *heap_, *product->texture, product->format,
                          mask_key_.levels(), format::kHostSwizzleRGBA, "ao contact mask view");
  // The product is made at the host scale of the targets its resolve read: the picture's size at a render scale (3840x2160 at 3x).
  mask_dims_[0] = product->scale.Edge(mask_key_.width);
  mask_dims_[1] = product->scale.Edge(mask_key_.height);
  if (slot != kInvalidBindlessSlot) {
    capture_mask_read_ = true;
    CaptureTermNow(list, vis::kShadowMask, {product->texture.get(), product->format, product->layout,
                                            mask_dims_[0], mask_dims_[1]});
    if (capture_mask_sampling_ == vis::Sampling::kUnspecified && (capture_terms_valid_ & vis::Bit(vis::kShadowMask)))
      capture_mask_sampling_ = vis::Sampling::kLinear;
  }
  return slot == kInvalidBindlessSlot ? kNoSlot : slot;
}

void AmbientOcclusion::NoteCarSunResolve(const ResolveRecord& record) {
  // A colour copy (not a depth one, not a clear alone) into the car sun image's page, as the car shaders fetch it: k_8_8_8_8, square, level 0. The
  // same page holds the night's k_8 512x512 shadow (another format: not this) and, in a frame without either, the last frame's content.
  const uint32_t source = record.resolve_flags & 7;
  if (source >= 4 || (record.resolve_flags & 0x2000) != 0 || record.dest_level != 0 ||
      !(record.flags & kEventHasDest) || (record.flags & kEventDestUnreadable)) {
    return;
  }
  uint32_t dwords[6];
  for (uint32_t i = 0; i < 6; ++i) {
    dwords[i] = LoadBe32(record.dest_header + guest::kTextureFetchOffset + 4 * i);
  }
  const TextureFetch dest = ReadTextureFetch(dwords);
  if (!dest.is_texture || dest.key.base_page != kCarSunPage || dest.key.format != kTextureFormat8888 ||
      dest.key.width != dest.key.height || dest.key.width < kCarSunMinSize || dest.key.width > kCarSunMaxSize) {
    return;
  }
  car_sun_key_ = dest.key;
  car_sun_frame_ = frame_;
}

uint32_t AmbientOcclusion::FindCarSunSlot() {
  // As FindMaskSlot: only a resolve of this frame made the image; at night, at 6 h and 18 h and in rain the page holds something else or the last
  // frame's content, and a vehicle's pixel then takes a visibility of 1.
  if (!resolve_ || car_sun_frame_ != frame_) {
    return kNoSlot;
  }
  ResolveCache::Product* product = resolve_->Find(car_sun_key_, car_sun_key_.base_page);
  if (!product || !product->texture || product->depth_source ||
      product->layout != plume::RenderTextureLayout::SHADER_READ) {
    if (!car_sun_why_logged_) {
      car_sun_why_logged_ = true;
      REXLOG_INFO("[gpu] contact shadows: a resolve into the car sun image's page came this frame but the "
                  "product is {}: no car sun image, a car's sun visibility is 1 (reported once)",
                  !product ? "not found"
                           : (!product->texture ? "without a texture"
                              : (product->depth_source ? "a depth copy"
                                                       : "not in the shader-read layout")));
    }
    return kNoSlot;
  }
  const uint32_t slot =
      product->views.Slot(*device_, *heap_, *product->texture, product->format,
                          car_sun_key_.levels(), contact_trace::kCarSunHostSwizzle, "ao car sun image view");
  return slot == kInvalidBindlessSlot ? kNoSlot : slot;
}

bool AmbientOcclusion::TriggerViewInverse(uint32_t samples, float out[16]) const {
  return trigger_cameras_.ViewInverse(frame_, samples, out);
}

bool AmbientOcclusion::CarSunLookupColumns(float columns[12]) const {
  const auto& world = trigger_camera_.view_inverse;
  if (!PoseSane(world)) {
    return false;
  }
  // right = row 0, up = row 1, forward = minus row 2, position = row 3 (temporal_camera.h).
  const double right[3] = {world.m[0][0], world.m[0][1], world.m[0][2]};
  const double up[3] = {world.m[1][0], world.m[1][1], world.m[1][2]};
  const double forward[3] = {-world.m[2][0], -world.m[2][1], -world.m[2][2]};
  const double position[3] = {world.m[3][0], world.m[3][1], world.m[3][2]};
  const contact_trace::CarSunLookup lookup = contact_trace::MakeCarSunLookup(right, up, forward, position);
  const float values[12] = {lookup.ax.x, lookup.ax.y, lookup.ax.z, lookup.ox, lookup.az.x, lookup.az.y,
                            lookup.az.z, lookup.oz,   0.0f,        0.0f,      0.0f,        0.0f};
  for (int i = 0; i < 12; ++i) {
    if (!std::isfinite(values[i])) {
      return false;
    }
    columns[i] = values[i];
  }
  return true;
}

contact_lamps::Set AmbientOcclusion::GatherContactLamps() {
  contact_lamps::Set set;
  const auto& world = trigger_camera_.view_inverse;
  if (!PoseSane(world)) return set;
  float anchor[3] = {};
  for (int i = 0; i < 3; ++i) anchor[i] = float(world.m[3][i] - contact_lamps::kAnchorAhead * world.m[2][i]);
  const auto beam = headlight_rig::CurrentBeam();
  const HeadlightSet& heads = CurrentHeadlights();
  for (uint32_t i = 0; i < heads.count && i < heads.lights.size(); ++i) {
    const larecomp::gpu::Light light = larecomp::gpu::LightFromHeadlight(heads.lights[i]);
    set.Add(beam.Pack(light), contact_lamps::Score(light, anchor));
  }
  return set;
}

uint32_t AmbientOcclusion::RecordCarSunLookup(plume::RenderCommandList* list, const float columns[12], const contact_lamps::Set& lamps) {
  // The vehicle table's pass (hlsl/temporal_vehicle_table_ps.hlsl: texels 0 to 2 the three push columns, texel 3 a flag) into an image of its own, one
  // draw over the four texels; the same sequence as RecordVehicleTable (host pass layout, a 4 x 1 viewport and scissor, a clear every frame).
  plume::RenderPipeline* pipeline = Pipeline(kVVehicleTable);
  if (!pipeline ||
      !passes_->EnsureImage(car_sun_lookup_, kVehicleTableWidth, contact_lamps::kRows, kVehicleTableFormat, "ao car sun lookup")) {
    return kNoSlot;
  }
  HostImage& image = car_sun_lookup_;
  if (image.layout != plume::RenderTextureLayout::COLOR_WRITE) {
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(image.texture.get(),
                                               plume::RenderTextureLayout::COLOR_WRITE));
    image.layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  list->setFramebuffer(image.framebuffer.get());
  list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
  passes_->Bind(list);
  list->setPipeline(pipeline);
  const plume::RenderViewport viewport{0.0f, 0.0f, float(kVehicleTableWidth), 1.0f};
  list->setViewports(&viewport, 1);
  const plume::RenderRect scissor(0, 0, int32_t(kVehicleTableWidth), 1);
  list->setScissors(&scissor, 1);
  list->setGraphicsPushConstants(0, columns, 0, 12 * sizeof(float));
  list->drawInstanced(3, 1, 0, 0);
  // The lamps under it (contact_lamps.h): the camera's axes, then two rows a lamp.
  if (lamps.count != 0) {
    const auto& world = trigger_camera_.view_inverse;
    const auto row = [&](uint32_t y, const contact_lamps::Row& values) {
      const plume::RenderViewport at{0.0f, float(y), float(kVehicleTableWidth), 1.0f};
      list->setViewports(&at, 1);
      const plume::RenderRect only(0, int32_t(y), int32_t(kVehicleTableWidth), int32_t(y) + 1);
      list->setScissors(&only, 1);
      list->setGraphicsPushConstants(0, values.data(), 0, uint32_t(sizeof(values)));
      list->drawInstanced(3, 1, 0, 0);
    };
    // right = row 0, up = row 1, forward = minus row 2 (temporal_camera.h).
    row(contact_lamps::kBasisRow, {float(world.m[0][0]), float(world.m[0][1]), float(world.m[0][2]), 0.0f,
                                   float(world.m[1][0]), float(world.m[1][1]), float(world.m[1][2]), 0.0f,
                                   float(-world.m[2][0]), float(-world.m[2][1]), float(-world.m[2][2]), 0.0f});
    const float camera[3] = {float(world.m[3][0]), float(world.m[3][1]), float(world.m[3][2])};
    for (uint32_t i = 0; i < lamps.count; ++i) {
      contact_lamps::Row first, second;
      contact_lamps::LampRows(lamps.entries[i].light, camera, &first, &second);
      row(contact_lamps::kFirstLampRow + 2 * i, first);
      row(contact_lamps::kFirstLampRow + 2 * i + 1, second);
    }
  }
  list->setFramebuffer(nullptr);
  list->barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderTextureBarrier(image.texture.get(),
                                             plume::RenderTextureLayout::SHADER_READ));
  image.layout = plume::RenderTextureLayout::SHADER_READ;
  return image.slot == kInvalidBindlessSlot ? kNoSlot : image.slot;
}

vis::ContactSource<HostImage> AmbientOcclusion::RecordContact(
    plume::RenderCommandList* list, const Plan& plan, const Push& base, uint32_t mask_slot, uint32_t body_shadow_slot,
    bool player_depth_tagged) {
  HostPasses* const passes = passes_;
  if (!list || !passes || !pass_timing_) {
    return {};
  }
  //
  plume::RenderPipeline* march = Pipeline(plan.contact.diagnostic_car_map ? kVContactDiagnostic : kVContact);
  // With mcla_gpu_contact_shadows_fast the apply pass does the filter: the denoise pass is not drawn.
  const bool in_apply = plan.ContactFilterInApply();
  plume::RenderPipeline* denoise = (in_apply || plan.contact_bend) ? nullptr : Pipeline(kVDenoise);
  if (!march || (!in_apply && !plan.contact_bend && !denoise)) {
    return {};
  }
  const ContactPlan& c = plan.contact;
  // A full-size contact pass has its own images; a half-size pass shares scratch but uses centred depth beside rotating AO.
  const bool split = plan.SplitContact();
  const auto sampling = vis::ContactSampling(in_apply, split, plan.low);
  const HostImage& contact_depth = split ? DepthFull() : (plan.SeparateContactDepth() ? contact_depth_ : Depth(0));
  HostImage& contact_raw = split ? contact_raw_ : raw_;
  HostImage& contact_dn = split ? contact_dn_ : denoised_;
  const bool city_rt = city_shadow_ && city_shadow_->wanted();
  uint32_t bend_slot = kNoSlot;
  auto bend_status = contact_bend::RecordStatus::kReady;
  if (contact_bend::Dispatch(plan.contact_bend, city_rt)) {
    const auto light = contact_bend::ProjectLight(base.light, trigger_camera_.projection.m);
    const unsigned samples = contact_bend::Samples(plan.render[1], plan.contact.mode == Mode::kUltra);
    contact_bend::Tuning tuning;
    tuning.thickness = float(std::clamp(larecomp::settings::mcla_gpu_contact_bend_thickness.Get(), 0.0001, 0.1));
    tuning.threshold = float(std::clamp(larecomp::settings::mcla_gpu_contact_bend_threshold.Get(), 0.001, 1.0));
    tuning.contrast = float(std::clamp(larecomp::settings::mcla_gpu_contact_bend_contrast.Get(), 1.0, 16.0));
    tuning.options = uint32_t(std::clamp(larecomp::settings::mcla_gpu_contact_bend_view.Get(), 0, 2)) |
                     (larecomp::settings::mcla_gpu_contact_bend_offset.Get() ? 0x100u : 0u) |
                     (larecomp::settings::mcla_gpu_contact_bend_ignore_edges.Get() ? 0x200u : 0u) |
                     (larecomp::settings::mcla_gpu_contact_bend_precision.Get() ? 0x400u : 0u);
    if (contact_bend_) {
      const auto result = contact_bend_->Record(list, *pass_timing_, contact_depth, base.lin, light, samples, tuning);
      bend_status = result.status;
      if (result.image && result.image->slot != kNoSlot) bend_slot = result.image->slot;
      else if (bend_status == contact_bend::RecordStatus::kReady) bend_status = contact_bend::RecordStatus::kResources;
    } else {
      bend_status = contact_bend::RecordStatus::kMissingFeature;
    }
  }
  const auto choice = contact_bend_fallback_.Select(plan.contact_bend, city_rt, bend_status, [](auto status) {
    REXLOG_WARN("[gpu] contact shadows: {}; using the previous march for this frame", contact_bend::FailureReason(status));
  });
  if (choice.disable_bend) contact_bend_ready_ = false;
  passes->ActivateAliasedTarget(list, contact_raw);
  // Compose contact visibility from the Bend mask or the legacy march and the remaining shadow terms.
  pass_timing_->Mark(list, "ao contact");
  Push push = base;
  push.slots2[2] |= contact_trace::PlayerDepthPushFlag(c.under_vehicle > 0.0f, player_depth_tagged);
  push.slots[1] = ao_gbuffer::PackHigh(base.slots[1], normals_.contact_slot);  // the normal image's slot in the high half (the march and its statistics pass read it there)
  push.slots[2] = contact_depth.slot;
  push.sizes[0] = push.sizes[2] = float(plan.contact_size[0]);
  push.sizes[1] = push.sizes[3] = float(plan.contact_size[1]);
  push.lens[2] = c.length;
  push.lens[3] = c.thickness;
  push.shape[0] = c.end_fade_start;
  push.shape[1] = float(c.steps);
  push.shape[3] = body_shadow_slot == kNoSlot ? 0.0f : float(body_shadow_slot + 1u);
  push.extra[1] = c.fade_end;
  // The ground under a vehicle (contact_trace.h): the world's up in view space in lin.xyz and how strongly
  // it shadows in lin.w. The march does not read the depth rows that lin holds in the other passes (the
  // filter below does not either). No usable up (a camera the sun's arrangement cannot read) or a strength
  // of 0: lin.w is 0 and the pass is as it was.
  const contact_trace::Vec3 up = contact_trace::UpInView(trigger_camera_.view.m);
  const bool under = c.under_vehicle > 0.0f && contact_trace::Dot(up, up) > 0.5f;
  push.lin[0] = under ? up.x : 0.0f;
  push.lin[1] = under ? up.y : 0.0f;
  push.lin[2] = under ? up.z : 0.0f;
  push.lin[3] = under ? c.under_vehicle : 0.0f;
  // Hand the under-car term off at this frame's traffic cascade cutoff (extra.w).
  // Only the march reads extra.w; the filter below does not, and the value is put back for it all the same.
  const float base_extra_w = push.extra[3];
  push.extra[3] = under ? c.under_vehicle_stand_aside : 0.0f;
  // The ray start's noise moves every frame when something averages it: a temporal upscaler, or (Plan::contact_history) the contact image's own history below, the occlusion's temporal
  // pass over the filter's result. With neither it has only the filter below and moved every frame it would make the edge of every contact shadow crawl: it is a fixed pattern (frame 0). A vehicle's pixel that marches stores a marked value so that the filter
  // averages its noise whatever the pixels beside it hold (contact_trace.h "the vehicle march's stipple"): a view with no upscaler history (the pause view
  // in the reference images) or a player who runs without an upscaler has nothing else to average it.
  // (The blue noise's flag, bit 29, is not a frame: it stays whatever the frame number does.)
  push.slots2[1] = noise_resolve::Varies(plan.upscaler, plan.contact_history) ? base.slots2[1] : (base.slots2[1] & ao_stable::kBlueNoiseFlag);
  // The adaptive step count (contact_trace.h AdaptiveSteps): the end gap in pixels in shape.z, which the march
  // does not otherwise read; 0 is every step, as the setting says, and above 1080 lines of picture (kAdaptMaxHeight) the
  // count costs more than it saves, so it is left off there.
  push.shape[2] = (c.fast && contact_trace::AdaptiveOnAt(plan.contact_size[1])) ? contact_trace::kAdaptEndPixels : 0.0f;
  // The skip under the game's own shadow (contact_trace.h "the skip under the game's own shadow"): the march returns 1
  // where every mask texel the apply's filter can reach for the pixel is 0 (or so near it that the apply leaves the pixel
  // out), which changes no pixel of the picture. Only where the apply does the filter itself (in_apply), only in a frame
  // that has the mask, and not while a debug picture is on (the apply filters every pixel then and shows the visibility).
  // The limit is made here from the apply's own numbers (the strength, the gain, the frame's lights in the base push); a block pass
  // (the same shader, flag kSideFlag) makes an image of 4 x 4 texel blocks of the mask first, which the march reads (slots2.w).
  const bool debug_picture = plan.view != 0u || plan.gi.view != 0u || plan.gi.apply_view != 0u;
  const uint32_t mask_w = mask_slot != kNoSlot ? mask_dims_[0] : 0u;
  const uint32_t mask_h = mask_slot != kNoSlot ? mask_dims_[1] : 0u;
  const float skip_limit = (c.fast && in_apply && mask_slot != kNoSlot)
                               ? contact_trace::SkipLimit(base.light[3], base.extra[0], c.strength, c.mask_gain)
                               : -1.0f;
  const bool skip = c.steps != 0 && !plan.contact_bend && !city_rt && contact_trace::MaskSkipOn(
      c.fast, in_apply, mask_slot != kNoSlot, debug_picture, skip_limit,
      contact_trace::SkipScaleOk(int(mask_w), int(mask_h), int(plan.contact_size[0]), int(plan.contact_size[1])));
  if (skip) {
    const uint32_t block_w = uint32_t(contact_trace::SkipBlockCount(int(mask_w)));
    const uint32_t block_h = uint32_t(contact_trace::SkipBlockCount(int(mask_h)));
    if (!passes->EnsureImage(contact_skip_, block_w, block_h, plume::RenderFormat::R16_FLOAT, "ao contact skip blocks")) {
      return {};
    }
    // The block pass: slots2.w the mask's slot, shape.w the limit, extra.x and extra.z one over the mask's size.
    pass_timing_->Mark(list, "ao contact skip");
    Push blocks = base;
    blocks.slots2[2] = contact_trace::kSideFlag;
    blocks.slots2[3] = mask_slot;
    blocks.shape[3] = skip_limit;
    blocks.extra[0] = 1.0f / float(mask_w);
    blocks.extra[2] = 1.0f / float(mask_h);
    DrawPass(list, contact_skip_, march, blocks);
    pass_timing_->Mark(list, "ao contact");
    push.slots2[2] |= contact_trace::kSkipFlag;
    push.slots2[3] = contact_skip_.slot;
    push.sizes[0] = float(mask_w) / float(plan.contact_size[0]) * 0.25f;
    push.sizes[1] = float(mask_h) / float(plan.contact_size[1]) * 0.25f;
    push.extra[0] = 1.0f / float(block_w);
    push.extra[2] = 1.0f / float(block_h);
    if (!contact_skip_logged_) {
      contact_skip_logged_ = true;
      REXLOG_INFO("[gpu] contact shadows: the march skips the pixels under the game's own sun shadow (mask slot {}, {}x{} against the {}x{} "
                  "picture; limit {:.3g} of the stored value, so a shade that stores more than {:.1f}/255 is not skipped; blocks {}x{}; "
                  "mcla_gpu_contact_shadows_fast; the picture is not changed: contact_trace.h, logged once; "
                  "mcla_gpu_contact_skip_stat counts what it skips)",
                  mask_slot, mask_w, mask_h, plan.contact_size[0], plan.contact_size[1], skip_limit, double(skip_limit) * 255.0, block_w,
                  block_h);
    }
  } else if (contact_skip_.texture) {
    passes->ReleaseImage(contact_skip_);
  }
  const bool stat_wanted = larecomp::settings::mcla_gpu_contact_skip_stat.Get() > 0 && c.fast && in_apply && mask_slot != kNoSlot && !debug_picture;
  Push stat_push = push;  // the march's push as it is: the statistics pass is the same shader, the flag and the mask's slot added
  // The player's car's own sun shadow map (car_shadow_map.h; contact_trace.h "the player's car's own sun shadow map"): in a frame that has
  // one the march reads it for the pixels it covers (the push block has no room for the matrix: the shader reads its three rows from the
  // 4 x 1 matrix texture; slots.w the map's slot, slots2.x the matrix's, flag bit 28 = a map is there). Without one, the pass is as it was.
  uint32_t map_flags = 0;
  if (car_shadow_map_ != nullptr && !c.indoor) {
    // CHECK: CarShadowMap::View() is the contract's accessor (car_shadow_map.h): the map of THIS frame's player car, recorded on this list
    // before the AO's passes, left in the shader-read layout (the map and its matrix texture), valid == false when none was drawn.
    const CarShadowMapView& map = car_shadow_map_->View();
    if (map.valid && map.slot != kNoSlot && map.matrix_slot != kNoSlot && map.size >= 2 && map.texel_m > 0.0f && map.depth_m > 0.0f) {
      push.slots[3] = map.slot;
      push.slots2[0] = map.matrix_slot;
      map_flags = contact_trace::kCarMapFlag;
      if (plan.contact.car_map_view) {
        map_flags |= contact_trace::kCarMapViewFlag;
      }
      if (larecomp::settings::mcla_gpu_contact_shadows_car_map_march.Get()) {
        map_flags |= contact_trace::kCarMapKeepMarchFlag;
      }
      push.slots2[2] |= map_flags;
      if (!car_map_logged_) {
        car_map_logged_ = true;
        REXLOG_INFO("[gpu] contact shadows: the march reads the player's car's sun shadow map (slot {}, matrix slot {}, {}x{} texels of {:.1f} mm, "
                    "depth range {:.2f} m): the car's own parts shadow the car and the road near it exactly, a vehicle's pixel the map covers takes "
                    "no march steps{} (contact_trace.h; mcla_gpu_contact_shadows_view 5 shows the map's term; logged once)",
                    map.slot, map.matrix_slot, map.size, map.size, double(map.texel_m) * 1000.0, double(map.depth_m),
                    (map_flags & contact_trace::kCarMapKeepMarchFlag) != 0u ? " (kept by mcla_gpu_contact_shadows_car_map_march)" : "");
      }
    }
  }
  // View 5 is white without a map; the raw diagnostics must still reach the shader.
  contact_trace::SetMissingMapView(push, map_flags != 0u, plan.contact.car_map_view,
                                   larecomp::settings::mcla_gpu_contact_shadows_view.Get());
  // The ray traced sun term (car_rt_ao.h, hlsl/ao_contact_ps.hlsl THE RAY TRACED TERM): in a frame whose traced pass was recorded with its sun ray the march
  // takes the darker of its shadow and the ray's, read from the image in slots.x (the statistics picture above has its own copy of the push: its slots.x
  // is the mask's). Flag bit 25 is the debug view of this term alone, which this pass does not otherwise read (bit 25 is the contact filter's in the
  // passes that filter).
  const bool rt_sun = rt_contact_slot_ != kNoSlot;
  if (rt_sun) {
    push.slots[0] = rt_contact_slot_;
    push.slots2[2] |= car_rt_ao::kContactFlag;
    if (plan.contact.rt_view) {
      push.slots2[2] |= car_rt_ao::kContactViewFlag;
    }
    if (!rt_contact_logged_) {
      rt_contact_logged_ = true;
      REXLOG_INFO("[gpu] contact shadows: the march takes the darker of its shadow and the ray traced sun ray's from the player's car's triangles "
                  "(slot {}; car_rt_ao.h; mcla_gpu_ao_rt off or occlusion compares; mcla_gpu_contact_shadows_view 7 shows the term; logged once)",
                  rt_contact_slot_);
    }
  } else if (plan.contact.rt_view) {
    push.extra[1] = 0.0f;  // the debug view of the traced term in a frame without it: every pixel is white
  }
  // The march does not read the host sample. The denoise and history keep the original push.
  Push march_push = push;
  uint32_t diagnostic = 0;
  if (plan.contact.diagnostic_car_map) {
    diagnostic = contact_trace::CarMapDiagnostic(larecomp::settings::mcla_gpu_contact_shadows_view.Get());
    march_push.slots2[1] |= diagnostic << 16;
  }
  if (choice.use_bend) {
    march_push.slots2[3] = bend_slot;
  }
  march_push.slots[1] = (push.slots[1] & 0xFFFF0000u) | cabin_shadow::CabinSourceMode(plan.cabin_shadow_mode);
  if (choice.use_bend) march_push.slots[1] |= contact_trace::kBendFlag;
  if (choice.use_bend && !city_rt && bend_slot != kNoSlot && std::clamp(larecomp::settings::mcla_gpu_contact_bend_view.Get(), 0, 2) != 0) march_push.slots[1] |= contact_trace::kBendDebugFlag;
  march_push.light[3] = c.map_owns ? c.march_strength : (mask_slot == kNoSlot ? 0.0f : float(mask_slot + 1u));
  if (c.map_owns) {
    march_push.slots2[2] |= contact_trace::kCarMapWorldFlag;
  }
  DrawPass(list, contact_raw, march, march_push);
  push.slots[0] = base.slots[0];
  push.slots2[2] &= ~(car_rt_ao::kContactFlag | car_rt_ao::kContactViewFlag);
  push.shape[2] = base.shape[2];
  push.extra[3] = base_extra_w;
  push.extra[1] = c.fade_end;
  push.slots[3] = base.slots[3];
  push.slots2[0] = base.slots2[0];
  push.slots2[2] &= ~(contact_trace::kCarMapFlag | contact_trace::kCarMapViewFlag | contact_trace::kCarMapKeepMarchFlag);
  if (plan.contact_bend || diagnostic != 0) {
    if (contact_stat_.texture) passes->ReleaseImage(contact_stat_);
    return {&contact_raw, vis::Stage::kRaw, sampling};
  }
  if (in_apply) {
    if (stat_wanted) {
      RecordContactStat(list, plan, stat_push, mask_slot, skip ? skip_limit : -1.0f);
    } else if (contact_stat_.texture) {
      passes->ReleaseImage(contact_stat_);
    }
    // The apply pass reads the march's own image and does the 3x3 filter itself (flag bit 25 there, ao_apply_ps).
    return {&contact_raw, vis::Stage::kRaw, sampling};
  }
  // The filter: one 3x3 pass of the occlusion's denoise shader in its contact mode, whose weights also
  // fall with the difference of the visibility: the noise of the ray's start goes, the edges of the
  // shadow and of the depth stay (the first version ran the plane-only blur twice, which softened every
  // edge and cost more than the march). Into contact_dn (denoised_), which the apply reads.
  pass_timing_->Mark(list, "ao contact denoise");
  push.slots[2] = contact_raw.slot;
  push.slots[3] = contact_depth.slot;
  push.slots2[2] |= kContactFilterFlag;
  push.slots2[3] = normals_.contact_slot;  // the denoise pass reads the normal image's slot here
  DrawPass(list, contact_dn, denoise, push);
  if (plan.contact_history) {
    // per-frame noise filtering: the history over the filtered image (the apply then does no filter of its own: Plan::ContactFilterInApply).
    if (const HostImage* history = RecordContactHistory(list, plan, base, contact_dn, contact_depth);
        history && history->slot != kNoSlot) {
      return {history, vis::Stage::kHistory, sampling};
    }
  }
  return {&contact_dn, vis::Stage::kFiltered, sampling};
}

// ---------------------------------------------------------------------------
// the contact shadows' own history
// ---------------------------------------------------------------------------

AmbientOcclusion::HistoryUse AmbientOcclusion::ChooseContactHistory(const Plan& plan) const {
  HistoryUse use;
  use.cap = uint32_t(std::clamp(larecomp::settings::mcla_gpu_ao_history.Get(), 1, 64));
  use.motion = temporal::Identity();
  const ContactHistory& h = contact_hist_;
  if (use.cap < 2) {
    use.why = HistoryWhy::kCap;
  } else if (!h.valid) {
    use.why = h.cut ? HistoryWhy::kCut : HistoryWhy::kFirst;
  } else if (h.frame + 1 != frame_) {
    use.why = HistoryWhy::kGap;
  } else if (h.pause != trigger_pause_ || h.cabin_source_mode != cabin_shadow::CabinSourceMode(plan.cabin_shadow_mode)) {
    use.why = HistoryWhy::kView;
  } else if (h.size[0] != plan.contact_size[0] || h.size[1] != plan.contact_size[1]) {
    use.why = HistoryWhy::kSize;
  } else {
    bool cut = false;
    if (!FrameMotion(&use.motion, &use.pose, &cut)) {
      use.why = HistoryWhy::kFirst;
      use.pose = Pose::kStill;
      use.motion = temporal::Identity();
    } else if (cut) {
      use.why = HistoryWhy::kCut;
    } else {
      use.on = true;
      use.why = HistoryWhy::kUsed;
      use.age = h.age;
    }
  }
  return use;
}

const HostImage* AmbientOcclusion::RecordContactHistory(plume::RenderCommandList* list, const Plan& plan, const Push& base, const HostImage& filtered, const HostImage& depth) {
  plume::RenderPipeline* accumulate = Pipeline(stencil_ms_ ? kVTemporalMs : kVTemporal);
  ContactHistory& h = contact_hist_;
  // A depth target with no stencil plane (stencil_slot_ == kNoSlot) is not a reason to go without: the pass reads no vehicle then (hlsl/ao_temporal_ps.hlsl AoVehicleId, as the occlusion's own pass does), and the frame's noise has
  // already moved (Plan::contact_history), so a frame with no history would show it as grain.
  if (!accumulate || !h.image[0].texture || !h.image[1].texture) {
    return nullptr;  // the frame goes on with the filter's own image (Run asked for the pipeline before the plan was used; the images are EnsureImages')
  }
  const HistoryUse use = ChooseContactHistory(plan);
  if (use.on) {
    ++h.used;
    if (!h.logged) {
      h.logged = true;
      REXLOG_INFO("[gpu] ao: the contact shadows' first frame that averages over a history of its own (no temporal upscaler: the march's and the traced sun rays' noise changes every frame, "
                  "mcla_gpu_noise_resolve_no_upscaler): {} frames at most (mcla_gpu_ao_history), the camera's motion into the last frame from {}, images {}x{} R16G16_FLOAT x2 (reported once)",
                  use.cap, PoseName(use.pose), plan.contact_size[0], plan.contact_size[1]);
    }
  } else {
    ++h.resets;
  }
  const uint32_t out_index = 1 - h.index;
  HostImage& history_in = h.image[h.index];
  HostImage& history_out = h.image[out_index];
  pass_timing_->Mark(list, "ao contact temporal");
  Push push = base;
  push.slots[1] = ao_gbuffer::PackHigh(base.slots[1], normals_.contact_slot);  // the host sample, and the contact image's normal slot in the high half
  push.slots[2] = filtered.slot;
  push.slots[3] = depth.slot;
  push.slots2[0] = use.on ? history_in.slot : depth.slot;  // without a history any readable image: the shader does not read it
  // The vehicles' rows: the table the occlusion's own pass drew this frame, else one for this history's motion.
  uint32_t vehicle_slot = kNoSlot;
  if (use.on) {
    if (vehicle_table_frame_ == frame_ && vehicle_table_slot_ != kNoSlot) {
      vehicle_slot = vehicle_table_slot_;
    } else {
      RecordVehicleTable(list, use, &vehicle_slot);
    }
  }
  push.slots[0] = vehicle_slot;
  // The pass's flags: no debug view, the contact image's own size (the full size beside a half size occlusion reads the stencil plane directly, not as 2x2 blocks), the history on or off.
  push.slots2[2] &= ~0xFFu;
  if (plan.SplitContact()) {
    push.slots2[2] &= ~(1u << 16);
  }
  push.slots2[2] |= (use.on ? kHistoryFlag : 0u) | (trigger_pause_ ? kVehiclesAsWorldFlag : 0u) | kContactHistoryFlag;
  push.slots2[3] = stencil_slot_;
  push.sizes[0] = push.sizes[2] = float(plan.contact_size[0]);
  push.sizes[1] = push.sizes[3] = float(plan.contact_size[1]);
  // The camera's motion into the last frame, in this renderer's view space (the occlusion's own conversion: x right, y up, z forward).
  const auto motion = [&use](int i, int j) {
    const double sign = ((i == 2) != (j == 2)) ? -1.0 : 1.0;
    return float(sign * use.motion.m[i][j]);
  };
  for (int k = 0; k < 4; ++k) {
    push.lin[k] = motion(k, 0);
    push.shape[k] = motion(k, 1);
    push.light[k] = motion(k, 2);
  }
  push.extra[0] = h.tan[0];
  push.extra[1] = plan.contact.fade_end;
  push.extra[2] = h.tan[1];
  push.extra[3] = use.on ? float(1.0 - 1.0 / double(std::min(use.age + 2, use.cap))) : 0.0f;
  DrawPass(list, history_out, accumulate, push);
  h.index = out_index;
  h.valid = true;
  h.cut = false;
  h.frame = frame_;
  h.pause = trigger_pause_;
  h.cabin_source_mode = cabin_shadow::CabinSourceMode(plan.cabin_shadow_mode);
  h.size[0] = plan.contact_size[0];
  h.size[1] = plan.contact_size[1];
  h.tan[0] = base.lens[0];
  h.tan[1] = base.lens[1];
  h.age = use.on ? std::min(use.age + 1, use.cap) : 0u;
  return &history_out;
}

// ---------------------------------------------------------------------------
// the contact skip's statistics
// ---------------------------------------------------------------------------

void AmbientOcclusion::RecordContactStat(plume::RenderCommandList* list, const Plan& plan, const Push& march_push, uint32_t mask_slot,
                                         float limit) {
  const int every = larecomp::settings::mcla_gpu_contact_skip_stat.Get();
  if (stat_busy_ || every <= 0 || (stat_taken_ != 0 && frame_ < stat_last_frame_ + uint64_t(every))) {
    return;
  }
  plume::RenderPipeline* march = Pipeline(kVContact);
  const uint32_t width = plan.contact_size[0];
  const uint32_t height = plan.contact_size[1];
  if (!march || !passes_->EnsureImage(contact_stat_, width, height, plume::RenderFormat::R16_FLOAT, "ao contact skip statistics")) {
    return;
  }
  const uint32_t row_bytes = (width * 2 + 255) / 256 * 256;  // R16_FLOAT, rows 256-aligned
  const uint64_t bytes = uint64_t(row_bytes) * height;
  if (!stat_buffer_ || stat_buffer_bytes_ < bytes) {
    stat_buffer_ = device_->CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(bytes), "ao contact skip readback");
    stat_buffer_bytes_ = stat_buffer_ ? bytes : 0;
    if (!stat_buffer_) {
      return;
    }
  }
  pass_timing_->Mark(list, "ao contact skip statistics");
  Push push = march_push;
  push.slots[0] = mask_slot;  // the statistics pass reads the mask's own value at the pixel's centre, at (pixel + 0.5) x sizes.xy x 4
  push.sizes[0] = float(mask_dims_[0]) / float(width) * 0.25f;
  push.sizes[1] = float(mask_dims_[1]) / float(height) * 0.25f;
  push.slots2[2] |= contact_trace::kSideFlag | contact_trace::kStatFlag;
  DrawPass(list, contact_stat_, march, push);
  list->barriers(plume::RenderBarrierStage::COPY,
                 plume::RenderTextureBarrier(contact_stat_.texture.get(), plume::RenderTextureLayout::COPY_SOURCE));
  contact_stat_.layout = plume::RenderTextureLayout::COPY_SOURCE;  // the next DrawPass moves it on
  list->copyTextureRegion(
      plume::RenderTextureCopyLocation::PlacedFootprint(stat_buffer_.get(), plume::RenderFormat::R16_FLOAT, width, height, 1, row_bytes / 2, 0),
      plume::RenderTextureCopyLocation::Subresource(contact_stat_.texture.get()));
  stat_busy_ = true;
  stat_last_frame_ = frame_;
  ++stat_taken_;
  const uint64_t frame = frame_;
  const uint64_t generation = generation_;
  const uint32_t row_texels = row_bytes / 2;
  const bool skip_on = (march_push.slots2[2] & contact_trace::kSkipFlag) != 0u;
  const uint32_t mask_w = mask_dims_[0], mask_h = mask_dims_[1];
  frames_->RetireAction([this, frame, generation, width, height, row_texels, limit, skip_on, mask_w, mask_h] {
    ProcessContactStat(frame, generation, width, height, row_texels, limit, skip_on, mask_w, mask_h);
  });
}

void AmbientOcclusion::ProcessContactStat(uint64_t frame, uint64_t generation, uint32_t width, uint32_t height, uint32_t row_texels,
                                          float limit, bool skip_on, uint32_t mask_w, uint32_t mask_h) {
  stat_busy_ = false;
  if (generation != generation_ || !stat_buffer_ || width == 0 || height == 0) {
    return;
  }
  const void* mapped = stat_buffer_->map();
  if (!mapped) {
    REXLOG_ERROR("[gpu] contact skip statistics of frame {}: the readback could not be mapped", frame);
    return;
  }
  // What each pixel wrote (hlsl/ao_contact_ps.hlsl SkipStat, contact_trace.h kStat*): -1 skipped, 2 the sky or past the contact fade,
  // 3 + v turned from the sun, v (0 to 1) marching, v the mask's stored value at the pixel's centre.
  uint64_t far_count = 0, skipped = 0, back = 0, march = 0;
  // The spread of the stored value v of the pixels that were not skipped, in 1/255 units: 0, 1, 2, 3-4, 5-8, 9-16, 17-32, 33-64, 65-120, above (a lit pixel stores
  // up to 0.5 = 127.5/255).
  uint64_t spread[10] = {};
  uint64_t tile_counted = 0, tile_all_skipped = 0, tile_skipped_pixels = 0;  // 8 x 4 tiles with a non-sky pixel, of which all skipped
  const uint16_t* source = static_cast<const uint16_t*>(mapped);
  for (uint32_t y = 0; y < height; ++y) {
    const uint16_t* row = source + size_t(y) * row_texels;
    for (uint32_t x = 0; x < width; ++x) {
      const float value = HalfToFloat(row[x]);
      if (value < -0.5f) {
        ++skipped;
        continue;
      }
      if (value > 1.5f && value < 2.5f) {
        ++far_count;
        continue;
      }
      const bool facing_away = value >= 2.5f;
      const float stored = facing_away ? value - contact_trace::kStatBack : value - contact_trace::kStatMarch;
      (facing_away ? back : march)++;
      const float units = stored * 255.0f;
      const size_t bucket = units < 0.5f ? 0 : units < 1.5f ? 1 : units < 2.5f ? 2 : units < 4.5f ? 3 : units < 8.5f ? 4 : units < 16.5f ? 5
                            : units < 32.5f ? 6 : units < 64.5f ? 7 : units < 120.5f ? 8 : 9;
      ++spread[bucket];
    }
  }
  // Whole 8 x 4 tiles (a warp's pixels, about) in which every pixel that is not sky is skipped: what the GPU saves.
  for (uint32_t ty = 0; ty < height; ty += 4) {
    for (uint32_t tx = 0; tx < width; tx += 8) {
      uint32_t counted = 0, tile_skipped = 0;
      for (uint32_t y = ty; y < std::min(ty + 4, height); ++y) {
        const uint16_t* row = source + size_t(y) * row_texels;
        for (uint32_t x = tx; x < std::min(tx + 8, width); ++x) {
          const float value = HalfToFloat(row[x]);
          if (value > 1.5f && value < 2.5f) {
            continue;
          }
          ++counted;
          tile_skipped += value < -0.5f ? 1 : 0;
        }
      }
      if (counted != 0) {
        ++tile_counted;
        if (tile_skipped == counted) {
          ++tile_all_skipped;
          tile_skipped_pixels += counted;
        }
      }
    }
  }
  stat_buffer_->unmap();
  const uint64_t all = uint64_t(width) * height;
  const uint64_t not_far = skipped + back + march;
  const auto share = [](uint64_t part, uint64_t whole) { return whole ? 100.0 * double(part) / double(whole) : 0.0; };
  const uint64_t not_skipped = back + march;
  REXLOG_INFO("[gpu] contact skip statistics of frame {} ({}x{}, mask {}x{}, the skip {}, limit {:.3g}): of {} pixels the sky or past the fade {:.1f}%; of the "
              "rest ({:.1f}%): skipped {:.1f}%, turned from the sun {:.1f}%, marching {:.1f}%; whole 8x4 tiles skipped (what the GPU saves) {:.1f}% of the pixels "
              "that are not sky; the mask's stored value at the {} pixels that were not skipped, in 1/255: 0: {:.1f}%, 1: {:.1f}%, 2: {:.1f}%, 3-4: {:.1f}%, 5-8: {:.1f}%, "
              "9-16: {:.1f}%, 17-32: {:.1f}%, 33-64: {:.1f}%, 65-120: {:.1f}%, 121 or more: {:.1f}% (a game shade that stores more than {:.1f}/255 "
              "cannot be skipped; the sun stores up to 127.5)",
              frame, width, height, mask_w, mask_h, skip_on ? "on" : "off", limit, all, share(far_count, all), share(not_far, all),
              share(skipped, not_far), share(back, not_far), share(march, not_far), share(tile_skipped_pixels, not_far), not_skipped,
              share(spread[0], not_skipped), share(spread[1], not_skipped), share(spread[2], not_skipped), share(spread[3], not_skipped),
              share(spread[4], not_skipped), share(spread[5], not_skipped), share(spread[6], not_skipped), share(spread[7], not_skipped),
              share(spread[8], not_skipped), share(spread[9], not_skipped), double(std::max(limit, 0.0f)) * 255.0);
  (void)tile_counted;
  (void)tile_all_skipped;
  const double shadowed = not_far != 0 ? double(skipped) / double(not_far) : 0.0;
  const contact_trace::Cost plain = contact_trace::CostModel(width, height, contact_trace::kStepsUltra, 1, true);
  const contact_trace::Cost fast = contact_trace::CostModelFast(width, height, contact_trace::kStepsUltra, true, shadowed);
  REXLOG_INFO("[gpu] contact skip statistics of frame {}: the model's march at this share skipped ({:.1f}% of the pixels that are not sky): {:.3f} ms + the block "
              "pass {:.3f} ms against the plain march's {:.3f} ms (the model of contact_trace.h, an RTX 5080 at 3840x2160 scales with the pixels; not measured)",
              frame, 100.0 * shadowed, fast.march_ms, fast.block_ms, plain.march_ms);
}

// ---------------------------------------------------------------------------
// the bounce light test (screen-space global illumination, first step)
// ---------------------------------------------------------------------------

void AmbientOcclusion::PlanGi(Plan* plan) {
  plan->gi = GiPlan{};
  // Keep the screen trace available in the map as well as in play, pause and garage. The depth fade
  // still leaves the far overhead map view untouched.
  const bool quarter = larecomp::settings::mcla_gpu_ssgi_quarter.Get();
  const bool view_has_bounce = menu_world::RulesFor(trigger_world_).bounce ||
                               (quarter && trigger_world_ == menu_world::World::kMap);
  if (!gi_active_ || !plan->occlusion || !plan->apply || !view_has_bounce) {
    return;
  }
  // The albedo estimate divides a pixel's colour by the light the game's constants say fell on it: with no light
  // constants at all (no lit draw before the trigger) that light reads as nothing, every pixel's albedo as 1, and the
  // bounce would add the surroundings' colour to every pixel whatever its own. No light, no bounce this frame.
  LightRaw known_light;
  uint32_t known_light_draws = 0;
  if (!PickLight(&known_light, &known_light_draws)) {
    return;
  }
  GiPlan& g = plan->gi;
  g.on = true;
  g.quarter = quarter;
  // What the albedo estimate divides by, once for each world the bounce light first runs in (the garage's lamps are the
  // question: if its ambient and sun are near nothing the estimate reads every pixel as bright, and this line says so).
  if (const size_t world_index = size_t(trigger_world_); world_index < std::size(gi_light_logged_) && !gi_light_logged_[world_index]) {
    gi_light_logged_[world_index] = true;
    float ambient[3], sun[3], dir[3];
    DecodeLight(known_light, ambient, sun, dir);
    REXLOG_INFO("[gpu] ssgi: the light the bounce light divides by in the {}: ambient {:.3g}, sun {:.3g} (PS c26 and c39 lumas, "
                "the commonest of {} draws' values; T = ambient + sun x N.L x the sun's shadow mask, so a pixel brighter than "
                "that is taken as a surface of albedo 1 or a light); logged once for each world",
                menu_world::Name(trigger_world_), Luma(ambient), Luma(sun), known_light_draws);
  }
  g.test = gi_test_;
  g.mode = gi_test_ ? plan->mode : gi_mode_;
  // What the quality means: the debug override is the occlusion's own (as it was); the setting's ultra is 3 and
  // 3 at the picture's size and its high is cheaper by fewer directions, by half the size, or both
  // (mcla_gpu_ssgi_low, named for the level that was called low).
  const int low_how = std::clamp(larecomp::settings::mcla_gpu_ssgi_low.Get(), 0, 2);
  g.fewer = g.mode == Mode::kHigh && (quarter || gi_test_ || low_how != 1);
  g.half = !gi_test_ && g.mode == Mode::kHigh && low_how >= 1;
  g.half_above = larecomp::settings::mcla_gpu_ssgi_half.Get();  // above 1080 lines, every quality (ao_size.h)
  // screen-space bounce light: the lights' share of the radiance (ssgi_lights.h): on wherever the bounce light runs, from the owner's extraction; the debug switch is the chain as it was (live).
  g.lights = ssgi_lights::Wanted(true, larecomp::settings::mcla_gpu_ssgi_lights.Get(), Extracting());
  g.lights_gain = ssgi_lights::GainOf(larecomp::settings::mcla_gpu_ssgi_lights_gain.Get());
  g.lights_floor = ssgi_lights::FloorOf(larecomp::settings::mcla_gpu_ssgi_lights_floor.Get());  // The lights' own cap floor
  // The numbers of the strength level (mcla_gpu_ssgi_intensity), each one replaced by its debug cvar when that
  // is set (ssgi_level.h).
  const ssgi_level::Level level = ReadSsgiLevel();
  ssgi_level::Overrides overrides;
  overrides.strength = larecomp::settings::mcla_gpu_ssgi_strength.Get();
  overrides.limit = larecomp::settings::mcla_gpu_ssgi_clamp.Get();
  overrides.reach = larecomp::settings::mcla_gpu_ssgi_reach.Get();
  overrides.cap = larecomp::settings::mcla_gpu_ssgi_test_clamp.Get();
  overrides.far_steps = larecomp::settings::mcla_gpu_ssgi_far_steps.Get();
  const ssgi_level::Effective numbers = ssgi_level::Choose(level, overrides);
  g.level = uint32_t(level);
  g.overridden = numbers.overridden;
  g.strength = numbers.strength;
  // WHERE THE PROBE FIELD STANDS it replaces this bounce light (gi_apply.h): the share of the strength it runs with is (1 - the field's fade), and with the field standing (share 0) the
  // colour chain, the ring and the bounce's passes are not built: the plain occlusion's visibility pass keeps running (they share samples), and the field's apply multiplies its light by that visibility.
  // The debug override (mcla_gpu_ssgi_test) is the test's own and is left alone. With no field in the frame the share is 1 and nothing here changes.
  if (gi_apply_ && !gi_test_) {
    const float share = gi_apply_->TakeSsgiShare();
    if (gi_apply::SsgiSkipped(share)) {
      plan->gi = GiPlan{};
      return;
    }
    g.strength *= share;
  }
  g.limit = numbers.limit;
  g.cap = numbers.cap;
  g.reach = numbers.reach;
  g.far_steps = ssgi_light::FarSteps(!g.fewer, numbers.far_steps, numbers.reach);
  const uint32_t level_key = (uint32_t(level) << 1) | (numbers.overridden ? 1u : 0u);
  if (level_key != gi_level_logged_) {
    gi_level_logged_ = level_key;
    REXLOG_INFO("[gpu] ssgi: bounce strength {}{} (mcla_gpu_ssgi_intensity, live): strength {:.3g}, gain limit "
                "{:.3g}, reach {:.3g} m ({} far step(s) a side), cap {:.3g} x the frame's light",
                ssgi_level::Name(level), numbers.overridden ? " with debug overrides" : "", g.strength, g.limit,
                g.reach, g.far_steps, g.cap);
  }
  g.radius = float(std::clamp(larecomp::settings::mcla_gpu_ssgi_radius.Get(), 0.5, 3.0));
  g.apply_view = uint32_t(std::clamp(larecomp::settings::mcla_gpu_ssgi_view.Get(), 0, 6));
  g.thickness = ssgi_level::Thickness(level, larecomp::settings::mcla_gpu_ssgi_test_thickness.Get());
  g.facing = float(std::clamp(larecomp::settings::mcla_gpu_ssgi_test_facing.Get(), 0.0, 1.0));
  g.view_gain = float(std::clamp(larecomp::settings::mcla_gpu_ssgi_test_view_gain.Get(), 0.1, 16.0));
  g.view = uint32_t(std::clamp(larecomp::settings::mcla_gpu_ssgi_test_view.Get(), 0, 9));
  g.history = uint32_t(std::clamp(larecomp::settings::mcla_gpu_ssgi_test_history.Get(), 2, 64));
  // The clip box of the bounce's history: the setting's width and a share of the history's own value, or the first
  // version's 1.25 deviations alone (ssgi_stable.h).
  const bool stable = larecomp::settings::mcla_gpu_ao_stable.Get();
  g.clamp_width = stable ? float(std::clamp(larecomp::settings::mcla_gpu_ssgi_test_history_clamp.Get(), 0.25, 8.0))
                         : ssgi_stable::kFirstClipWidth;
  g.clip_history = stable ? ssgi_stable::kClipHistoryShare : ssgi_stable::kFirstClipHistoryShare;
  g.atrous = uint32_t(std::clamp(larecomp::settings::mcla_gpu_ssgi_test_atrous.Get(), 0, 3));
  if (g.view != 0) {
    plan->view = 0;  // instead of the other debug views: they are of the plain passes
    g.apply_view = 0;  // the test's own pictures come first
  } else if (g.apply_view != 0) {
    plan->view = 0;
  }
  // The apply with the bounce: always (the visibility comes from the same image), except where the
  // occlusion's or the contact shadows' debug view asks for the plain apply, or the test shows a picture
  // of its own; a strength of 0 is the test as it was (the plain apply, the bitmask's visibility).
  g.apply = g.view == 0 && (g.apply_view != 0 || (g.strength > 0.0f && plan->view == 0));
}

bool AmbientOcclusion::PrepareGi(const ResolveCache::Summary& summary,
                                 plume::RenderCommandList* list, const Plan& plan,
                                 EdramTargets::Target** colour, uint32_t* colour_slot) {
  EdramTargets::Target& depth = *summary.source;
  // The main view's colour: the identity of the draws that wrote the depth, at the same samples and
  // scale (RecordApply finds it the same way).
  EdramKey key;
  key.base_tiles = temporal::kMainColorBase;
  key.pitch = temporal::kMainPitch;
  key.depth = 0;
  key.format = uint8_t(xe::ColorRenderTargetFormat::k_2_10_10_10_FLOAT);
  key.samples = summary.source_key.samples;
  std::string why;
  const EdramTargets::Target* found = edram_->Find(key);
  EdramTargets::Target* target = nullptr;
  uint32_t slot = kNoSlot;
  if (!found || !found->texture) {
    why = std::format("the main view's colour target {} {}", DescribeEdramKey(key),
                      !found ? "does not exist" : "has no texture");
  } else if (found->host_samples != depth.host_samples || found->scale != depth.scale) {
    why = std::format("the main view's colour target {} differs from the depth (samples {} against "
                      "{}, scale {}x against {}x)",
                      DescribeEdramKey(key), found->host_samples, depth.host_samples, found->scale,
                      depth.scale);
  } else {
    bool unset = false;
    uint32_t stencil = 0;
    target = edram_->Get(key, found->height, found->scale, 0, list, &unset);
    if (!target || !edram_->SampleSlots(*target, &slot, &stencil)) {
      why = "the main view's colour target could not be read as a texture";
    }
  }
  if (why.empty()) {
    // The pipelines (made here on first use: the test's are never listed ahead) and the images.
    const bool ms = depth.host_samples > 1;
    plume::RenderPipeline* main = MainGiPipeline(plan.gi);
    // The colour chain's passes are the shared screen products' (their pipelines, ChainReady), or this class's own with the old path. A pass the frame does not draw stands in with `main`.
    const bool colour_ready = Extracting() ? screen_->ChainReady(screen::extract::KindsFor(false, false, false, true, ms, false))
                                           : (Pipeline(ms ? kVColorMs : kVColor) != nullptr && Pipeline(kVColorMip) != nullptr);
    plume::RenderPipeline* view = plan.gi.view != 0 ? Pipeline(GiViewVariant(depth.host_samples)) : main;
    plume::RenderPipeline* denoise = plan.gi.quarter ? main : Pipeline(kVDenoiseGi);
    plume::RenderPipeline* temporal = Pipeline(ms ? kVTemporalGiMs : kVTemporalGi);
    plume::RenderPipeline* atrous = plan.gi.quarter || plan.gi.atrous != 0 ? Pipeline(kVAtrous) : main;
    const bool guides_ready = !plan.gi.quarter || (Pipeline(ms ? kVDepthMs : kVDepth) && Pipeline(kVMip));
    plume::RenderPipeline* apply =
        plan.gi.apply ? Pipeline(GiApplyVariant(plan.gi.apply_view != 0, depth.host_samples)) : main;
    if (!main || !colour_ready || !view || !denoise || !temporal || !atrous || !apply || !guides_ready) {
      why = "a pipeline of the test could not be made";
    } else if (!EnsureGiImages(plan)) {
      why = "an image of the test could not be made";
    }
  }
  if (!why.empty()) {
    if (!gi_failed_logged_) {
      gi_failed_logged_ = true;
      REXLOG_ERROR("[gpu] ssgi: no bounce light test in the frames that cannot have it (the occlusion "
                   "runs as usual): {} (reported once)",
                   why);
    }
    return false;
  }
  *colour = target;
  *colour_slot = slot;
  return true;
}

bool AmbientOcclusion::EnsureGiImages(const Plan& plan) {
  if (!passes_ || !screen_) {
    return false;
  }
  const screen::extract::Frame frame = GiFrame(plan);
  const auto [width, height] = frame.traced;
  const uint32_t colour_sizes[screen::kColourPreLevels][2] = {
      {width, height}, {frame.level[0][0], frame.level[0][1]}, {frame.level[1][0], frame.level[1][1]}};
  bool ok = screen_->EnsureColourPre(colour_sizes, kGiFormat) &&
      passes_->EnsureImage(gi_dn_, width, height, kGiFormat, "ssgi denoised") &&
      passes_->EnsureImage(gi_hist_[0], width, height, kGiFormat, "ssgi history 0") &&
      passes_->EnsureImage(gi_hist_[1], width, height, kGiFormat, "ssgi history 1");
  if (ok && plan.gi.quarter) {
    screen_->ReleaseDepthHistory();  // the independent trace has its own depth pair
    constexpr auto guide_format = plume::RenderFormat::R32_FLOAT;
    constexpr auto mip_format = plume::RenderFormat::R16_FLOAT;
    ok = passes_->EnsureImage(gi_depth_[0], width, height, guide_format, "ssgi quarter depth 0") &&
         passes_->EnsureImage(gi_depth_[1], width, height, guide_format, "ssgi quarter depth 1") &&
         passes_->EnsureImage(gi_depth_mip_[0], frame.level[0][0], frame.level[0][1], mip_format, "ssgi depth 1/2") &&
         passes_->EnsureImage(gi_depth_mip_[1], frame.level[1][0], frame.level[1][1], mip_format, "ssgi depth 1/4");
  } else if (ok) {
    ok = screen_->EnsureDepthHistory(width, height);
    for (HostImage* image : {&gi_depth_[0], &gi_depth_[1], &gi_depth_mip_[0], &gi_depth_mip_[1], &gi_normal_}) {
      passes_->ReleaseImage(*image);
    }
  }
  if (!ok) {
    quarter_history_.valid = false;
  }
  // The picture of the history weight (debug view 9, or the occlusion's own view 6 while the test runs),
  // made only while one of them is shown.
  if (ok && (plan.gi.view == 9u || (plan.SharedGi() && plan.view == 6u))) {
    ok = passes_->EnsureImage(gi_weight_, width, height, kGiFormat, "ssgi history weight");
  } else if (gi_weight_.texture) {
    passes_->ReleaseImage(gi_weight_);
  }
  if (!ok) {
    return false;
  }
  if (CanAliasGiContact(plan)) {
    using Desc = plume::RenderTextureDesc;
    constexpr auto flags = plume::RenderTextureFlag::RENDER_TARGET;
    HostImage& scratch = plan.SplitContact() ? contact_raw_ : raw_;
    if (passes_->EnsureAliasedTargets(
            gi_, Desc::Texture2D(plan.ao[0], plan.ao[1], 1, kGiFormat, flags),
            "ssgi visibility and bounce", scratch,
            Desc::Texture2D(plan.contact_size[0], plan.contact_size[1], 1, plume::RenderFormat::R16_FLOAT, flags),
            "ao contact visibility")) {
      return true;
    }
  }
  return passes_->EnsureImage(gi_, plan.ao[0], plan.ao[1], kGiFormat, "ssgi visibility and bounce");
}

void AmbientOcclusion::ReleaseGiImages() {
  if (!passes_) {
    return;
  }
  if (screen_) {
    screen_->ReleaseColourPre();
  }
  if (screen_) {
    screen_->ReleaseDepthHistory();
  }
  for (HostImage* image : {&gi_, &gi_dn_, &gi_hist_[0], &gi_hist_[1], &gi_weight_,
                           &gi_depth_[0], &gi_depth_[1], &gi_depth_mip_[0], &gi_depth_mip_[1], &gi_normal_}) {
    if (image->texture) {
      passes_->ReleaseImage(*image);
    }
  }
  quarter_history_ = {};
  // A history of the test's kind goes with its images (a plain history is made again when it is asked for).
  if (history_gi_) {
    history_valid_ = false;
    history_gi_ = false;
  }
}

HostImage& AmbientOcclusion::Colour(uint32_t level) const {
  return screen_->ColourPre(level);
}

HostImage& AmbientOcclusion::Depth(uint32_t level) const {
  return screen_->Depth(level);
}

HostImage& AmbientOcclusion::DepthFull() const {
  return screen_->DepthFull();
}

HostImage& AmbientOcclusion::DepthPrev() const {
  return screen_->DepthHistory();
}

HostImage& AmbientOcclusion::NormalImage() const {
  return screen_->Normal();
}

HostImage& AmbientOcclusion::NormalFullImage() const {
  return screen_->NormalFull();
}

bool AmbientOcclusion::Extracting() const {
  return screen_ && screen_->extract_on();
}

screen::extract::NormalRecipe AmbientOcclusion::NormalRecipeFor(const NormalPlan& normals) const {
  screen::extract::NormalRecipe recipe;
  recipe.plane_slot = normals.plane_slot;
  recipe.material_code = normals.material_code;
  recipe.plane_samples = normals.plane_samples;
  recipe.plane_sample0 = normals.plane_sample0;
  recipe.plane_size[0] = normals.plane_size[0];
  recipe.plane_size[1] = normals.plane_size[1];
  recipe.agree_cos = normals.agree_cos;
  for (int k = 0; k < 4; ++k) {
    recipe.rows_x[k] = normals.rows.x[k];
    recipe.rows_y[k] = normals.rows.y[k];
    recipe.rows_z[k] = normals.rows.z[k];
  }
  return recipe;
}

screen::extract::ColourRecipe AmbientOcclusion::ColourRecipeFor(const Plan& plan, const Push& base, const EdramTargets::Target& colour,
                                                                          uint32_t colour_slot, uint32_t quarter_normal) const {
  screen::extract::ColourRecipe recipe;
  recipe.colour_slot = colour_slot;
  recipe.host_samples = colour.host_samples;
  // Each sample capped at a multiple of the frame's ambient + sun (ao_color_ps.hlsl): the frame's lumas are in the frame block (light.w the ambient's, extra.x the sun's).
  recipe.cap = ssgi_light::RadianceCap(plan.gi.cap, base.light[3], base.extra[0]);
  recipe.source_start = ssgi_light::SourceStart(base.light[3], base.extra[0]);
  // Half size (above 1080 lines): the texel is the mean of the 2x2 pixels' one sample each, the depth's own host sample, not of every sample of them (the bounce is a smooth signal, blurred and
  // filtered over many pixels after this; half the colour target's reads).
  recipe.one_sample = colour.host_samples > 1 && (plan.gi.quarter || plan.OneSampleColour());
  recipe.quarter = plan.gi.quarter;
  if (recipe.quarter) {
    recipe.matched_depth_slot = gi_depth_[1u - quarter_history_.index].slot;
  }
  recipe.sample = base.slots[1];
  if (!recipe.quarter && plan.gi.cabin_id != 0u) {
    recipe.match_depth = true;
    recipe.matched_depth_slot = Depth(0).slot;
  }
  // screen-space bounce light (ssgi_lights.h): with a usable history (the AO's own: the same camera motion, the same depth history) and the last frame's two light captures, the level 0 pass also takes the last frame's light.
  // The history is chosen here as the accumulation pass chooses it below (ChooseHistory is a pure function of the frame's state, so the two agree).
  if (plan.gi.on && plan.gi.lights && screen_ && Extracting()) {
    const HostImage& previous = recipe.quarter ? gi_depth_[quarter_history_.index] : DepthPrev();
    const HistoryUse use = recipe.quarter ? ChooseQuarterHistory(plan) : ChooseHistory(plan);
    const screen::extract::Frame gi_frame = GiFrame(plan);
    const ScreenShared::LightHistory last = screen_->LightHistoryFor(
        trigger_pause_, gi_frame.traced[0], gi_frame.traced[1], use.on && previous.texture);
    if (last.usable) {
      screen::extract::ColourRecipe::Lights& lights = recipe.lights;
      lights.on = true;
      lights.post_slot = last.post_slot;
      lights.pre_slot = last.pre_slot;
      lights.depth_slot = recipe.quarter ? recipe.matched_depth_slot : Depth(0).slot;
      lights.depth_prev_slot = previous.slot;
      lights.normal_slot = recipe.quarter ? quarter_normal : normals_.ao_slot;
      // The camera's motion into the last frame in this renderer's view space (x right, y up, z forward: S G S with S = diag(1, 1, -1, 1)), the three rows of the 3x4 as the accumulation pass is given them
      // (FillPush's lin, shape, light there; lin, light, extra in the colour pass).
      for (int k = 0; k < 4; ++k) {
        for (int j = 0; j < 3; ++j) {
          const double sign = ((k == 2) != (j == 2)) ? -1.0 : 1.0;
          lights.motion[j * 4 + k] = float(sign * use.motion.m[k][j]);
        }
      }
      const float* tan_half = recipe.quarter ? quarter_history_.tan_half : history_tan_;
      lights.tan_prev[0] = tan_half[0];
      lights.tan_prev[1] = tan_half[1];
      lights.gain = plan.gi.lights_gain;
      lights.cap_floor = plan.gi.lights_floor;
      if (!lights_logged_) {
        lights_logged_ = true;
        REXLOG_INFO("[gpu] ssgi: the first colour chain that took the last frame's world lights, reprojected with "
                    "the camera's motion from {} (mcla_gpu_ssgi_lights, gain {:.3g}, cap floor {:.3g}; reported once)",
                    PoseName(use.pose), double(plan.gi.lights_gain), double(plan.gi.lights_floor));
      }
    }
  }
  return recipe;
}

screen::extract::Frame AmbientOcclusion::ExtractFrame(const Plan& plan) const {
  screen::extract::Frame frame;
  for (uint32_t axis = 0; axis < 2; ++axis) {
    frame.traced[axis] = plan.ao[axis];
    frame.level[0][axis] = plan.level[0][axis];
    frame.level[1][axis] = plan.level[1][axis];
    frame.render[axis] = plan.render[axis];
  }
  frame.levels = plan.occlusion || plan.probe;  // the coarser levels are the occlusion's (and the census probe's); the contact shadows read level 0 only
  frame.full = plan.SplitContact();             // the contact shadows keep the picture's size beside a half size trace (their march needs the apply: contact on implies it)
  return frame;
}

screen::extract::Frame AmbientOcclusion::GiFrame(const Plan& plan) const {
  screen::extract::Frame frame = ExtractFrame(plan);
  if (plan.gi.quarter) {
    for (int axis = 0; axis < 2; ++axis) {
      frame.traced[axis] = ao_size::Quarter(plan.render[axis]);
      frame.level[0][axis] = ao_size::Half(frame.traced[axis]);
      frame.level[1][axis] = ao_size::Quarter(frame.traced[axis]);
    }
  }
  return frame;
}

uint32_t AmbientOcclusion::RecordGiGuides(plume::RenderCommandList* list, const ResolveCache::Summary& summary,
                                          const Plan& plan, const Push& base) {
  //
  if (!list || !summary.source || !passes_ || !pass_timing_) {
    return 0u;
  }
  const screen::extract::Frame frame = GiFrame(plan);
  HostImage& depth = gi_depth_[1u - quarter_history_.index];
  const bool ms = summary.source->host_samples > 1;
  plume::RenderPipeline* depth_pipeline = Pipeline(ms ? kVDepthMs : kVDepth);
  plume::RenderPipeline* mip = Pipeline(kVMip);
  if (!depth_pipeline || !mip) {
    return 0u;
  }
  Push guide = screen::extract::DepthPush(base, frame, summary.stencil_slot, true);
  guide.slots2[2] = ssgi_level::kQuarterFlag;
  guide.lens[2] *= plan.gi.radius;
  pass_timing_->Mark(list, "ssgi depth");
  DrawPass(list, depth, depth_pipeline, guide);
  DrawPass(list, gi_depth_mip_[0], mip, screen::extract::DepthMipPush(guide, frame, 1, depth.slot));
  DrawPass(list, gi_depth_mip_[1], mip, screen::extract::DepthMipPush(guide, frame, 2, gi_depth_mip_[0].slot));

  if (!normals_.occlusion) {
    if (gi_normal_.texture) {
      passes_->ReleaseImage(gi_normal_);
    }
    return 0u;
  }
  plume::RenderPipeline* normal_pipeline = pipelines_[normals_.plane_samples > 1 ? kVNormalMs : kVNormal].get();
  if (!normal_pipeline ||
      !passes_->EnsureImage(gi_normal_, depth.width, depth.height, plume::RenderFormat::R16G16_UNORM, "ssgi normals")) {
    return 0u;
  }
  Push normal = screen::extract::NormalPush(guide, frame, NormalRecipeFor(normals_), depth.slot);
  normal.extra[0] = float(plan.render[0]);
  normal.extra[1] = float(plan.render[1]);
  pass_timing_->Mark(list, "ssgi normals");
  DrawPass(list, gi_normal_, normal_pipeline, normal);
  return gi_normal_.slot;
}

AmbientOcclusion::HistoryUse AmbientOcclusion::ChooseQuarterHistory(const Plan& plan) const {
  HistoryUse use;
  if (!ssgi_stable::QuarterHistoryMatches(quarter_history_.valid, quarter_history_.frame, frame_,
                                        quarter_history_.render, plan.render) ||
      quarter_history_.world != trigger_world_ || quarter_history_.mode != plan.gi.mode ||
      quarter_history_.cabin_id != plan.gi.cabin_id || quarter_history_.far_steps != plan.gi.FarStepsSent() ||
      quarter_history_.sample_key != plan.gi.sample_key) {
    return use;
  }
  bool cut = false;
  use.on = FrameMotion(&use.motion, &use.pose, &cut) && !cut;
  return use;
}

void AmbientOcclusion::RecordQuarterGi(plume::RenderCommandList* list, const Plan& plan, const Push& base,
                                        uint32_t stencil_slot, bool ms, uint32_t normal_slot, uint32_t vehicle_slot,
                                        HostImage*& history, HostImage*& bounce) {
  if (!list || !pass_timing_ || !screen_) {
    return;
  }
  plume::RenderPipeline* main = MainGiPipeline(plan.gi);
  plume::RenderPipeline* temporal = Pipeline(ms ? kVTemporalGiMs : kVTemporalGi);
  plume::RenderPipeline* spatial = Pipeline(kVAtrous);
  if (!main || !temporal || !spatial) {
    return;
  }
  const uint32_t in = quarter_history_.index;
  const uint32_t out = 1u - in;
  const HostImage& depth = gi_depth_[out];

  Push trace = base;
  trace.sizes[0] = trace.sizes[2] = float(depth.width);
  trace.sizes[1] = trace.sizes[3] = float(depth.height);
  trace.slots[0] = Colour(0).slot;
  trace.slots[1] = Colour(1).slot;
  trace.slots[2] = depth.slot;
  trace.slots[3] = gi_depth_mip_[0].slot;
  trace.slots2[0] = gi_depth_mip_[1].slot;
  // The blue tile's R2 shift has a longer period than the bounce's history.
  trace.slots2[1] = ao_stable::NoiseCode(scene_noise::NoiseIndex(frame_), false, true);
  const uint32_t slices = plan.gi.fewer ? ssgi_level::kQuarterHighSlices : ao_fast::kUltraSlices;
  const uint32_t steps = plan.gi.fewer ? ssgi_level::kQuarterHighSteps : ao_fast::kUltraSteps;
  const uint32_t far_steps = plan.gi.FarStepsSent();
  trace.slots2[2] = ssgi_level::kQuarterFlag | (slices << 8) | (steps << 12) | (far_steps << kGiFarStepsShift);
  trace.slots2[3] = Colour(2).slot;
  trace.lin[1] = float(normal_slot);
  trace.lin[2] = plan.gi.cabin_id != 0u ? 1.0f : 0.0f;
  trace.lens[2] *= plan.gi.radius;
  trace.shape[2] = plan.gi.thickness;
  trace.shape[3] = plan.gi.facing;
  trace.extra[0] = look_.car_reach;
  trace.extra[3] = plan.gi.reach;
  pass_timing_->Mark(list, "ssgi visibility");
  passes_->ActivateAliasedTarget(list, gi_);
  DrawPass(list, gi_, main, trace);

  const HistoryUse use = ChooseQuarterHistory(plan);
  Push accum = base;
  std::copy_n(trace.sizes, 4, accum.sizes);
  accum.slots[0] = vehicle_slot;
  accum.slots[1] = ao_gbuffer::PackHigh(base.slots[1], normal_slot);
  accum.slots[2] = gi_.slot;
  accum.slots[3] = depth.slot;
  accum.slots2[0] = use.on ? gi_hist_[in].slot : depth.slot;
  accum.slots2[1] = use.on ? gi_depth_[in].slot : depth.slot;
  accum.slots2[2] = ssgi_level::kQuarterFlag |
                    (ssgi_stable::ClipHistoryCode(plan.gi.clip_history) << ssgi_stable::kClipHistoryShift) |
                    (use.on ? kHistoryFlag : 0u) | (trigger_pause_ ? kVehiclesAsWorldFlag : 0u);
  accum.slots2[3] = stencil_slot;
  accum.lens[2] = float(plan.gi.history);
  accum.lens[3] = plan.gi.clamp_width;
  accum.extra[0] = quarter_history_.tan_half[0];
  accum.extra[2] = quarter_history_.tan_half[1];
  for (int k = 0; k < 4; ++k) {
    accum.lin[k] = float((k == 2 ? -1.0 : 1.0) * use.motion.m[k][0]);
    accum.shape[k] = float((k == 2 ? -1.0 : 1.0) * use.motion.m[k][1]);
    accum.light[k] = float((k == 2 ? 1.0 : -1.0) * use.motion.m[k][2]);
  }
  pass_timing_->Mark(list, "ssgi temporal");
  if (plan.gi.view == 9u) {
    accum.slots2[2] |= 6u;
    DrawPass(list, gi_weight_, temporal, accum);
    accum.slots2[2] &= ~0xFFu;
  }
  DrawPass(list, gi_hist_[out], temporal, accum);

  Push filter = base;
  std::copy_n(trace.sizes, 4, filter.sizes);
  filter.slots[2] = gi_hist_[out].slot;
  filter.slots[3] = depth.slot;
  filter.slots2[2] = ssgi_level::kQuarterFlag;
  filter.slots2[3] = normal_slot;
  pass_timing_->Mark(list, "ssgi a-trous");
  DrawPass(list, gi_dn_, spatial, filter);
  history = &gi_hist_[out];
  bounce = &gi_dn_;

  quarter_history_ = {frame_, out, {plan.render[0], plan.render[1]}, {base.lens[0], base.lens[1]},
                      trigger_world_, plan.gi.mode, plan.gi.cabin_id, far_steps, plan.gi.sample_key, true};
  gi_history_runs_ += use.on;
  const uint32_t log_key = (uint32_t(trigger_world_) << 8) | (uint32_t(plan.gi.mode) << 4) | far_steps;
  if (gi_quarter_logged_[0] != depth.width || gi_quarter_logged_[1] != depth.height || gi_quarter_logged_[2] != log_key) {
    gi_quarter_logged_[0] = depth.width;
    gi_quarter_logged_[1] = depth.height;
    gi_quarter_logged_[2] = log_key;
    REXLOG_INFO("[gpu] ssgi: quarter trace {} {}x{} for {}x{} in {}, {}x{} near taps and {} far steps per side, {} history frames, one bilateral pass",
                ModeName(plan.gi.mode), depth.width, depth.height, plan.render[0], plan.render[1], menu_world::Name(trigger_world_), slices, steps, far_steps, plan.gi.history);
  }
}

void AmbientOcclusion::RecordColourChain(plume::RenderCommandList* list, const Plan& plan,
                                         const Push& base, EdramTargets::Target& colour,
                                         uint32_t colour_slot) {
  // The colour target is read as a texture: after the opaque draws it is in its write layout; the
  // apply pass (or the game's next draw) moves it back.
  edram_->Transition(list, colour, plume::RenderTextureLayout::SHADER_READ);
  if (plan.gi.quarter) {
    pass_timing_->Mark(list, "ssgi colour chain");
    const bool ms = colour.host_samples > 1;
    const screen::extract::Frame frame = GiFrame(plan);
    const auto recipe = ColourRecipeFor(plan, base, colour, colour_slot);
    DrawPass(list, Colour(0), Pipeline(ms ? kVColorMs : kVColor), screen::extract::ColourLevel0Push(base, frame, recipe));
    plume::RenderPipeline* mip = Pipeline(kVColorMip);
    DrawPass(list, Colour(1), mip, screen::extract::ColourMipPush(base, frame, 1, Colour(0).slot));
    DrawPass(list, Colour(2), mip, screen::extract::ColourMipPush(base, frame, 2, Colour(1).slot));
    return;
  }
  pass_timing_->Mark(list, "ssgi colour chain");
  const bool ms = colour.host_samples > 1;
  // Level 0: the colour target's mean over the pixels and samples a texel covers, each sample capped at
  // a multiple of the frame's ambient + sun (ao_color_ps.hlsl).
  Push push = base;
  push.slots2[2] &= ~0xFFu;  // no debug view
  push.slots[0] = colour_slot;
  push.slots[1] = colour.host_samples;
  push.sizes[0] = float(plan.ao[0]);
  push.sizes[1] = float(plan.ao[1]);
  push.sizes[2] = float(plan.render[0]);
  push.sizes[3] = float(plan.render[1]);
  push.shape[0] = ssgi_light::RadianceCap(plan.gi.cap, base.light[3], base.extra[0]);
  push.shape[1] = ssgi_light::SourceStart(base.light[3], base.extra[0]);
  if (ms && plan.OneSampleColour()) {
    // Half size (above 1080 lines): the texel is the mean of the 2x2 pixels' one sample each, the depth's own host sample, not of every
    // sample of them (the bounce is a smooth signal, blurred and filtered over many pixels after this; half the colour target's reads).
    push.slots2[2] |= kColourOneSampleFlag;
    push.slots2[0] = base.slots[1];
  }
  if (plan.gi.cabin_id != 0u) {
    push.slots2[2] |= interior_camera::kSsgiMatchColour;
    push.slots2[0] = base.slots[1];
    push.slots2[1] = Depth(0).slot;
  }
  DrawPass(list, Colour(0), Pipeline(ms ? kVColorMs : kVColor), push);
  // The coarser levels, one pass each, as the depth chain's.
  plume::RenderPipeline* mip = Pipeline(kVColorMip);
  push = base;
  push.slots2[2] &= ~0xFFu;
  push.slots[2] = Colour(0).slot;
  push.sizes[0] = float(plan.level[0][0]);
  push.sizes[1] = float(plan.level[0][1]);
  push.sizes[2] = float(plan.ao[0]);
  push.sizes[3] = float(plan.ao[1]);
  DrawPass(list, Colour(1), mip, push);
  push.slots[2] = Colour(1).slot;
  push.sizes[0] = float(plan.level[1][0]);
  push.sizes[1] = float(plan.level[1][1]);
  push.sizes[2] = float(plan.level[0][0]);
  push.sizes[3] = float(plan.level[0][1]);
  DrawPass(list, Colour(2), mip, push);
}

// ---------------------------------------------------------------------------
// the census's depth statistic
// ---------------------------------------------------------------------------

void AmbientOcclusion::RecordProbe(plume::RenderCommandList* list, const Plan&) {
  if (probe_busy_) {
    return;
  }
  // A nearest-depth mip cannot measure the farthest visible receiver.
  // The shadow ledger's depth run is separate from the timed A/B.
  //
  const uint32_t level_shift = larecomp::settings::mcla_gpu_shadow_ledger.Get() ? 0 : 2;
  HostImage& level = Depth(level_shift);
  if (!list || !level.texture || !device_ || !frames_) return;
  const uint32_t width = level.width;
  const uint32_t height = level.height;
  const uint32_t row_bytes = (width * 2 + 255) / 256 * 256;  // R16_FLOAT, rows 256-aligned
  const uint64_t bytes = uint64_t(row_bytes) * height;
  if (!probe_buffer_ || probe_buffer_bytes_ < bytes) {
    probe_buffer_ = device_->CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(bytes),
                                          "ao census readback");
    probe_buffer_bytes_ = probe_buffer_ ? bytes : 0;
    if (!probe_buffer_) {
      return;
    }
  }
  list->barriers(plume::RenderBarrierStage::COPY,
                 plume::RenderTextureBarrier(level.texture.get(),
                                             plume::RenderTextureLayout::COPY_SOURCE));
  level.layout = plume::RenderTextureLayout::COPY_SOURCE;  // the next DrawPass moves it on
  list->copyTextureRegion(
      plume::RenderTextureCopyLocation::PlacedFootprint(probe_buffer_.get(),
                                                        plume::RenderFormat::R16_FLOAT, width,
                                                        height, 1, row_bytes / 2, 0),
      plume::RenderTextureCopyLocation::Subresource(level.texture.get()));
  probe_busy_ = true;
  ++probes_done_;
  const uint64_t frame = frame_;
  const uint64_t generation = generation_;
  const uint32_t row_texels = row_bytes / 2;
  frames_->RetireAction([this, frame, generation, width, height, row_texels, level_shift] {
    ProcessProbe(frame, generation, width, height, row_texels, level_shift);
  });
}

void AmbientOcclusion::ProcessProbe(uint64_t frame, uint64_t generation, uint32_t width,
                                    uint32_t height, uint32_t row_texels, uint32_t level_shift) {
  probe_busy_ = false;
  if (generation != generation_ || !probe_buffer_ || width == 0 || height == 0) {
    return;
  }
  const void* mapped = probe_buffer_->map();
  if (!mapped) {
    REXLOG_ERROR("{} depth statistic of frame {}: the readback could not be mapped", kPrefix, frame);
    return;
  }
  std::vector<float> values(size_t(width) * height);
  const uint16_t* source = static_cast<const uint16_t*>(mapped);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      values[size_t(y) * width + x] = HalfToFloat(source[size_t(y) * row_texels + x]);
    }
  }
  probe_buffer_->unmap();

  // Sky and distances over the whole picture, and over its thirds: outdoors the road at the bottom
  // of the picture is nearer than the middle (the guest's 1 near / 0 far, linearised with the
  // lens, gives that), and the sky is at the top.
  struct Third {
    uint64_t count = 0;
    uint64_t sky = 0;
    double sum = 0.0;
  };
  Third thirds[3];
  std::vector<float> sample;
  sample.reserve(16384);
  const size_t stride = std::max<size_t>(values.size() / 16384, 1);
  uint64_t sky = 0;
  float max_non_sky = 0.0f;
  for (uint32_t y = 0; y < height; ++y) {
    Third& third = thirds[std::min(3u * y / height, 2u)];
    for (uint32_t x = 0; x < width; ++x) {
      const float t = values[size_t(y) * width + x];
      ++third.count;
      if (!(t < 0.5f * kSkyDistance)) {
        ++third.sky;
        ++sky;
      } else {
        third.sum += double(t);
        max_non_sky = std::max(max_non_sky, t);
        if ((size_t(y) * width + x) % stride == 0) {
          sample.push_back(t);
        }
      }
    }
  }
  const auto share = [](uint64_t part, uint64_t whole) {
    return whole ? 100.0 * double(part) / double(whole) : 0.0;
  };
  const auto mean = [](const Third& t) {
    return t.count > t.sky ? t.sum / double(t.count - t.sky) : 0.0;
  };
  float p[4] = {};  // min, median, 90th percentile, max
  if (!sample.empty()) {
    std::sort(sample.begin(), sample.end());
    p[0] = sample.front();
    p[1] = sample[sample.size() / 2];
    p[2] = sample[sample.size() * 9 / 10];
    p[3] = sample.back();
  }
  if (level_shift == 0) p[3] = max_non_sky;
  const double middle = mean(thirds[1]);
  const double bottom = mean(thirds[2]);
  const char* verdict =
      thirds[1].count == thirds[1].sky || thirds[2].count == thirds[2].sky
          ? "no ground to compare (an all-sky third)"
      : bottom < middle ? "the bottom of the picture is nearer than the middle: the guest's "
                          "1 near / 0 far holds"
                        : "the bottom of the picture is NOT nearer than the middle: look at the "
                          "convention (or this is not a street view)";
  REXLOG_INFO("{} depth statistic of frame {} (the linear depth chain's 1/{} level, {}x{}): sky "
              "{:.1f}%, distance min {:.2f} median {:.2f} 90th percentile {:.1f} max {:.1f}; top "
              "third {:.0f}% sky, mean distance of the middle third {:.1f}, of the bottom third "
              "{:.1f}: {}",
              kPrefix, frame, 1u << level_shift, width, height, share(sky, values.size()), p[0],
              p[1], p[2], p[3], share(thirds[0].sky, thirds[0].count), middle, bottom, verdict);
}

// ---------------------------------------------------------------------------
// the frame
// ---------------------------------------------------------------------------

void AmbientOcclusion::OnPresent() {
  if (rtao_)
    rtao_->OnPresent();
  pause_spell_ = pause_view_ && !play_view_ ? pause_spell_ + 1 : 0;
  if (frame_ % kVehicleLogEvery == 0 || (!vehicles_first_logged_ && vehicles_.table_frames != 0)) {
    vehicles_first_logged_ = vehicles_first_logged_ || vehicles_.table_frames != 0;
    LogVehicleSummary();
  }
  if (census_every_ != 0 && frame_had_main_view_) {
    Census();
  }
  if (frame_ != 0 && frame_ % kNormalLogEvery == 0) {
    // What the G-buffer's normals did over the frames that ran the passes since the last line, and why the others went without (ao_gbuffer.h Why).
    uint64_t total = 0;
    for (const uint64_t count : normal_why_frames_) {
      total += count;
    }
    if (total != 0) {
      std::string others;
      for (uint32_t i = 1; i < uint32_t(ao_gbuffer::Why::kCount); ++i) {
        if (normal_why_frames_[i] != 0) {
          others += std::format("{}{} {}", others.empty() ? "" : "; ", normal_why_frames_[i], ao_gbuffer::WhyName(ao_gbuffer::Why(i)));
        }
      }
      REXLOG_INFO("[gpu] ao: the G-buffer's normals over the last {} frames that ran the passes: used in {}{}{}", total, normal_why_frames_[0], others.empty() ? "" : ", not used in: ", others);
      normal_why_frames_.fill(0);
    }
  }
  // Nothing to compute for a second (the occlusion off, the contact shadows off or gated to nothing):
  // the images go back (they are made again by the first trigger after).
  const bool contact_working = contact_mode_ != Mode::kOff && contact_state_ == ContactState::kActive;
  if (mode_ == Mode::kOff && !contact_working && !screen_wants_) {
    if (!gfx_preset::retain_scene_resources.load(std::memory_order_relaxed) && off_frames_ < kReleaseAfterFrames && ++off_frames_ == kReleaseAfterFrames &&
        census_every_ == 0) {
      ReleaseImages();
      images_made_for_[0] = images_made_for_[1] = images_made_for_[2] = 0;
    }
  } else {
    off_frames_ = 0;
  }
  light_held_.Keep(light_votes_, LightScene(), GarageLit());  // before the frame's flags are forgotten
  anchor_seen_ = false;
  composite_seen_ = false;
  play_view_ = false;
  pause_view_ = false;
  stencil_ids_ = 0;
  frame_had_main_view_ = false;
  qualifying_resolves_ = 0;
  later_tiles_ = 0;
  wet_bins_.fill(0);
  wet_draws_ = 0;
  wet_world_bins_.fill(0);
  wet_world_draws_ = 0;
  draws_before_ = 0;
  color_draws_before_ = 0;
  draws_after_ = 0;
  depth_writes_after_ = 0;
  draws_at_anchor_ = 0;
  view4x_draws_ = 0;
  light_votes_.Clear();
  depth_clears_ = 0;
  depth_resolves_.clear();
  other_resolves_ = 0;
  lens_delta_valid_ = false;
  vs_view_inverse_draws_ = 0;
  vs_compare_valid_ = false;
  have_camera_ = false;
  trigger_camera_valid_ = false;
  trigger_pause_ = false;
  trigger_world_ = menu_world::World::kNone;
  outcome_ = Outcome::kNoTrigger;
  ran_this_frame_ = false;
  applied_this_frame_ = false;
  occlusion_view_ = OcclusionView{};
  capture_ao_ = capture_bounce_ = nullptr;
  ++frame_;
}

bool AmbientOcclusion::FrameOcclusionNow(OcclusionView* out) const {
  if (!applied_this_frame_ || !occlusion_view_.valid) {
    return false;
  }
  *out = occlusion_view_;
  return true;
}

bool AmbientOcclusion::FrameLight(float ambient[3], float sun[3], double to_sun[3]) const {
  LightRaw light;
  uint32_t with_it = 0;
  if (!PickLight(&light, &with_it)) {
    return false;
  }
  float dir[3];
  DecodeLight(light, ambient, sun, dir);
  return SunDirection(to_sun);
}

bool AmbientOcclusion::FrameLinearDepth(LinearDepthView* out) const {
  if (!ran_this_frame_ || !linear_depth_image_ || !linear_depth_image_->texture) {
    return false;
  }
  out->image = linear_depth_image_;
  out->tan_half_fov[0] = linear_depth_tan_[0];
  out->tan_half_fov[1] = linear_depth_tan_[1];
  return true;
}

menu_world::World AmbientOcclusion::FrameWorld() const {
  if (play_view_ == pause_view_) {
    return menu_world::World::kNone;  // no main view in the frame, or both kinds
  }
  if (play_view_) {
    return menu_world::World::kPlay;
  }
  // This frame's own camera (the anchor has come by the end of the frame), else the last one of the kind.
  const temporal::Camera* camera =
      have_camera_ ? &camera_ : (have_previous_ && previous_pause_ ? &previous_ : nullptr);
  return menu_world::Classify(true, menu_world::LensOf(camera), (view_context::UseStampedMenu() ? view_context::Current().garage : menu_world::GarageLighting()));
}

void AmbientOcclusion::Levels(std::string* occlusion, std::string* contact, std::string* bounce) const {
  *occlusion = ModeName(mode_);
  *contact = ModeName(contact_mode_);
  if (contact_mode_ != Mode::kOff && contact_state_ == ContactState::kGated) {
    *contact += " (none now: the sun's height or the rain gates it)";  // PlanContact's gates
  }
  *bounce = !gi_active_ ? "off" : (gi_test_ ? "test" : ModeName(gi_mode_));
}

const char* AmbientOcclusion::ViewName() const {
  if (play_view_ && pause_view_) {
    return "play + pause/map (mixed)";
  }
  return pause_view_ ? "pause/map (4x)" : play_view_ ? "play" : "no main";
}

std::string AmbientOcclusion::TriggerText() const {
  const char* kind = trigger_pause_ ? "pause/map" : "play";
  switch (outcome_) {
    case Outcome::kNoTrigger:
      return "no resolve of the frame was the trigger: no occlusion";
    case Outcome::kIdle:
      return "a trigger, with the occlusion off and no depth statistic due: nothing recorded";
    case Outcome::kNoCamera:
      return std::format("a {} trigger, but no current camera from the main draws: no occlusion", kind);
    case Outcome::kTooSmall:
      return std::format("a {} trigger, but the picture is smaller than {} pixels: no occlusion",
                         kind, kMinRenderSize);
    case Outcome::kNotRecorded:
      return std::format("a {} trigger, but a pipeline or an image could not be made (see the "
                         "errors above): no occlusion", kind);
    case Outcome::kRecorded:
      break;
  }
  const char* done = applied_this_frame_ ? "passes recorded and applied to the main view's colour"
                     : mode_ == Mode::kOff   ? "the depth passes only (the census probe), nothing "
                                               "applied"
                                             : "passes recorded but the apply pass could not be "
                                               "drawn (see the errors above)";
  if (!trigger_camera_valid_) {
    return std::format("a {} trigger, {}", kind, done);
  }
  const temporal::Camera& c = trigger_camera_;
  return std::format("a {} trigger, {} with the current main draw camera (frame {}): vertical field "
                     "of view {:.3f} deg, aspect {:.4f}, near {:.4f}, far {:.1f}, camera at "
                     "({:.1f}, {:.1f}, {:.1f}); the sun direction uses the same view rotation",
                     kind, done, c.frame,
                     c.fov_y * 180.0 / 3.14159265358979323846, c.aspect, c.near_plane, c.far_plane,
                     c.position[0], c.position[1], c.position[2]);
}

void AmbientOcclusion::Census() {
  const bool main_view = play_view_ || pause_view_;
  const bool anomaly = main_view && qualifying_resolves_ != 1 && census_anomalies_logged_ < 40;
  // The first four frames of every pause/map spell are logged whatever the interval: a spell is
  // short, and its first frames are where its camera comes from.
  const bool pause_entry =
      pause_view_ && !play_view_ && pause_spell_ <= 4 && census_pause_logged_ < 40;
  const bool periodic = census_frames_logged_ < 3 || frame_ % census_every_ == 0;
  if (!anomaly && !periodic && !pause_entry) {
    return;
  }
  if (anomaly) {
    ++census_anomalies_logged_;
  }
  if (pause_entry) {
    ++census_pause_logged_;
  }
  ++census_frames_logged_;
  const std::string spell = pause_view_ && !play_view_
                                ? std::format(" (frame {} of a pause/map spell)", pause_spell_)
                                : std::string();
  REXLOG_INFO("{} frame {}{}{}: {} view, main view draws {} before the first qualifying depth "
              "resolve ({} with colour), {} after it before the anchor ({} of them write the main "
              "depth), {} after the anchor, 4x (pause/map) draws {}; qualifying resolves {} "
              "(expect exactly 1), later tiles of its picture {}; anchor draw {}; clears of the "
              "main depth {} (last z {}); resolves of other kinds {}",
              kPrefix, frame_, anomaly ? " (UNEXPECTED trigger count)" : "", spell, ViewName(),
              draws_before_, color_draws_before_, draws_after_, depth_writes_after_,
              draws_at_anchor_, view4x_draws_, qualifying_resolves_, later_tiles_,
              anchor_seen_ ? "seen" : "NOT seen", depth_clears_,
              depth_clears_ ? std::format("{}", depth_clear_z_) : std::string("none"),
              other_resolves_);
  uint32_t index = 0;
  for (const DepthResolveNote& n : depth_resolves_) {
    REXLOG_INFO("{}   depth resolve {}: caller {:#010x}, source {}, host sample {} of {}, "
                "destination {:08x} format {} {}x{}, rect ({}, {})-({}, {}), {}, {}, after {} main "
                "view draws, anchor {}: {}",
                kPrefix, index++, n.caller, DescribeEdramKey(n.source), n.host_sample,
                n.host_samples, n.dest_address, n.dest_format, n.dest_width, n.dest_height,
                n.rect[0], n.rect[1], n.rect[2], n.rect[3],
                n.inside_end_tiling ? "inside EndTiling" : "plain resolve",
                n.clears_depth ? "clears the depth after" : "no clear", n.draws_before,
                n.anchor_before ? "already drawn" : "not yet",
                n.refused == 0 ? "THE TRIGGER"
                               : std::format("not the trigger ({})", RefusalNames(n.refused)));
  }
  LightRaw picked;
  uint32_t with_it = 0;
  if (PickLight(&picked, &with_it)) {
    float ambient[3], sun[3], dir[3];
    DecodeLight(picked, ambient, sun, dir);
    float first_a[3], first_s[3], first_d[3], last_a[3], last_s[3], last_d[3];
    DecodeLight(first_light_, first_a, first_s, first_d);
    DecodeLight(last_light_, last_a, last_s, last_d);
    REXLOG_INFO("{}   light constants: {} distinct values over {} colour draws before the trigger "
                "({} draws past the table); the commonest ({} draws): PS c26 ambient {}, PS c39 sun "
                "colour {}, VS c16 the direction the light travels {} (length {:.4f}); first draw: "
                "{} {} {}; last draw: {} {} {}",
                kPrefix, light_votes_.all.count + (light_votes_.all.overflow ? 1 : 0), light_votes_.all.draws, light_votes_.all.overflow,
                with_it, Vec3(ambient), Vec3(sun), Vec3(dir), Length3(dir), Vec3(first_a),
                Vec3(first_s), Vec3(first_d), Vec3(last_a), Vec3(last_s), Vec3(last_d));
    const auto* world = light_votes_.world.Commonest();
    REXLOG_INFO("{}   light voters: c16 a direction / not, draws with no vehicle ID {} / {}, with one {} / {}; the world's "
                "commonest is carried by {} of {} world draws",
                kPrefix, light_votes_.kinds[1], light_votes_.kinds[0], light_votes_.kinds[3], light_votes_.kinds[2],
                world ? world->draws : 0, light_votes_.world.draws);
    if (have_camera_) {
      // The direction to the sun, -c16, through this frame's view (row vectors, v' = v M, the
      // game's view space looks along -z): at noon the sun is overhead, so it is up in the world
      // (y > 0) when c16 is the direction the light travels.
      double view[3] = {};
      for (int j = 0; j < 3; ++j) {
        for (int i = 0; i < 3; ++i) {
          view[j] -= double(dir[i]) * camera_.view.m[i][j];
        }
      }
      const double ambient_luma = Luma(ambient);
      const double sun_luma = Luma(sun);
      REXLOG_INFO("{}   sun: c16 is the direction the light travels, y {:+.3f}, so the direction to "
                  "the sun (-c16) has world y {:+.3f} (+ is up: a sun overhead at noon gives +) and, "
                  "in the game's view space, ({:+.3f}, {:+.3f}, {:+.3f}); luma ambient {:.4g}, "
                  "sun {:.4g}: ambient share for a surface facing the sun {:.3f}, a surface in "
                  "shade 1.000",
                  kPrefix, double(dir[1]), -double(dir[1]), view[0], view[1], view[2],
                  ambient_luma, sun_luma,
                  ambient_luma + sun_luma > 1e-9 ? ambient_luma / (ambient_luma + sun_luma) : 1.0);
    }
  } else {
    REXLOG_INFO("{}   light constants: no colour draw of the main view before the trigger", kPrefix);
  }
  if (have_camera_) {
    const temporal::Camera& c = camera_;
    REXLOG_INFO("{}   lens (the game's motion blur draw, this frame): vertical field of view {:.3f} "
                "deg, aspect {:.4f}, near {:.4f}, far {:.1f}, c62 {}x{}, camera at ({:.1f}, {:.1f}, "
                "{:.1f}) looking ({:+.3f}, {:+.3f}, {:+.3f})",
                kPrefix, c.fov_y * 180.0 / 3.14159265358979323846, c.aspect, c.near_plane,
                c.far_plane, c.width, c.height, c.position[0], c.position[1], c.position[2],
                c.forward[0], c.forward[1], c.forward[2]);
    if (lens_delta_valid_) {
      REXLOG_INFO("{}   the previous anchor's lens against this one's: "
                  "relative change fov {:.2e}, aspect {:.2e}, near {:.2e}, far {:.2e}; camera moved "
                  "{:.3f}, cosine of the turn {:.6f}",
                  kPrefix, lens_delta_[0], lens_delta_[1], lens_delta_[2], lens_delta_[3],
                  lens_delta_[4], lens_delta_[5]);
    } else {
      REXLOG_INFO("{}   no previous frame's camera of this kind of view (the frame before was "
                  "not a consecutive {} frame with a camera): no camera history",
                  kPrefix, pause_view_ ? "pause/map" : "play");
    }
  } else {
    REXLOG_INFO("{}   no camera this frame ({})", kPrefix,
                anchor_seen_ ? temporal::RejectName(reject_) : "no anchor draw");
  }
  if (have_camera_ && trigger_camera_valid_) {
    const auto& draw = trigger_camera_;
    double distance_sq = 0.0;
    for (int axis = 0; axis < 3; ++axis) {
      const double delta = draw.position[axis] - camera_.position[axis];
      distance_sq += delta * delta;
    }
    REXLOG_INFO("{}   trigger vs anchor: fov {:.6g} deg, aspect {:.6g}, near {:.6g} m, far {:.6g} m, "
                "position {:.6g} m, rotation max entry {:.6g}",
                kPrefix, std::fabs(draw.fov_y - camera_.fov_y) * 180.0 / 3.14159265358979323846,
                std::fabs(draw.aspect - camera_.aspect), std::fabs(draw.near_plane - camera_.near_plane),
                std::fabs(draw.far_plane - camera_.far_plane), std::sqrt(distance_sq),
                ao_gbuffer::RotationDifference(draw.view_inverse.m, camera_.view_inverse.m));
  }
  if (pause_view_) {
    REXLOG_INFO("{}   4x main draws: camera {}, qualifying resolves {}", kPrefix,
                trigger_cameras_.Find(frame_, temporal::kPauseSamples) ? "available" : "missing",
                qualifying_resolves_);
  }
  if (vs_compare_valid_) {
    REXLOG_INFO("{}   vertex bank: VS c12-c15 of the last colour draw before the trigger "
                "against the view inverse the anchor reads from PS c12-c15: largest entry "
                "difference {:.3e} ({}); frames compared so far: play {} of {} equal, pause/map {} "
                "of {} equal (where they agree, the frame's own camera exists in the vertex bank "
                "before the anchor)",
                kPrefix, vs_compare_diff_,
                vs_compare_diff_ <= 1e-4 ? "equal" : "DIFFERENT", vs_equal_[0], vs_compared_[0],
                vs_equal_[1], vs_compared_[1]);
  }
  REXLOG_INFO("{}   trigger: {}", kPrefix, TriggerText());
  REXLOG_INFO("{}   history: this frame's trigger {}{}; frames that used a history {}, did not: first {}, "
              "gap {}, view {}, size {}, kind {}, cut {}, cap {}; motion from the vertex constants {}, the "
              "last step {}, standing still {}; the vertex constants {} as the frame's camera",
              kPrefix,
              history_why_ == HistoryWhy::kUsed
                  ? std::format("used the history, camera motion from {}", PoseName(history_pose_))
                  : std::format("had no history: {}", HistoryWhyName(history_why_)),
              ran_this_frame_ ? "" : " (no passes recorded this frame)", history_used_,
              history_resets_[size_t(HistoryWhy::kFirst)], history_resets_[size_t(HistoryWhy::kGap)],
              history_resets_[size_t(HistoryWhy::kView)], history_resets_[size_t(HistoryWhy::kSize)],
              history_resets_[size_t(HistoryWhy::kKind)], history_resets_[size_t(HistoryWhy::kCut)],
              history_resets_[size_t(HistoryWhy::kCap)],
              pose_frames_[size_t(Pose::kVertexBank)], pose_frames_[size_t(Pose::kPredicted)],
              pose_frames_[size_t(Pose::kStill)],
              vs_pose_trusted_ ? "are trusted" : "are not trusted yet");
  REXLOG_INFO("{}   vehicles: IDs the main view wrote before this point {:#08x}; the last anchor "
              "(frame {}) gave a usable motion for {:#08x}; table rows drawn so far {} in {} frames",
              kPrefix, stencil_ids_ & ~1u, vehicle_motion_frame_,
              vehicle_motion_.valid, vehicles_.table_rows, vehicles_.table_frames);
  REXLOG_INFO("{}   occlusion: {} (mcla_gpu_ao), passes {} this frame, {} runs in all, {} frames "
              "without a current camera; pause/map view: {} runs, {} triggers without "
              "a pause/map camera; the depth "
              "statistic follows when the GPU has run its copy",
              kPrefix, ModeName(mode_), ran_this_frame_ ? "recorded" : "not recorded", runs_,
              skipped_no_lens_, pause_runs_, pause_skipped_no_lens_);
  if (contact_mode_ != Mode::kOff) {
    float wet = 0.0f;
    const bool have_wet = PickWet(&wet);
    const char* state = contact_state_ == ContactState::kActive    ? "active"
                        : contact_state_ == ContactState::kGated   ? "gated to nothing"
                        : contact_state_ == ContactState::kNoLight ? "no light constants"
                                                                   : "off";
    REXLOG_INFO("{}   contact terms: {}, {}; sun at {:.1f} degrees (gate "
                "{:.2f}), wetness VS c43.x {} (gate {:.2f}), strength {:.2f}; the game's shadow "
                "mask: a resolve into its page {} this frame; frames with contact shadows so far: "
                "{} with the mask, {} without it, {} in all",
                kPrefix, ModeName(contact_mode_), state, contact_elevation_, contact_gate_sun_,
                have_wet ? std::format("{:.1f} ({} draws)", wet, wet_draws_) : std::string("not read"),
                contact_gate_wet_, contact_strength_,
                mask_frame_ == frame_ ? "came" : "did not come", contact_mask_frames_,
                contact_no_mask_frames_, contact_runs_);
    REXLOG_INFO("{}   contact shadows on cars: a vehicle's pixel takes the sun's visibility from the game's car sun image (a resolve into its page {} this "
                "frame; mcla_gpu_contact_shadows_car_sun {}); frames so far: {} with the image, {} with 1",
                kPrefix, car_sun_frame_ == frame_ ? "came" : "did not come", larecomp::settings::mcla_gpu_contact_shadows_car_sun.Get(), car_sun_frames_,
                car_sun_none_frames_);
  }
  if (rtao_) {
    const std::string text = rtao_->CensusText();
    if (!text.empty())
      REXLOG_INFO("{}{}", kPrefix, text);
  }
  if (gi_active_ || gi_runs_ != 0) {
    REXLOG_INFO("{}   bounce light: {} (mcla_gpu_ssgi), the test {} (mcla_gpu_ssgi_test), frames recorded "
                "so far {}, {} of them with a history to lean on ({} frames at most, clip {:.2f} "
                "deviations, {} a-trous iterations); images held {:.1f} MiB",
                kPrefix, ModeName(gi_mode_), gi_test_ ? "on" : "off", gi_runs_, gi_history_runs_,
                uint32_t(std::clamp(larecomp::settings::mcla_gpu_ssgi_test_history.Get(), 2, 64)),
                std::clamp(larecomp::settings::mcla_gpu_ssgi_test_history_clamp.Get(), 0.25, 8.0),
                uint32_t(std::clamp(larecomp::settings::mcla_gpu_ssgi_test_atrous.Get(), 0, 3)),
                double(HeldBytes()) / (1024.0 * 1024.0));
  }
}

}  // namespace mcla::gpu
