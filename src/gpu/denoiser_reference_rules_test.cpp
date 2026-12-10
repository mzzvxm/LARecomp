#include "denoiser_reference_rules.h"

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <numeric>

namespace {
using namespace mcla::gpu;
using namespace denoiser_reference;

void Check(bool condition, const char* message) {
  if (condition) return;
  std::fprintf(stderr, "%s\n", message);
  std::exit(1);
}

PoseSnapshot Base() {
  PoseSnapshot snapshot;
  const auto identity = std::bit_cast<std::array<uint32_t, 12>>(
      std::array{1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f});
  snapshot.tlas = {{.generation = 1, .id = 0, .mask = 0x80, .transform = identity},
                   {.generation = 2, .id = 1, .mask = 1, .transform = identity},
                   {.generation = 3, .id = 2, .mask = 1, .transform = identity}};
  return snapshot;
}

void ActorParts() {
  const auto source = Base();
  Check(source.Compare(source, true).error.empty(), "an identical held pose must pass");
  for (const float shift : {.0009f, .0011f, .25f}) {
    auto candidate = source;
    candidate.tlas[2].transform[7] = std::bit_cast<uint32_t>(shift);
    const auto running = source.Compare(candidate, false);
    Check(running.error.empty() == (shift < .001f), "one actor part's translation must use the 1 mm source tolerance");
    Check(std::abs(running.actor_metres - shift) < 1e-8f, "measure the changed part, including a refused shift");
    Check(source.Compare(candidate, true).error.contains("actor part transform 2"), "held actor parts must be exact");
  }
  for (const float degrees : {.019f, .021f}) {
    auto candidate = source;
    const float theta = degrees * std::numbers::pi_v<float> / 180.f;
    auto m = std::bit_cast<std::array<float, 12>>(candidate.tlas[2].transform);
    m[0] = m[5] = std::cos(theta);
    m[1] = -std::sin(theta);
    m[4] = std::sin(theta);
    candidate.tlas[2].transform = std::bit_cast<std::array<uint32_t, 12>>(m);
    Check(source.Compare(candidate, false).error.empty() == (degrees < .02f), "one actor part's rotation must use the 0.02 degree tolerance");
    Check(!source.Compare(candidate, true).error.empty(), "held actor rotation must be exact");
  }
  auto candidate = source;
  candidate.tlas[2].transform[0] = std::bit_cast<uint32_t>(1.0003f);
  Check(source.Compare(candidate, false).error.contains("scale 0.0003000"), "an actor part changing scale must refuse");
  candidate = source;
  candidate.tlas[0].transform[3] = std::bit_cast<uint32_t>(.006f);
  Check(source.Compare(candidate, false).error.contains("city instance transform 0"), "a changed city transform must report its category");
  candidate.tlas[0].transform[3] = std::bit_cast<uint32_t>(.0001f);
  Check(source.Compare(candidate, true).error.contains("city instance transform 0"), "held city transforms must be exact");
  candidate.tlas[0].generation++;
  Check(source.Compare(candidate, false).error.contains("instance 0 changed mesh identity"), "a city mesh replacement cannot pass");
}

void LightingAndCamera() {
  auto source = Base();
  auto candidate = source;
  candidate.camera.position[0] = .00049f;
  Check(source.Compare(candidate, false).error.empty(), "a submillimetre source camera delta inside the limit passes");
  candidate.camera.position[0] = .00051f;
  Check(source.Compare(candidate, false).error.contains("ray camera"), "a camera delta over 0.5 mm must refuse");
  candidate = source;
  const float theta = .0021f * std::numbers::pi_v<float> / 180.f;
  candidate.camera.right[0] = std::cos(theta);
  candidate.camera.right[1] = std::sin(theta);
  Check(source.Compare(candidate, false).error.contains("ray camera"), "a camera rotation over 0.002 degrees must refuse");

  using namespace rt_world;
  auto& rows = source.lighting;
  rows[4 * kRowStatus + 1] = kWorldValid | kWorldLamps;
  rows[4 * kRowStatus + 3] = std::bit_cast<uint32_t>(1.f);
  rows[4 * kRowCounts] = rows[4 * kRowCounts + 2] = 1;
  for (size_t axis = 0; axis < 3; ++axis) rows[(5 + axis) * 4 + axis] = std::bit_cast<uint32_t>(1.f);
  source.lamps.resize(20);
  source.lamps[4 + 1] = 1;  // one lamp in the cell
  source.lamps[8] = std::bit_cast<uint32_t>(6.f);  // position in view space
  source.lamps[12] = std::bit_cast<uint32_t>(1.f); // axis
  candidate = source;
  candidate.camera.position[0] = .0003f;
  candidate.lamps[8] = std::bit_cast<uint32_t>(5.9997f);
  Check(source.Compare(candidate, false).error.empty(), "reproject a lamp before comparing its world position");
  candidate.lamps[8] = std::bit_cast<uint32_t>(5.9991f);
  Check(source.Compare(candidate, false).error.contains("lamp row 2, channel 0"), "a world lamp shift names the changed row");
  candidate = source;
  candidate.lamps[13] = std::bit_cast<uint32_t>(.00001f);
  Check(source.Compare(candidate, false).error.empty(), "a lamp axis can differ within the source tolerance");
  Check(source.Compare(candidate, true).error.contains("lamp row 3, channel 1"), "the held lamp axis must be exact");
  candidate = source;
  candidate.lamps[5] = 0;
  Check(source.Compare(candidate, false).error.contains("lamp row 1, channel 1"), "a lamp cell range must match");
  candidate = source;
  candidate.lighting[4 * kRowGrid + 2] = std::bit_cast<uint32_t>(32.f);
  Check(source.Compare(candidate, false).error.contains("lighting row 36"), "lamp grid parameters are read when lamps are active");
  candidate = source;
  candidate.lighting[4 * kRowSchedule + 1] = std::bit_cast<uint32_t>(.1f);
  candidate.lighting[4 * kRowSchedule + 3] = 6;
  candidate.lighting[4 * kRowCalibration + 3] = 5;
  candidate.textures_version = 5;
  candidate.sectors_version = 6;
  candidate.tlas.push_back(candidate.tlas.back());
  source.lighting = TraceLighting(source.lighting);
  candidate.lighting = TraceLighting(candidate.lighting);
  const auto all = source.Compare(candidate, false).error;
  Check(all.contains("ray-scene support") && all.contains("hit-sector") && all.contains("texture residency") &&
        all.contains("lighting row 47, channel 1"), "report all independent mismatches and the first changed world-light row");
  candidate = source;
  candidate.lighting[4 * kRowSchedule + 3] = 6;
  candidate.lighting[4 * kRowCalibration + 3] = 5;
  candidate.lighting[4 * kRowCounts + 3] = 50;
  candidate.lighting[4 * kRowGains + 1] = std::bit_cast<uint32_t>(.7f);
  candidate.lighting[4 * kRowLight] = std::bit_cast<uint32_t>(2.f);
  candidate.lighting[7] = std::bit_cast<uint32_t>(42.f);
  candidate.lighting[3 * 4 + 3] = std::bit_cast<uint32_t>(.5f);
  candidate.lighting[4 * 4] = std::bit_cast<uint32_t>(.047f);
  candidate.lighting[5 * 4 + 3] = std::bit_cast<uint32_t>(1.f);
  candidate.lighting = TraceLighting(candidate.lighting);
  Check(source.Compare(candidate, true).error.empty(), "sky, reflection gains and live lamp diagnostics are outside the bounce integral");
  candidate.lighting[4] = std::bit_cast<uint32_t>(4.f);
  Check(source.Compare(candidate, true).error.contains("lighting row 1"), "the sun's radiance is part of the bounce integral");
}

void SelectionAndBudget() {
  SourceSelection picks;
  using Action = SourceSelection::Action;
  Check(picks.Present(true, 100, 1) == Action::kIgnore, "first take tag is before offset 1");
  Check(picks.WantsCandidate(1), "start recording at the requested take offset");
  Check(picks.Present(false, 100, 1) == Action::kIgnore && picks.WantsCandidate(1),
        "a non-capture frame at the offset leaves the next tagged candidate eligible");
  Check(picks.Present(true, 101, 1) == Action::kSelect && picks.selected && picks.last_update == 101,
        "select the immediate next tagged candidate without waiting for the rejected fence");
  picks = {};
  picks.Present(true, 100, 1);
  Check(picks.Present(true, 102, 1) == Action::kGap, "a missing take update refuses");
  CityReadiness ready;
  ready.Observe(101, 1, 380, 7, 12);
  Check(ready.stable == 0, "reading or waiting city work prevents readiness");
  ready.Observe(102, 0, 380, 7, 12);
  ready.Observe(103, 0, 380, 7, 12);
  ready.Observe(103, 0, 380, 7, 12);
  Check(ready.stable == 2, "only consecutive rendered frames count toward readiness");
  ready.Observe(104, 0, 380, 8, 12);
  Check(ready.stable == 1, "a new sector table version restarts readiness");
  ready.Observe(105, 0, 379, 8, 12);
  Check(ready.stable == 1, "a different number of TLAS instances restarts readiness");
  ready.Observe(106, 0, 379, 8, 13);
  Check(ready.stable == 1, "a texture residency update restarts readiness");
  ready.Observe(108, 0, 379, 8, 13);
  Check(ready.stable == 1, "a missing render breaks the ready-frame streak");
  ready.Observe(109, 0, 379, 8, 13, 8192);
  Check(ready.stable == 0, "queued texture bytes block readiness even if the table has not changed");
  ready.Observe(110, 0, 379, 8, 13);
  Check(ready.stable == 1, "the streak starts again when texture work drains");
  std::array<uint32_t, 16> seeds;
  std::iota(seeds.begin(), seeds.end(), 1u);
  Check(StageProblem(seeds, 512, 0, seeds).empty(), "the initial stage starts at 512 rays");
  Check(!StageProblem(seeds, 1024, 0, seeds).empty(), "the initial stage cannot start at 1024");
  Check(StageProblem(seeds, 4096, 2048, seeds).empty(), "the ceiling is inclusive");
  Check(!StageProblem(seeds, 8192, 4096, seeds).empty(), "the ceiling refuses 8192 rays");
  auto wrong = seeds;
  wrong.back() = 17;
  Check(!StageProblem(wrong, 1024, 512, seeds).empty(), "the next stage must continue the streams");
  wrong.back() = 15;
  Check(!StageProblem(wrong, 512, 0, seeds).empty(), "a duplicate stream is refused");
  wrong.back() = 0;
  Check(!StageProblem(wrong, 512, 0, seeds).empty(), "a zero stream is refused");
}
}  // namespace

int main() {
  for (unsigned bits = 0; bits < 8; ++bits)
    Check(CanCaptureComposite(bits & 1, bits & 2, bits & 4) == (bits == 1),
          "only a bounce-only combined draw can be captured as bounce");
  Check(ApplyTargetMatches(1920, 1080, 1280, 736, 30), "a 1.5x guest-padded colour target must pass");
  Check(ApplyTargetMatches(1920, 1080, 1920, 1088, 20), "a 1x guest-padded colour target must pass");
  Check(ApplyTargetMatches(1280, 720, 1280, 720, 20), "an unpadded colour target must pass");
  Check(!ApplyTargetMatches(960, 540, 1280, 736, 30), "a larger colour target must not use grid coordinates");
  Check(!ApplyTargetMatches(1920, 1080, 1919, 1088, 20), "a smaller colour target must be refused");
  Check(!ApplyTargetMatches(1920, 1080, 1921, 1088, 20), "non-padding size changes must be refused");
  Check(!ApplyTargetMatches(0, 1080, 0, 1088, 20), "an empty grid must be refused");
  Check(!ApplyTargetMatches(1920, 1080, 1920, 1088, 0), "a missing scale must be refused");
  ActorParts();
  LightingAndCamera();
  SelectionAndBudget();
  std::puts("bounce reference pose, city readiness, source selection and sampling rules passed");
}
