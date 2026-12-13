// Runs the contact and resolve shaders on real textures on D3D12 WARP.
#include "../../thirdparty/bend-sss/bend_sss_cpu.h"
#include "warp_shader_harness.h"

#include <algorithm>
#include <array>
#include <cmath>

using namespace warp_test;

namespace {
struct Push {
  float light[4];
  int offset[2];
  float inverse_size[2];
  float thickness, threshold, contrast;
  unsigned debug;
};
static_assert(sizeof(Push) == 48);

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* texture, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  return barrier;
}

struct Rig {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pipeline;
  ComPtr<ID3D12PipelineState> resolve_pipeline;
  ComPtr<ID3D12DescriptorHeap> heap;
  ComPtr<ID3D12Fence> fence;
  unsigned long long fence_value = 0;

  void Init(const fs::path& gpu, int samples, bool wrong_depth = false) {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    Require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
            SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "WARP unavailable");
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 features{};
    Require(SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &features, sizeof(features))) &&
            features.WaveOps, "WARP wave operations unavailable");
    std::printf("WARP wave lanes: %u..%u\n", features.WaveLaneCountMin, features.WaveLaneCountMax);
    std::string source = "#define BEND_SAMPLE_COUNT " + std::to_string(samples) + "\n#include \"ao_bend_contact_cs.hlsl\"\n";
    if (wrong_depth) source = "#define BEND_TEST_SWAP_DEPTH 1\n" + source;
    auto dxil = Compile(gpu, source.c_str());

    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 2, 0, 1};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {2, ranges};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 1, sizeof(Push) / 4};
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxAnisotropy = 1;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 1;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 2;
    desc.pParameters = params;
    desc.NumStaticSamplers = 1;
    desc.pStaticSamplers = &sampler;
    ComPtr<ID3DBlob> blob, errors;
    Require(SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) &&
            SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root))), "root signature failed");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = root.Get();
    pd.CS = {dxil.data(), dxil.size()};
    Require(SUCCEEDED(device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pipeline))), "pipeline failed");
    auto resolve_dxil = Compile(gpu, "#include \"ao_bend_resolve_cs.hlsl\"\n");
    pd.CS = {resolve_dxil.data(), resolve_dxil.size()};
    Require(SUCCEEDED(device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&resolve_pipeline))), "resolve pipeline failed");
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 4;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    D3D12_COMMAND_QUEUE_DESC qd{};
    Require(SUCCEEDED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))) &&
            SUCCEEDED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) &&
            SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
            SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pipeline.Get(), IID_PPV_ARGS(&list))) &&
            SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "command setup failed");
  }

  std::vector<float> Run(int width, int height, const std::vector<float>& depth, std::array<float, 4> light,
                         unsigned debug = 0) {
    Require(depth.size() == size_t(width) * height, "invalid depth size");
    int viewport[2] = {width, height}, min[2] = {0, 0}, max[2] = {width, height};
    auto dispatch = Bend::BuildDispatchList(light.data(), viewport, min, max);
    D3D12_RESOURCE_DESC tex{};
    tex.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tex.Width = width; tex.Height = height; tex.DepthOrArraySize = tex.MipLevels = 1;
    tex.Format = DXGI_FORMAT_R32_FLOAT; tex.SampleDesc.Count = 1;
    const UINT pitch = (width * 4 + 255) & ~255u;
    const uint64_t plane_bytes = (uint64_t(pitch) * height + 511) & ~uint64_t(511);
    auto buf = Buffer(plane_bytes * 2, D3D12_RESOURCE_FLAG_NONE);
    auto dh = Heap(D3D12_HEAP_TYPE_DEFAULT), uh = Heap(D3D12_HEAP_TYPE_UPLOAD), rh = Heap(D3D12_HEAP_TYPE_READBACK);
    ComPtr<ID3D12Resource> in, out, resolved, upload, read;
    Require(SUCCEEDED(device->CreateCommittedResource(&dh, D3D12_HEAP_FLAG_NONE, &tex, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&in))), "depth texture failed");
    tex.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS; tex.Format = DXGI_FORMAT_R32_UINT;
    Require(SUCCEEDED(device->CreateCommittedResource(&dh, D3D12_HEAP_FLAG_NONE, &tex, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&out))) &&
            SUCCEEDED(device->CreateCommittedResource(&uh, D3D12_HEAP_FLAG_NONE, &buf, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload))) &&
            SUCCEEDED(device->CreateCommittedResource(&rh, D3D12_HEAP_FLAG_NONE, &buf, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&read))), "output textures failed");
    tex.Format = DXGI_FORMAT_R32_FLOAT;
    Require(SUCCEEDED(device->CreateCommittedResource(&dh, D3D12_HEAP_FLAG_NONE, &tex, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&resolved))), "resolved texture failed");
    void* map = nullptr;
    D3D12_RANGE none{0, 0};
    Require(SUCCEEDED(upload->Map(0, &none, &map)), "upload map failed");
    for (int y = 0; y < height; ++y) {
      std::memcpy(static_cast<char*>(map) + size_t(y) * pitch, depth.data() + size_t(y) * width, size_t(width) * 4);
      auto* row = reinterpret_cast<float*>(static_cast<char*>(map) + plane_bytes + size_t(pitch) * y);
      std::fill(row, row + width, (debug & 0x8ffu) ? 2.0f : 1.0f);
    }
    upload->Unmap(0, nullptr);
    auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R32_FLOAT; srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; srv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(in.Get(), &srv, cpu);
    cpu.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = DXGI_FORMAT_R32_UINT; uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(out.Get(), nullptr, &uav, cpu);
    cpu.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    srv.Format = DXGI_FORMAT_R32_UINT;
    device->CreateShaderResourceView(out.Get(), &srv, cpu);
    cpu.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    uav.Format = DXGI_FORMAT_R32_FLOAT;
    device->CreateUnorderedAccessView(resolved.Get(), nullptr, &uav, cpu);
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
    src.pResource = upload.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, UINT(width), UINT(height), 1, pitch};
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = in.Get(); list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    src.PlacedFootprint.Offset = plane_bytes; src.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_UINT;
    dst.pResource = out.Get(); list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER barriers[] = {Transition(in.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                                         Transition(out.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
    list->ResourceBarrier(2, barriers);
    ID3D12DescriptorHeap* heaps[] = {heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    Push push{};
    std::copy(std::begin(dispatch.LightCoordinate_Shader), std::end(dispatch.LightCoordinate_Shader), push.light);
    if ((debug & 0x1000u) != 0u) push.light[3] = -push.light[3];
    push.inverse_size[0] = 1.0f / width; push.inverse_size[1] = 1.0f / height;
    push.thickness = 0.005f;
    push.threshold = (debug >> 16 & 0x7fffu) ? float(debug >> 16 & 0x7fffu) / 1000.0f : 0.02f;
    push.contrast = 4;
    for (int i = 0; i < dispatch.DispatchCount; ++i) {
      auto& d = dispatch.Dispatch[i];
      push.debug = debug | (i == 0 ? 0x80000000u : 0u);
      std::copy(std::begin(d.WaveOffset_Shader), std::end(d.WaveOffset_Shader), push.offset);
      list->SetComputeRoot32BitConstants(1, sizeof(Push) / 4, &push, 0);
      list->Dispatch(d.WaveCount[0], d.WaveCount[1], d.WaveCount[2]);
      if (i + 1 < dispatch.DispatchCount) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barrier.UAV.pResource = out.Get();
        list->ResourceBarrier(1, &barrier);
      }
    }
    auto to_resolve = Transition(out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    list->ResourceBarrier(1, &to_resolve);
    list->SetPipelineState(resolve_pipeline.Get());
    auto resolve_table = heap->GetGPUDescriptorHandleForHeapStart();
    resolve_table.ptr += 2 * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    list->SetComputeRootDescriptorTable(0, resolve_table);
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    auto to_copy = Transition(resolved.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &to_copy);
    src = {}; src.pResource = resolved.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst = {}; dst.pResource = read.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, UINT(width), UINT(height), 1, pitch};
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Require(SUCCEEDED(list->Close()), "command close failed");
    ID3D12CommandList* lists[] = {list.Get()}; queue->ExecuteCommandLists(1, lists);
    Require(SUCCEEDED(queue->Signal(fence.Get(), ++fence_value)), "queue signal failed");
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Require(event != nullptr && SUCCEEDED(fence->SetEventOnCompletion(fence_value, event)), "fence setup failed");
    DWORD wait = WaitForSingleObject(event, 60000); CloseHandle(event);
    Require(wait == WAIT_OBJECT_0, "WARP wait failed");
    D3D12_RANGE range{0, size_t(pitch) * height};
    Require(SUCCEEDED(read->Map(0, &range, &map)), "readback map failed");
    std::vector<float> result(size_t(width) * height);
    for (int y = 0; y < height; ++y) std::memcpy(result.data() + size_t(y) * width, static_cast<char*>(map) + size_t(y) * pitch, size_t(width) * 4);
    read->Unmap(0, &none);
    Require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), pipeline.Get())), "reset failed");
    return result;
  }
};

struct Vec3 { float x, y, z; };
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }

bool DepthConversionCheck(const fs::path& gpu) {
  const char* shader = R"(
#include "ao_bend_depth.hlsli"
StructuredBuffer<uint> input_bits : register(t0);
RWStructuredBuffer<uint> output_bits : register(u0);
[numthreads(1,1,1)] void main(uint3 id : SV_DispatchThreadID) {
  float4 projection = float4(-1000.0 / 999.9, -1, -100.0 / 999.9, 0);
  output_bits[id.x] = asuint(BendStoredDepth(asfloat(input_bits[id.x]), projection));
})";
  const float distances[] = {0.1f, 0.2f, 1.0f, 10.0f, 100.0f, 500.0f, 60000.0f};
  std::vector<uint32_t> input(std::size(distances)), output(std::size(distances));
  std::memcpy(input.data(), distances, sizeof(distances));
  Require(warp_test::Run(gpu, shader, input, output, unsigned(input.size())), "WARP conversion unavailable");
  for (size_t i = 0; i < input.size(); ++i) {
    float actual;
    std::memcpy(&actual, &output[i], sizeof(actual));
    const float expected = i + 1 == input.size() ? 0.0f :
        (0.1f * 1000.0f / distances[i] - 0.1f) / 999.9f;
    if (std::abs(actual - expected) > 1e-7f) {
      std::printf("depth conversion %.1f: %.9g expected %.9g\n", distances[i], actual, expected);
      return false;
    }
  }
  std::puts("depth conversion: near, far, and sky match");
  return true;
}

// Ray-box intersection in view space; the ray's z component is one for a camera ray.
float BoxHit(Vec3 origin, Vec3 direction, Vec3 low, Vec3 high) {
  float lo = 0.0f, hi = 1e6f;
  const float o[] = {origin.x, origin.y, origin.z};
  const float d[] = {direction.x, direction.y, direction.z};
  const float a[] = {low.x, low.y, low.z}, b[] = {high.x, high.y, high.z};
  for (int axis = 0; axis < 3; ++axis) {
    if (std::abs(d[axis]) < 1e-6f) {
      if (o[axis] < a[axis] || o[axis] > b[axis]) return -1;
      continue;
    }
    float first = (a[axis] - o[axis]) / d[axis], last = (b[axis] - o[axis]) / d[axis];
    if (first > last) std::swap(first, last);
    lo = std::max(lo, first); hi = std::min(hi, last);
  }
  return hi >= lo ? lo : -1;
}

struct Fixture {
  int width, height;
  float tan_x, tan_y;
  std::vector<float> depth;
  std::vector<Vec3> ground;
  std::vector<bool> ground_visible;
};

Fixture Ground(int width, int height, bool box, float box_bottom = -1.0f, float half_width = 0.4f, float box_far = 4.0f) {
  Fixture f{width, height, float(width) / height, 1.0f,
            std::vector<float>(size_t(width) * height), std::vector<Vec3>(size_t(width) * height),
            std::vector<bool>(size_t(width) * height)};
  constexpr float kNear = 0.1f, kFar = 1000.0f;
  for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
    const size_t i = size_t(y) * width + x;
    Vec3 ray{(2.0f * (x + 0.5f) / width - 1.0f) * f.tan_x,
             (1.0f - 2.0f * (y + 0.5f) / height) * f.tan_y, 1.0f};
    if (ray.y >= 0) continue;
    float t = -1.0f / ray.y;
    if (t >= kFar) continue;
    f.ground[i] = ray * t;
    f.ground_visible[i] = true;
    if (box) {
      float hit = BoxHit({0, 0, 0}, ray, {-half_width, box_bottom, 3.0f}, {half_width, box_bottom + 0.5f, box_far});
      if (hit > kNear && hit < t) { t = hit; f.ground_visible[i] = false; }
    }
    f.depth[i] = (kNear * kFar / t - kNear) / (kFar - kNear);
  }
  return f;
}

std::array<float, 4> ProjectLight(Vec3 light, float tan_x, float tan_y) {
  constexpr float kNear = 0.1f, kFar = 1000.0f;
  return {light.x / tan_x, light.y / tan_y, (-kNear / (kFar - kNear)) * light.z, light.z};
}

bool GroundChecks(Rig& rig, unsigned options, Vec3 sun, bool box_check = true) {
  constexpr int w = 640, h = 360;
  Fixture clear = Ground(w, h, false);
  auto light = ProjectLight(sun, clear.tan_x, clear.tan_y);
  auto unoccluded = rig.Run(w, h, clear.depth, light, options);
  unsigned plane_dark = 0, plane_pixels = 0;
  for (size_t i = 0; i < unoccluded.size(); ++i) if (clear.ground_visible[i]) {
    ++plane_pixels;
    plane_dark += unoccluded[i] < 0.99f;
  }
  std::printf("flat ground sun %.2f %.2f %.2f options %u: %u/%u pixels shadowed\n", sun.x, sun.y, sun.z, options, plane_dark, plane_pixels);
  if (!box_check) return plane_pixels > 0 && plane_dark == 0;
  Fixture scene = Ground(w, h, true);
  auto shadow = rig.Run(w, h, scene.depth, light, options);
  unsigned expected = 0, detected = 0;
  for (size_t i = 0; i < shadow.size(); ++i) if (scene.ground_visible[i]) {
    Vec3 p = scene.ground[i];
    float t = BoxHit(p, sun, {-0.4f, -1.0f, 3.0f}, {0.4f, -0.5f, 4.0f});
    if (t <= 0) continue;
    Vec3 hit = p + sun * t;
    if (std::abs(hit.x) > 0.3f || hit.y < -0.95f || hit.y > -0.55f) continue;
    float visible = BoxHit({0, 0, 0}, hit * (1.0f / hit.z), {-0.4f, -1.0f, 3.0f}, {0.4f, -0.5f, 4.0f});
    if (visible <= 0 || std::abs(visible - hit.z) > 0.005f * hit.z) continue;
    float px = (hit.x / hit.z / scene.tan_x * 0.5f + 0.5f) * w;
    float py = (0.5f - hit.y / hit.z / scene.tan_y * 0.5f) * h;
    float distance = std::max(std::abs(px - float(i % w)), std::abs(py - float(i / w)));
    if (distance < 5 || distance > 45) continue;
    ++expected;
    detected += shadow[i] < 0.8f;
    if (shadow[i] >= 0.8f && expected < 20) std::printf("miss %zu,%zu distance=%.2f value=%.4f\n", i % w, i / w, distance, shadow[i]);
  }
  std::printf("box shadow: detected %u/%u analytic receiver pixels\n", detected, expected);
  return plane_pixels > 0 && plane_dark == 0 && expected > 0 && detected == expected;
}

bool ThinCasterCheck(Rig& rig, unsigned options, std::vector<float>& reference) {
  constexpr int w = 640, h = 360;
  constexpr float half = 0.016f;
  const Vec3 sun{0.6f, 0.8f, 0.5f};
  Fixture scene = Ground(w, h, true, -1.0f, half);
  const auto light = ProjectLight(sun, scene.tan_x, scene.tan_y);
  auto shadow = rig.Run(w, h, scene.depth, light, options);
  if (reference.empty()) reference = shadow;
  Require(shadow == reference, "identical thin-caster runs produced different shadows");
  const auto repeat = rig.Run(w, h, scene.depth, light, options);
  Require(shadow == repeat, "overlapping dispatches produced different thin-caster shadows");
  unsigned expected = 0, detected = 0, caster_pixels = 0;
  std::array<bool, h> rows{}, shadowed_rows{};
  for (size_t i = 0; i < shadow.size(); ++i) {
    if (!scene.ground_visible[i] && scene.depth[i] > 0) ++caster_pixels;
    if (!scene.ground_visible[i]) continue;
    Vec3 p = scene.ground[i];
    float t = BoxHit(p, sun, {-half, -1, 3}, {half, -0.5f, 4});
    if (t <= 0) continue;
    Vec3 hit = p + sun * t;
    if (std::abs(hit.x) > half * 0.9f || hit.y < -0.95f || hit.y > -0.55f) continue;
    float visible = BoxHit({0, 0, 0}, hit * (1.0f / hit.z), {-half, -1, 3}, {half, -0.5f, 4});
    if (visible <= 0 || std::abs(visible - hit.z) > 0.005f * hit.z) continue;
    float px = (hit.x / hit.z / scene.tan_x * 0.5f + 0.5f) * w;
    float py = (0.5f - hit.y / hit.z / scene.tan_y * 0.5f) * h;
    float distance = std::max(std::abs(px - float(i % w)), std::abs(py - float(i / w)));
    if (distance < 5 || distance > 45) continue;
    ++expected;
    detected += shadow[i] < 0.8f;
    rows[i / w] = true;
    shadowed_rows[i / w] = shadowed_rows[i / w] || shadow[i] < 0.9f;
  }
  std::printf("thin box options %u: caster=%u detected=%u/%u\n", options, caster_pixels, detected, expected);
  unsigned missing_rows = 0;
  for (int y = 0; y < h; ++y) if (rows[y] && !shadowed_rows[y]) ++missing_rows;
  std::printf("thin box missing rows %u\n", missing_rows);
  // With 60 samples, 0.5% depth thickness, edge rejection and this fixture's
  // projected two-pixel caster, six receivers meet the 0.8 visibility cutoff.
  // The geometric box intersection alone contains nine: it has no sampling or
  // thickness limit. Every intersected row must still have a shadow.
  return caster_pixels > 0 && expected == 9 && detected == 6 && missing_rows == 0;
}

bool BehindCameraCheck(Rig& rig) {
  constexpr int w = 640, h = 360;
  const Vec3 sun{0.6f, 0.8f, -0.5f};
  Fixture scene = Ground(w, h, true, -1, 0.4f, 3.01f);
  auto shadow = rig.Run(w, h, scene.depth, ProjectLight(sun, scene.tan_x, scene.tan_y), 0x200u);
  unsigned expected = 0, detected = 0;
  for (size_t i = 0; i < shadow.size(); ++i) if (scene.ground_visible[i]) {
    Vec3 p = scene.ground[i];
    float t = BoxHit(p, sun, {-0.4f, -1, 3}, {0.4f, -0.5f, 3.01f});
    if (t <= 0) continue;
    Vec3 hit = p + sun * t;
    if (std::abs(hit.x) > 0.3f || hit.y < -0.95f || hit.y > -0.55f) continue;
    float px = (hit.x / hit.z / scene.tan_x * 0.5f + 0.5f) * w;
    float py = (0.5f - hit.y / hit.z / scene.tan_y * 0.5f) * h;
    float distance = std::max(std::abs(px - float(i % w)), std::abs(py - float(i / w)));
    if (distance < 5 || distance > 45) continue;
    ++expected;
    detected += shadow[i] < 0.9f;
  }
  std::printf("sun behind camera: detected %u/%u analytic receiver pixels\n", detected, expected);
  return expected > 0 && detected == expected;
}

struct ReachResult { float fraction; unsigned gap_pixels, gap_dark; };

ReachResult ReachAndGap(Rig& rig, int height, int samples) {
  const int width = height / 2;
  const Vec3 sun{0.6f, 0.8f, 0.5f};
  Fixture scene = Ground(width, height, true);
  auto light = ProjectLight(sun, scene.tan_x, scene.tan_y);
  auto shadow = rig.Run(width, height, scene.depth, light, 0x200u);
  float longest = 0;
  for (size_t i = 0; i < shadow.size(); ++i) if (scene.ground_visible[i] && shadow[i] < 0.9f) {
    Vec3 p = scene.ground[i];
    float t = BoxHit(p, sun, {-0.4f, -1, 3}, {0.4f, -0.5f, 4});
    if (t <= 0) continue;
    Vec3 hit = p + sun * t;
    if (std::abs(hit.x) > 0.35f || hit.y < -0.98f || hit.y > -0.52f) continue;
    float visible = BoxHit({0, 0, 0}, hit * (1.0f / hit.z), {-0.4f, -1, 3}, {0.4f, -0.5f, 4});
    if (visible <= 0 || std::abs(visible - hit.z) > 0.005f * hit.z) continue;
    float px = (hit.x / hit.z / scene.tan_x * 0.5f + 0.5f) * width;
    float py = (0.5f - hit.y / hit.z / scene.tan_y * 0.5f) * height;
    float distance = std::max(std::abs(px - float(i % width)), std::abs(py - float(i / width)));
    longest = std::max(longest, distance);
  }
  Fixture raised = Ground(width, height, true, -0.5f);
  auto gap = rig.Run(width, height, raised.depth, light, 0x200u);
  unsigned count = 0, dark = 0;
  for (size_t i = 0; i < gap.size(); ++i) if (raised.ground_visible[i]) {
    Vec3 p = raised.ground[i];
    if (std::abs(p.x) > 0.35f || p.z < 3.05f || p.z > 3.95f) continue;
    ++count;
    dark += gap[i] < 0.99f;
  }
  std::printf("height %d samples %d: reach %.3f pixels (%.6f screen), raised body dark %u/%u\n",
              height, samples, longest, longest / height, dark, count);
  return {longest / height, count, dark};
}
}  // namespace

int main(int argc, char** argv) {
  try {
    // The shader folder, by default this file's own: the build check runs test programs without arguments.
    const fs::path gpu_dir = argc > 1 ? fs::path(argv[1]) : fs::path(__FILE__).parent_path();
    Require(DepthConversionCheck(gpu_dir), "linear-to-stored depth conversion mismatch");
    Rig rig;
    rig.Init(gpu_dir, 60);
    constexpr int width = 191, height = 107;
    std::vector<float> depth(width * height, 0.5f);
    for (int y = 0; y < height; ++y) for (int x = width / 2; x < width; ++x) depth[y * width + x] = 0.8f;
    const std::array<float, 4> debug_light{3.0f, 0.0f, 0.1f, 1.0f};
    const auto edges = rig.Run(width, height, depth, debug_light, 1);
    const auto waves = rig.Run(width, height, depth, debug_light, 2);
    const auto [edge_lo, edge_hi] = std::minmax_element(edges.begin(), edges.end());
    const auto [wave_lo, wave_hi] = std::minmax_element(waves.begin(), waves.end());
    Require(*edge_lo == 0.0f && *edge_hi == 1.0f && *wave_hi > *wave_lo,
            "edge-mask and wave-index debug views must expose distinct values");
    std::fill(depth.begin(), depth.end(), 0.5f);
    for (auto light : {std::array<float, 4>{3.0f, 0.0f, 0.1f, 1.0f},
                       std::array<float, 4>{0.0f, 0.0f, 0.1f, 1.0f},
                       std::array<float, 4>{0.6f, 0.4f, 0.1f, -1.0f}}) {
      auto coverage = rig.Run(width, height, depth, light, 2);
      unsigned missing = 0;
      for (float value : coverage) missing += value == 2.0f;
      std::printf("shader dispatch: missing=%u\n", missing);
      Require(missing == 0, "shader dispatch did not cover the viewport");
    }
    const std::array<float, 4> offscreen{3.0f, 0.0f, 0.1f, 1.0f};
    for (float value : {0.0f, 1.0f}) {
      std::vector<float> plane(width * height, value);
      const auto result = rig.Run(width, height, plane, offscreen, 0x800u);
      unsigned untouched = 0;
      for (float pixel : result) untouched += pixel == 2.0f;
      std::printf("depth boundary %.0f: untouched=%u/%zu\n", value, untouched, result.size());
      Require(value == 0 ? untouched == result.size() : untouched == 0,
              "sky must be skipped and near-plane pixels must be written");
    }
    bool ground_ok = GroundChecks(rig, 0x200u, {0.6f, 0.8f, 0.5f});
    for (Vec3 sun : {Vec3{-0.6f, 0.8f, 0.5f}, Vec3{0.0f, 0.8f, 0.5f},
                     Vec3{0.6f, 0.4f, 0.5f}, Vec3{0.6f, 0.8f, -0.5f}})
      ground_ok &= GroundChecks(rig, 0x200u, sun, false);
    std::vector<float> thin_reference;
    for (int repeat = 0; repeat < 20; ++repeat) ground_ok &= ThinCasterCheck(rig, 0x200u, thin_reference);
    ground_ok &= BehindCameraCheck(rig);
    bool wrong_light_ok = GroundChecks(rig, 0x1200u, {0.6f, 0.8f, 0.5f});
    Require(!wrong_light_ok, "wrong light sign control did not fail");
    Rig wrong_depth;
    wrong_depth.Init(gpu_dir, 60, true);
    Require(!GroundChecks(wrong_depth, 0x200u, {0.6f, 0.8f, 0.5f}), "wrong depth control did not fail");
    Require(ground_ok, "synthetic ground or box shadow mismatch");
    ReachResult low = ReachAndGap(rig, 1080, 60);
    Rig high_rig;
    high_rig.Init(gpu_dir, 120);
    ReachResult high = ReachAndGap(high_rig, 2160, 120);
    Require(low.gap_pixels && high.gap_pixels && !low.gap_dark && !high.gap_dark,
            "raised-body ground should remain lit outside the sample reach");
    Require(low.fraction > 0 && high.fraction > 0 && std::abs(low.fraction - high.fraction) < 0.004f,
            "1080p and 2160p shadow reach differs by more than 0.4% of screen height");
    Rig high_1080;
    high_1080.Init(gpu_dir, 30);
    const ReachResult high_low = ReachAndGap(high_1080, 1080, 30);
    const ReachResult high_high = ReachAndGap(rig, 2160, 60);
    Require(high_low.gap_pixels && high_high.gap_pixels && !high_low.gap_dark && !high_high.gap_dark &&
            high_low.fraction > 0 && high_high.fraction > 0 && std::abs(high_low.fraction - high_high.fraction) < 0.004f,
            "high shadow reach or raised-body gap differs between 1080p and 2160p");
    Rig at_24, at_40, at_80;
    at_24.Init(gpu_dir, 24);
    at_40.Init(gpu_dir, 40);
    at_80.Init(gpu_dir, 80);
    bool more_heights_match = true;
    for (const auto& reach : {ReachAndGap(at_24, 720, 24), ReachAndGap(at_40, 1440, 40)}) {
      more_heights_match &= reach.gap_pixels && !reach.gap_dark && reach.fraction > 0 &&
                            std::abs(reach.fraction - high_low.fraction) < 0.004f;
    }
    for (const auto& reach : {ReachAndGap(at_40, 720, 40), ReachAndGap(at_80, 1440, 80)}) {
      more_heights_match &= reach.gap_pixels && !reach.gap_dark && reach.fraction > 0 &&
                            std::abs(reach.fraction - low.fraction) < 0.004f;
    }
    Require(more_heights_match, "shadow reach or raised-body gap differs at another render height");
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
