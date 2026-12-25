// The clouds and sky's rules that need no device and no game. Reads the sources.
//   - their pipelines are made by the renderer's pipeline builder (host_precache.h): listed at the start when a part is on,
//     in the background when one is switched on during play, and never compiled where a frame draws.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "clouds_rules.h"

namespace {

int checks = 0, failures = 0;

void Check(bool ok, const char* what) {
  ++checks;
  if (ok) return;
  std::printf("FAIL: %s\n", what);
  ++failures;
}

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

size_t Count(const std::string& s, const std::string& what) {
  size_t n = 0;
  for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) ++n;
  return n;
}

// The body of the function whose definition starts with `head`: up to the closing brace in the first column.
std::string Body(const std::string& s, const std::string& head) {
  const size_t at = s.find(head);
  if (at == std::string::npos) return {};
  return s.substr(at, s.find("\n}", at) - at);
}

void Pipelines(const std::string& s) {
  const std::string make = Body(s, "std::unique_ptr<plume::RenderPipeline> VolumetricClouds::MakePipeline(");
  Check(!make.empty(), "there is one function that makes a clouds pipeline");
  Check(Count(s, "CreatePipeline(") == Count(make, "CreatePipeline(") && Count(make, "CreatePipeline(") != 0,
        "a graphics pipeline is made only there");
  Check(Count(s, "CreateComputePipeline(") == Count(make, "CreateComputePipeline(") && Count(make, "CreateComputePipeline(") != 0,
        "a compute pipeline is made only there");
  Check(Body(s, "void VolumetricClouds::Initialize(").find("precache().Add(") != std::string::npos,
        "a part that is on at the start lists its pipelines");
  const std::string built = Body(s, "bool VolumetricClouds::PipelinesBuilt(");
  Check(built.find("AddLive(") != std::string::npos && built.find(".Ready(") != std::string::npos,
        "a part switched on during play is made in the background and waited for without a stall");
  Check(Body(s, "void VolumetricClouds::BeginFrame(").find("PipelinesBuilt()") != std::string::npos,
        "nothing is drawn before the pipelines are done");
  const std::string stop = Body(s, "void VolumetricClouds::Shutdown(");
  Check(stop.find("precache().Stop()") < stop.find("compute_layout_.reset()"), "the builder stops before the layout goes");
}

void Panorama() {
  using mcla::gpu::clouds::WantPanorama;
  Check(WantPanorama(true, true, 0.0f, -1.0f, false), "the reflections read it, day and night");
  Check(WantPanorama(true, false, 1.0f, 0.5f, false), "the sun's glare and shafts read it with the sun up");
  Check(!WantPanorama(true, false, 1.0f, -0.2f, false), "without reflections, nothing reads it at night");
  Check(!WantPanorama(true, false, 0.0f, 0.5f, false), "nor with the clouds not dimming the sun");
  Check(WantPanorama(true, false, 0.0f, -1.0f, true), "its debug view shows it");
  Check(!WantPanorama(false, true, 1.0f, 0.5f, true), "no clouds, no panorama");
}

void Views() {
  using namespace mcla::gpu::clouds;
  using World = mcla::gpu::menu_world::World;
  Check(TakesClouds(World::kPlay) && TakesClouds(World::kPause), "the city takes clouds, in play and paused");
  Check(!TakesClouds(World::kGarage) && !TakesClouds(World::kMap), "the garage and the map take none");
  Check(ThinGameClouds(false, true, true, false), "the game's clouds are thinned under ours");
  Check(!ThinGameClouds(true, true, true, true) && !ThinGameClouds(true, false, true, true), "a mirror keeps the game's clouds");
  Check(!ThinGameClouds(false, true, false, true), "a view with none of ours keeps the game's clouds");
  Check(ThinGameClouds(false, false, false, true) && !ThinGameClouds(false, false, true, false),
        "the environment map follows its own composite");
}

void Floor() {
  using mcla::gpu::clouds::NearestCloudDistance;
  mcla::gpu::clouds::WeatherPresetSnapshot presets[2];
  presets[0].l0_alt = 900.0f;
  presets[0].l1_alt = 1800.0f;
  presets[1].l0_alt = 700.0f;
  presets[1].l1_alt = 1500.0f;
  presets[1].height_offset = -100.0f;
  Check(NearestCloudDistance(presets, 50.0f) == 550.0f, "the lowest layer of any weather, its offset counted, from the camera's height");
  Check(NearestCloudDistance(presets, 650.0f) == 0.0f, "from inside or above the layers nothing is left out");
}

// The game's order for the environment map: the left hemisphere's draws, a copy of the whole surface, the right
// hemisphere's draws, a second copy. A draw replaces what was in its columns; the sky laid over a copy's columns adds one
// to them. Every column of both hemispheres ends with the sky over it exactly once.
void Environment(const std::string& s) {
  using mcla::gpu::clouds::Columns;
  using mcla::gpu::clouds::EnvColumns;
  int sky[8];
  for (int& c : sky) c = -1;  // not drawn
  for (uint32_t copy = 0; copy < 2; ++copy) {
    for (uint32_t x = copy * 4; x < copy * 4 + 4; ++x) sky[x] = 0;
    const Columns columns = EnvColumns(copy, 8);
    for (uint32_t x = columns.begin; x < columns.end; ++x) ++sky[x];
  }
  for (int c : sky) Check(c == 1, "both hemispheres of the environment map have the sky over them once");
  const Columns third = EnvColumns(2, 8);
  Check(third.begin == third.end, "a further copy adds nothing");
  Check(Body(s, "bool VolumetricClouds::BeforeResolve(").find("EnvColumns(copy, env_w)") != std::string::npos,
        "the environment map's composite takes its columns from the copy");
}

// The renderer's ordered shutdown closes the clouds while the device, the heap and the frame ring are still there.
void Teardown(const std::string& renderer) {
  const std::string body = Body(renderer, "bool Renderer::Shutdown(");
  const size_t builders = body.find("precache().Stop()");
  const size_t clouds = body.find("clouds_.Shutdown()");
  const size_t passes = body.find("passes_.Shutdown()");
  Check(builders != std::string::npos && clouds != std::string::npos && passes != std::string::npos && builders < clouds && clouds < passes,
        "the renderer's shutdown closes the clouds, after the pipeline builders and before the host passes");
}

}  // namespace

int main(int argc, char** argv) {
  // The folder of the sources: the argument, else the one this file is in.
  const std::string dir = argc > 1 ? argv[1] : std::filesystem::path(__FILE__).parent_path().string();
  const std::string clouds = Read(dir + "/clouds.cpp");
  Check(!clouds.empty(), "clouds.cpp read");
  Pipelines(clouds);
  Floor();
  Panorama();
  Views();
  Environment(clouds);
  Teardown(Read(dir + "/renderer.cpp"));
  std::printf("clouds rules: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
