// The occlusion's normal pass (hlsl/ao_normal_ps.hlsl) on the D3D12 software adapter: the pass's own text, compiled by dxc, wrapped in a compute shader that calls its pixel
// function once for every pixel of a synthetic scene, against what the scene's geometry says each pixel's normal is. The host test (ao_gbuffer_test.cpp) runs the choice of the
// normal as C++; this runs the compiled shader, with its loads, its image edges and its push block, so a change of the pass's text that the C++ never sees shows here.
//
// The scene (96 x 64, a camera whose view space is the world's, plane texel = the surface's own normal, "pane" = a surface whose plane texel holds what is behind it):
//   A (left third)         a wall turned 40 degrees, the plane's texel holds the floor's normal: the pane over a floor; the depth's normal is the answer,
//                          except on the image's edge, where the depth's normal is the placeholder and the plane's is kept
//   B (middle, top)        a wall facing the camera, the plane's texel its own normal turned 25 degrees (a mapped surface): the plane's answer at cosine 0.7 and 0.85, refused at 0.95
//   B2 (middle, bottom)    the same wall, the texel turned 60 degrees: the depth's at 0.7, 0.85 and 0.95, the plane's at -1
//   C (right, top)         the sky: (0, 0, -1)
//   D (right, bottom)      a turned wall, the texel holds no data: the depth's
// It runs at the agreement cosines 0.7, 0.85 (the default), 0.95 and -1, and once with the agreement planted out of the shader, which the pane must show.
//
//   cmake --build <build dir> --target larecomp_ao_normal_warp_test
//   <build dir>/src/gpu/larecomp_ao_normal_warp_test [<src/gpu dir>]     (Windows; it needs WARP and the dxc of the build)
#define main ao_gbuffer_test_main
#include "ao_gbuffer_test.cpp"
#undef main
#include "warp_shader_harness.h"

#include <bit>

namespace w = warp_test;
using w::ComPtr;

namespace {

constexpr int kW = 96, kH = 64;
constexpr float kTanX = 0.9f, kTanY = 0.6f;
constexpr float kSky = 60000.0f;
constexpr float kDegrees = 3.14159265358979f / 180.0f;

gb::Vec3 Ray(int x, int y) {
  return {((float(x) + 0.5f) / float(kW) * 2.0f - 1.0f) * kTanX, (1.0f - (float(y) + 0.5f) / float(kH) * 2.0f) * kTanY, 1.0f};
}
gb::Vec3 Turned(float degrees_about_y) {  // the facing wall's normal turned about the view's up axis
  const float a = degrees_about_y * kDegrees;
  return {std::sin(a), 0.0f, -std::cos(a)};
}

struct Region {
  gb::Vec3 normal;   // the surface's normal, facing the camera
  float distance;    // the plane's distance along the view axis at the image's centre (plane: dot(normal, p) = dot(normal, (0, 0, distance)))
  bool sky = false;
  bool has_data = true;
  gb::Vec3 texel_normal;  // what the plane's texel holds (a world normal; the camera's rows are the identity)
};

struct Scene {
  std::array<Region, 5> regions;  // A, B, B2, C, D
  int RegionAt(int x, int y) const {
    if (x < 32) return 0;
    if (x < 64) return y < 32 ? 1 : 2;
    return y < 32 ? 3 : 4;
  }
};

Scene MakeScene() {
  Scene s;
  s.regions[0] = {Turned(40.0f), 8.0f, false, true, {0.0f, 1.0f, 0.0f}};
  s.regions[1] = {Turned(0.0f), 10.0f, false, true, Turned(25.0f)};
  s.regions[2] = {Turned(0.0f), 10.0f, false, true, Turned(60.0f)};
  s.regions[3] = {Turned(0.0f), 10.0f, true, true, {0.0f, 1.0f, 0.0f}};
  s.regions[4] = {gb::Normalize({-0.5f, 0.3f, -1.0f}), 12.0f, false, false, {0.0f, 1.0f, 0.0f}};
  return s;
}

float DepthOf(const Region& r, int x, int y) {
  if (r.sky) return kSky;
  const gb::Vec3 ray = Ray(x, y);
  return gb::Dot(r.normal, gb::Vec3{0.0f, 0.0f, r.distance}) / gb::Dot(r.normal, ray);
}

// The character rows of the material plane: class 12 (GB_CLASS_SKIN) on every other band of eight lines, so that each region has both kinds.
// The runs that check the chosen normal have no character: a character's pixel takes the plane's normal under another rule.
bool g_characters = false;
bool CharacterAt(int y) { return g_characters && (y / 8) % 2 == 0; }

// The x code each pixel of the last run wrote, as the R16G16_UNORM target would store it: its lowest bit is the character mark.
std::vector<uint32_t> g_x_codes;

// One run of the pass over the whole scene: the normal of every pixel (the pass's output decoded), with the agreement cosine and the shader text given.
std::vector<gb::Vec3> RunPass(const std::string& source, const w::fs::path& gpu, const Scene& scene, float agree_cos) {
  const std::string shader = "#define AO_NORMAL_MS 0\n#define main PixelMain\n" + source +
                             "\n#undef main\nRWStructuredBuffer<float> output_value : register(u0, space5);\n"
                             "[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID) {\n"
                             "  const uint width = uint(g_push.sizes.x);\n  const uint i = id.x;\n  if (i >= width * uint(g_push.sizes.y)) { return; }\n"
                             "  const float4 v = PixelMain(float4(float(i % width) + 0.5f, float(i / width) + 0.5f, 0.0f, 1.0f));\n"
                             "  output_value[2u * i] = v.x;\n  output_value[2u * i + 1u] = v.y;\n}\n";
  const auto code = w::Compile(gpu, shader.c_str());

  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> adapter;
  ComPtr<ID3D12Device> device;
  w::Require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
                 SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))),
             "WARP unavailable");
  D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 0, 0};
  D3D12_ROOT_PARAMETER params[3]{};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[0].DescriptorTable = {1, &range};
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  params[1].Descriptor = {0, 5};
  params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[2].Constants = {0, 4, 32};
  D3D12_ROOT_SIGNATURE_DESC root_desc{};
  root_desc.NumParameters = 3;
  root_desc.pParameters = params;
  ComPtr<ID3DBlob> blob, errors;
  ComPtr<ID3D12RootSignature> root;
  w::Require(SUCCEEDED(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) &&
                 SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root))),
             "root signature");
  D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{};
  pipeline_desc.pRootSignature = root.Get();
  pipeline_desc.CS = {code.data(), code.size()};
  ComPtr<ID3D12PipelineState> pipeline;
  w::Require(SUCCEEDED(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline))), "pipeline");
  D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
  heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  heap_desc.NumDescriptors = 4;
  heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  ComPtr<ID3D12DescriptorHeap> heap;
  w::Require(SUCCEEDED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap))), "descriptor heap");
  D3D12_COMMAND_QUEUE_DESC queue_desc{};
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  w::Require(SUCCEEDED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))) &&
                 SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
                 SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pipeline.Get(), IID_PPV_ARGS(&list))) &&
                 SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))),
             "command setup");

  // The two images, the linear depth (R32_FLOAT, slot 1) and the plane (R16G16_UNORM, slot 2).
  std::vector<float> depth(size_t(kW) * kH);
  std::vector<uint16_t> plane(size_t(kW) * kH * 2);
  for (int y = 0; y < kH; ++y) {
    for (int x = 0; x < kW; ++x) {
      const Region& r = scene.regions[scene.RegionAt(x, y)];
      depth[size_t(y) * kW + x] = DepthOf(r, x, y);
      const gb::Rt1Texel texel = r.has_data ? gb::Rt1Pack(r.texel_normal) : gb::Rt1Texel{};
      plane[(size_t(y) * kW + x) * 2] = texel.x;
      plane[(size_t(y) * kW + x) * 2 + 1] = texel.y;
    }
  }
  std::vector<uint8_t> material(size_t(kW) * kH * 2);
  for (int y = 0; y < kH; ++y) {
    for (int x = 0; x < kW; ++x) material[(size_t(y) * kW + x) * 2 + 1] = CharacterAt(y) ? 12 : 1;
  }
  const auto def = w::Heap(D3D12_HEAP_TYPE_DEFAULT), upload = w::Heap(D3D12_HEAP_TYPE_UPLOAD), read = w::Heap(D3D12_HEAP_TYPE_READBACK);
  const UINT increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const UINT pitch = (UINT(kW) * 4u + 255u) & ~255u;  // no format here has more than 4 bytes a texel
  ComPtr<ID3D12Resource> textures[3], uploads[3];
  const DXGI_FORMAT formats[3] = {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R8G8_UNORM};
  const void* sources[3] = {depth.data(), plane.data(), material.data()};
  const size_t texel_bytes[3] = {4, 4, 2};
  for (int i = 0; i < 3; ++i) {
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = kW;
    td.Height = kH;
    td.DepthOrArraySize = td.MipLevels = 1;
    td.Format = formats[i];
    td.SampleDesc.Count = 1;
    w::Require(SUCCEEDED(device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&textures[i]))), "texture");
    const auto bd = w::Buffer(uint64_t(pitch) * kH, D3D12_RESOURCE_FLAG_NONE);
    w::Require(SUCCEEDED(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploads[i]))), "upload");
    void* mapped = nullptr;
    D3D12_RANGE no_read{0, 0};
    w::Require(SUCCEEDED(uploads[i]->Map(0, &no_read, &mapped)), "map");
    for (int y = 0; y < kH; ++y) {
      std::memcpy(static_cast<char*>(mapped) + size_t(y) * pitch, static_cast<const char*>(sources[i]) + size_t(y) * kW * texel_bytes[i], size_t(kW) * texel_bytes[i]);
    }
    uploads[i]->Unmap(0, nullptr);
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
    src.pResource = uploads[i].Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Footprint = {formats[i], UINT(kW), UINT(kH), 1, pitch};
    dst.pResource = textures[i].Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = textures[i].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &barrier);
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = formats[i];
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    D3D12_CPU_DESCRIPTOR_HANDLE handle = heap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += size_t(increment) * size_t(i + 1);  // slots 1, 2 and 3
    device->CreateShaderResourceView(textures[i].Get(), &srv, handle);
  }

  // The push block (hlsl/ao_normal_ps.hlsl's field list; the wrapper reads the width from slots.w).
  std::array<uint32_t, 32> push{};
  const auto set = [&](int at, float value) { push[size_t(at)] = std::bit_cast<uint32_t>(value); };
  push[0] = 2;      // slots.x the plane's slot
  push[1] = 0;      // slots.y the host sample (one sample)
  push[2] = 1;      // slots.z the depth's slot
  push[3] = 4;      // slots.w the material plane's slot + 1
  set(8, float(kW));
  set(9, float(kH));
  set(10, float(kW));
  set(11, float(kH));
  set(12, kTanX);
  set(13, kTanY);
  set(14, agree_cos);  // lens.z
  set(16, 1.0f);       // lin.xyz the camera's right axis: the identity rows
  set(21, 1.0f);       // shape.xyz its up
  set(26, 1.0f);       // light.xyz its forward
  const size_t count = size_t(kW) * kH * 2;
  const auto output_desc = w::Buffer(count * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), read_desc = w::Buffer(count * 4, D3D12_RESOURCE_FLAG_NONE);
  ComPtr<ID3D12Resource> output, result;
  w::Require(SUCCEEDED(device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &output_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&output))) &&
                 SUCCEEDED(device->CreateCommittedResource(&read, D3D12_HEAP_FLAG_NONE, &read_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&result))),
             "output buffers");
  ID3D12DescriptorHeap* heaps[] = {heap.Get()};
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(root.Get());
  list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
  list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
  list->SetComputeRoot32BitConstants(2, 32, push.data(), 0);
  list->Dispatch(UINT((size_t(kW) * kH + 63) / 64), 1, 1);
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = output.Get();
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
  list->ResourceBarrier(1, &barrier);
  list->CopyResource(result.Get(), output.Get());
  w::Require(SUCCEEDED(list->Close()), "close list");
  ID3D12CommandList* lists[] = {list.Get()};
  queue->ExecuteCommandLists(1, lists);
  w::Require(SUCCEEDED(queue->Signal(fence.Get(), 1)), "signal");
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  w::Require(event != nullptr, "event");
  const DWORD waited = SUCCEEDED(fence->SetEventOnCompletion(1, event)) ? WaitForSingleObject(event, 60000) : WAIT_FAILED;
  CloseHandle(event);
  w::Require(waited == WAIT_OBJECT_0, "GPU wait");
  void* mapped = nullptr;
  D3D12_RANGE wanted{0, count * 4};
  w::Require(SUCCEEDED(result->Map(0, &wanted, &mapped)), "result map");
  std::vector<float> raw(count);
  std::memcpy(raw.data(), mapped, count * 4);
  D3D12_RANGE empty{0, 0};
  result->Unmap(0, &empty);
  g_x_codes.resize(size_t(kW) * kH);
  for (size_t i = 0; i < g_x_codes.size(); ++i) g_x_codes[i] = uint32_t(raw[2 * i] * 65535.0f + 0.5f);
  std::vector<gb::Vec3> normals(size_t(kW) * kH);
  for (size_t i = 0; i < normals.size(); ++i) normals[i] = gb::OctDecode({raw[2 * i], raw[2 * i + 1]});
  return normals;
}

// What the pass gives a pixel in the scene's interior, from the host rule (ao_gbuffer.h ChooseViewNormal) applied to the surface's own normal as the depth's: the one the shader must give.
struct Outcome {
  int checked = 0, wrong = 0, from_plane = 0, from_depth = 0;
  double worst = 0.0;
};
void Expect(const std::vector<gb::Vec3>& got, const Scene& scene, int region, int x, int y, float cosine, Outcome* out) {
  const Region& r = scene.regions[size_t(region)];
  gb::Vec3 want{0.0f, 0.0f, -1.0f};
  bool from_plane = false;
  if (!r.sky) {
    const gb::Vec3 pc = Ray(x, y) * DepthOf(r, x, y);
    const gb::Vec2 texel = r.has_data ? gb::Rt1Load(gb::Rt1Pack(r.texel_normal)) : gb::Vec2{0.0f, 0.0f};
    want = ag::ChooseViewNormal(texel, pc, ag::Rows{}, r.normal, &from_plane, false, false, cosine);
  }
  const double angle = AngleDegrees(got[size_t(y) * kW + x], want);
  ++out->checked;
  (from_plane ? out->from_plane : out->from_depth)++;
  out->worst = std::max(out->worst, angle);
  if (!(angle <= 0.3)) ++out->wrong;
}

// Every region's interior (three pixels from any region edge and from the image's).
std::array<Outcome, 5> CheckRegions(const std::vector<gb::Vec3>& got, const Scene& scene, float cosine) {
  std::array<Outcome, 5> outcomes{};
  for (int y = 3; y < kH - 3; ++y) {
    for (int x = 3; x < kW - 3; ++x) {
      const int region = scene.RegionAt(x, y);
      if (scene.RegionAt(x - 3, y) != region || scene.RegionAt(x + 3, y) != region || scene.RegionAt(x, y - 3) != region || scene.RegionAt(x, y + 3) != region) continue;
      Expect(got, scene, region, x, y, cosine, &outcomes[size_t(region)]);
    }
  }
  return outcomes;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const w::fs::path gpu = argc > 1 ? w::fs::path(argv[1]) : w::fs::path(__FILE__).parent_path();
    std::ifstream file(gpu / "hlsl/ao_normal_ps.hlsl", std::ios::binary);
    w::Require(bool(file), "cannot read the normal pass");
    const std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const Scene scene = MakeScene();
    int failures = 0;
    const char* const names[5] = {"A pane over a floor", "B texel 25 degrees off", "B2 texel 60 degrees off", "C sky", "D no data"};
    const auto report = [&](const char* label, const Outcome& o, bool plane_only, bool depth_only) {
      const bool ok = o.wrong == 0 && o.checked > 200 && (!plane_only || o.from_depth == 0) && (!depth_only || o.from_plane == 0);
      failures += !ok;
      std::printf("%s %s: %d pixels, %d wrong, worst %.4f degrees; the rule takes the plane's in %d and the depth's in %d\n", ok ? "PASS" : "FAIL", label, o.checked, o.wrong, o.worst,
                  o.from_plane, o.from_depth);
    };
    // The three cosines: 0.7 (the rule), 0.95 (the 25 degree texel is refused), -1 (every normal the plane has: as before the check). The scene means what its comment says only if the
    // rule takes the plane's or the depth's in the regions it is built for, which is checked beside the shader's answer.
    for (const float cosine : {0.7f, 0.85f, 0.95f, -1.0f}) {
      const auto got = RunPass(source, gpu, scene, cosine);
      const auto outcomes = CheckRegions(got, scene, cosine);
      char label[128];
      for (int region = 0; region < 5; ++region) {
        std::snprintf(label, sizeof(label), "cosine %.2f, region %s", cosine, names[region]);
        const bool plane_only = region == 1 && cosine < 0.9f;
        const bool depth_only = region == 0 ? cosine > 0.0f : region == 1 ? cosine > 0.95f - 0.001f : region == 2 ? cosine > 0.0f : region == 4;
        report(label, outcomes[size_t(region)], plane_only, depth_only || region == 3);
      }
      if (cosine == -1.0f) {
        // with -1 the plane's normal is kept wherever it faces the camera: the pane shows the floor, the 60 degree texel is kept
        const bool kept = outcomes[2].from_depth == 0 && outcomes[0].from_plane > 100;
        failures += !kept;
        std::printf("%s cosine -1 keeps the plane's normals (the floor under the pane in %d pixels, the 60 degree texel in %d)\n", kept ? "PASS" : "FAIL", outcomes[0].from_plane,
                    outcomes[2].from_plane);
      }
      if (cosine > 0.0f && cosine < 0.9f) {
        // the image's edge: a wall turned 40 degrees has the placeholder (0, 0, -1) for its depth's normal on the edge, so the plane's normal is kept there; one pixel in it is refused
        Outcome edge, inside;
        for (int y = 26; y <= 38; ++y) {
          const Region& r = scene.regions[0];
          const gb::Vec3 pc = Ray(0, y) * DepthOf(r, 0, y);
          const ag::Pick pick = ag::PickViewNormal(gb::Rt1Load(gb::Rt1Pack(r.texel_normal)), pc, ag::Rows{});
          ++edge.checked;
          if (!pick.taken || AngleDegrees(got[size_t(y) * kW], pick.normal) > 0.05) ++edge.wrong;
          ++inside.checked;
          if (AngleDegrees(got[size_t(y) * kW + 1], r.normal) > 0.3) ++inside.wrong;
        }
        const bool ok = edge.wrong == 0 && inside.wrong == 0;
        failures += !ok;
        std::printf("%s the image's edge: the plane's normal is kept on the edge (%d of %d wrong) and refused one pixel in (%d of %d wrong)\n", ok ? "PASS" : "FAIL", edge.wrong, edge.checked,
                    inside.wrong, inside.checked);
      }
    }
    // The character mark: every pixel of a character's material, the sky's apart, has an odd x code, and every other pixel an even one.
    const auto wrong_marks = [&] {
      int wrong = 0;
      for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
          const bool sky = scene.regions[size_t(scene.RegionAt(x, y))].sky;
          wrong += (g_x_codes[size_t(y) * kW + x] & 1u) != uint32_t(CharacterAt(y) && !sky);
        }
      }
      return wrong;
    };
    g_characters = true;
    RunPass(source, gpu, scene, 0.7f);
    const int marks_wrong = wrong_marks();
    failures += marks_wrong != 0;
    std::printf("%s the character mark: %d pixels wrong\n", marks_wrong ? "FAIL" : "PASS", marks_wrong);
    std::string unmarked = source;
    const std::string pack = "GbNormalPack(normal, skin)";
    const size_t pack_at = unmarked.find(pack);
    w::Require(pack_at != std::string::npos, "cannot plant the missing mark");
    unmarked.replace(pack_at, pack.size(), "GbNormalPack(normal, false)");
    RunPass(unmarked, gpu, scene, 0.7f);
    const bool mark_caught = wrong_marks() > 100;
    failures += !mark_caught;
    std::printf("%s the planted defect (no character mark) is %s\n", mark_caught ? "PASS" : "FAIL", mark_caught ? "caught" : "NOT caught");
    g_characters = false;
    // The agreement planted out of the shader: the pane must show the floor's normal, which the test must see.
    std::string planted = source;
    const std::string from = "depth_normal, g_push.lens.z, skin);", to = "depth_normal, -1.0f, skin);";
    const size_t at = planted.find(from);
    w::Require(at != std::string::npos, "cannot plant the defect");
    planted.replace(at, from.size(), to);
    const auto defect = CheckRegions(RunPass(planted, gpu, scene, 0.7f), scene, 0.7f);
    int defect_wrong = 0;
    for (const Outcome& o : defect) defect_wrong += o.wrong;
    const bool caught = defect_wrong > 100;
    failures += !caught;
    std::printf("%s the planted defect (the cosine ignored: -1) is %s: %d pixels wrong\n", caught ? "PASS" : "FAIL", caught ? "caught" : "NOT caught", defect_wrong);
    std::printf("%s: the normal pass on WARP\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
