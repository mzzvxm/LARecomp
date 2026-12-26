// The accumulation over frames (hlsl/ao_temporal_ps.hlsl) behind a car that drives, on the D3D12 software adapter: the pass's own text, compiled by dxc and wrapped in a compute shader that
// calls its pixel function once for every pixel, frame after frame, with each frame's result given back as the next frame's history, as the game does. The stencil (the car is vehicle 1) and the
// vehicle table are given too.
//
// The scene is a flat road, a box the size of a car at 40 m/s and the camera that follows it. In the camera's view the car does not move and the road comes towards the camera, so this
// frame's occlusion is the same picture every frame (the known right answer: what the car blocks of the road NOW), and the history of a road point is found where the camera's motion puts it,
// v * dt farther away, where the point was nearer the car or under it and darker. What the history keeps of that is the trail.
//
// What is checked:
//   - the trail is gone, at 30 to 240 frames a second, for the occlusion's two forms (the fused blur, and the plain one that runs while the bounce light does);
//   - nothing else changes: with a car that stands, with a car that stands seen by a moving camera, on the car itself, on the road far from a moving car and on the contact shadows' image, every
//     output is the pass's as it was (flag bit 31) bit for bit, on shaded places (thin dark lines, a wall's foot, leaves, a mark the sample grid sees two frames in four) and with noise as
//     large as the game's.
// The bounce light's colour is printed only, and only when its part is asked for. The half size grid's rotation is not modelled.
//
//   cmake --build <build dir> --target larecomp_ao_trail_warp_test
//   <build dir>/src/gpu/larecomp_ao_trail_warp_test [<src/gpu dir> [part]]     (Windows; it needs WARP and the dxc of the build)
#include "warp_shader_harness.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace w = warp_test;
using w::ComPtr;

namespace {

constexpr int kWidth = 480, kHeight = 270;             // small: the gate gives a test program two minutes on the software adapter
constexpr float kTanX = 0.9f, kTanY = 0.6f;
constexpr float kCamera = 3.0f;                       // the camera's height over the road, metres
constexpr float kRear = 10.0f, kLength = 4.5f;         // the car's rear face from the camera, and its length
constexpr float kHalfWide = 0.95f, kClear = 0.2f, kRoof = 1.35f;
constexpr float kSpeed = 40.0f;                       // metres a second (90 miles an hour)
constexpr float kReach = 1.2f;                        // how far the car's occlusion reaches on the road (0.4 of the default 3 m radius)
constexpr float kDepthOfShade = 0.75f;                // what it takes of the visibility under the car
constexpr float kPower = 3.6f;                        // the default look's power (ao.cpp kLooks)
constexpr float kSky = 60000.0f;
constexpr float kBounceReach = 3.0f;                  // how far the car's bounced light reaches on the road; 1 is its strength at the paint
constexpr int kVehicleShift = 4;                      // ssgi_quarter.hlsli kSsgiQuarterVehicleShift
constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
constexpr int kImages = 6;                            // this frame's visibility (slot 1), linear depth (slot 2), history (slot 3), the depth history (slot 4), the stencil (5), the vehicle table (6)
constexpr uint32_t kStencilSlot = 5, kTableSlot = 6;

enum class Form { kOcclusion, kPlain, kContact, kBounce };  // kOcclusion: the fused blur; kPlain: the occlusion's form while the bounce light runs
class Pass {
 public:
  Pass(const w::fs::path& gpu, const std::string& source, bool gi) {
    const std::string shader = std::string("#define AO_DEPTH_MS 0\n") + (gi ? "#define AO_GI 1\n" : "") + "#define main PixelMain\n" + source +
                               "\n#undef main\nRWStructuredBuffer<float> output_value : register(u0, space5);\n"
                               "[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID) {\n"
                               "  const uint width = uint(g_push.sizes.z);\n  const uint i = id.x;\n  if (i >= width * uint(g_push.sizes.w)) { return; }\n"
                               "  const float4 v = PixelMain(float4(float(i % width) + 0.5f, float(i / width) + 0.5f, 0.0f, 1.0f));\n"
                               "  output_value[4u * i] = v.x;\n  output_value[4u * i + 1u] = v.y;\n  output_value[4u * i + 2u] = v.z;\n  output_value[4u * i + 3u] = v.w;\n}\n";
    const auto code = w::Compile(gpu, shader.c_str());
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    w::Require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
                   SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_))),
               "WARP unavailable");
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE uint_range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 2, 0};
    D3D12_ROOT_PARAMETER params[4]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &range};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[1].Descriptor = {0, 5};
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].Constants = {0, 4, 32};
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[3].DescriptorTable = {1, &uint_range};
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 4;
    root_desc.pParameters = params;
    ComPtr<ID3DBlob> blob, errors;
    w::Require(SUCCEEDED(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) &&
                   SUCCEEDED(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_))),
               "root signature");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{};
    pipeline_desc.pRootSignature = root_.Get();
    pipeline_desc.CS = {code.data(), code.size()};
    w::Require(SUCCEEDED(device_->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline_))), "pipeline");
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 8;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    w::Require(SUCCEEDED(device_->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap_))), "descriptor heap");
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    w::Require(SUCCEEDED(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_))) &&
                   SUCCEEDED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator_))) &&
                   SUCCEEDED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator_.Get(), pipeline_.Get(), IID_PPV_ARGS(&list_))) &&
                   SUCCEEDED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))),
               "command setup");
    w::Require(SUCCEEDED(list_->Close()), "close list");
    const auto def = w::Heap(D3D12_HEAP_TYPE_DEFAULT), upload = w::Heap(D3D12_HEAP_TYPE_UPLOAD), read = w::Heap(D3D12_HEAP_TYPE_READBACK);
    const UINT increment = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    pitch_ = (UINT(kWidth) * 16u + 255u) & ~255u;
    for (int i = 0; i < kImages; ++i) {
      D3D12_RESOURCE_DESC td{};
      td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      td.Width = i == 5 ? 4 : kWidth;
      td.Height = i == 5 ? 24 : kHeight;
      td.DepthOrArraySize = td.MipLevels = 1;
      td.Format = i == 4 ? DXGI_FORMAT_R8G8B8A8_UINT : DXGI_FORMAT_R32G32B32A32_FLOAT;
      td.SampleDesc.Count = 1;
      w::Require(SUCCEEDED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&textures_[i]))), "texture");
      const auto bd = w::Buffer(uint64_t(pitch_) * uint64_t(kHeight), D3D12_RESOURCE_FLAG_NONE);
      w::Require(SUCCEEDED(device_->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploads_[i]))), "upload");
      D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
      srv.Format = td.Format;
      srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.Texture2D.MipLevels = 1;
      D3D12_CPU_DESCRIPTOR_HANDLE handle = heap_->GetCPUDescriptorHandleForHeapStart();
      handle.ptr += size_t(increment) * size_t(i + 1);  // slots 1 to 6
      device_->CreateShaderResourceView(textures_[i].Get(), &srv, handle);
    }
    const auto output_desc = w::Buffer(kCount * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), read_desc = w::Buffer(kCount * 4, D3D12_RESOURCE_FLAG_NONE);
    w::Require(SUCCEEDED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &output_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&output_))) &&
                   SUCCEEDED(device_->CreateCommittedResource(&read, D3D12_HEAP_FLAG_NONE, &read_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&result_))),
               "output buffers");
  }

  static constexpr size_t kCount = size_t(kWidth) * size_t(kHeight) * 4u;

  std::vector<float> Frame(const std::array<const std::vector<float>*, kImages>& images, const std::array<uint32_t, 32>& push) {
    for (int i = 0; i < kImages; ++i) {
      void* mapped = nullptr;
      D3D12_RANGE no_read{0, 0};
      w::Require(SUCCEEDED(uploads_[i]->Map(0, &no_read, &mapped)), "map");
      const int width = i == 5 ? 4 : kWidth, height = i == 5 ? 24 : kHeight;
      const size_t texel = i == 4 ? 4u : 16u;  // the stencil's four bytes are one float's worth of the vector
      for (int y = 0; y < height; ++y) {
        std::memcpy(static_cast<char*>(mapped) + size_t(y) * pitch_, reinterpret_cast<const char*>(images[size_t(i)]->data()) + size_t(y) * size_t(width) * texel, size_t(width) * texel);
      }
      uploads_[i]->Unmap(0, nullptr);
    }
    w::Require(SUCCEEDED(allocator_->Reset()) && SUCCEEDED(list_->Reset(allocator_.Get(), pipeline_.Get())), "reset list");
    for (int i = 0; i < kImages; ++i) {
      Transition(textures_[i].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
      D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
      src.pResource = uploads_[i].Get();
      src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      src.PlacedFootprint.Footprint = {i == 4 ? DXGI_FORMAT_R8G8B8A8_UINT : DXGI_FORMAT_R32G32B32A32_FLOAT, i == 5 ? 4u : UINT(kWidth), i == 5 ? 24u : UINT(kHeight), 1, pitch_};
      dst.pResource = textures_[i].Get();
      dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
      Transition(textures_[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list_->SetDescriptorHeaps(1, heaps);
    list_->SetComputeRootSignature(root_.Get());
    list_->SetComputeRootDescriptorTable(0, heap_->GetGPUDescriptorHandleForHeapStart());
    list_->SetComputeRootDescriptorTable(3, heap_->GetGPUDescriptorHandleForHeapStart());
    list_->SetComputeRootUnorderedAccessView(1, output_->GetGPUVirtualAddress());
    list_->SetComputeRoot32BitConstants(2, 32, push.data(), 0);
    list_->Dispatch(UINT((size_t(kWidth) * size_t(kHeight) + 63) / 64), 1, 1);
    Transition(output_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list_->CopyResource(result_.Get(), output_.Get());
    Transition(output_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w::Require(SUCCEEDED(list_->Close()), "close list");
    ID3D12CommandList* lists[] = {list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    w::Require(SUCCEEDED(queue_->Signal(fence_.Get(), ++fence_value_)), "signal");
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    w::Require(event != nullptr, "event");
    const DWORD waited = SUCCEEDED(fence_->SetEventOnCompletion(fence_value_, event)) ? WaitForSingleObject(event, 60000) : WAIT_FAILED;
    CloseHandle(event);
    w::Require(waited == WAIT_OBJECT_0, "GPU wait");
    void* mapped = nullptr;
    D3D12_RANGE wanted{0, kCount * 4};
    w::Require(SUCCEEDED(result_->Map(0, &wanted, &mapped)), "result map");
    std::vector<float> out(kCount);
    std::memcpy(out.data(), mapped, kCount * 4);
    D3D12_RANGE empty{0, 0};
    result_->Unmap(0, &empty);
    return out;
  }

 private:
  void Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    list_->ResourceBarrier(1, &barrier);
  }

  UINT pitch_ = 0;
  UINT64 fence_value_ = 0;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12RootSignature> root_;
  ComPtr<ID3D12PipelineState> pipeline_;
  ComPtr<ID3D12DescriptorHeap> heap_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12CommandAllocator> allocator_;
  ComPtr<ID3D12GraphicsCommandList> list_;
  ComPtr<ID3D12Fence> fence_;
  ComPtr<ID3D12Resource> textures_[kImages], uploads_[kImages], output_, result_;
};

// What a pixel sees: the car's box, the road, or the sky. The view space is the shader's (x right, y up, z forward; the camera at the origin, level).
struct Pixel {
  float depth = kSky;
  bool car = false;
  float x = 0.0f, z = 0.0f;  // the road point
  float truth = 1.0f;        // the visibility this frame: what the car blocks now
  float bounce = 0.0f;       // the light the car's paint throws on the road this frame
  bool blinks = false;       // a mark the sample grid sees two frames in four
};

float Hash(int x, int y) {  // 0 to 1, fixed for a pixel
  uint32_t h = uint32_t(x) * 0x9E3779B1u ^ (uint32_t(y) + 0x7F4A7C15u) * 0x85EBCA6Bu;
  h ^= h >> 16;
  h *= 0x7FEB352Du;
  h ^= h >> 15;
  return float(h >> 8) / 16777216.0f;
}

// Shaded places that have nothing to do with the car: thin dark lines, the foot of a wall, leaves and a blinking mark, on the road `aside` metres and more from the middle.
void Mark(std::vector<Pixel>& pixels, float aside) {
  for (int py = 0; py < kHeight; ++py) {
    for (int px = 0; px < kWidth; ++px) {
      Pixel& p = pixels[size_t(py) * kWidth + size_t(px)];
      if (p.car || p.depth >= kSky || std::abs(p.x) < aside || p.z > 40.0f) continue;
      const float x = std::abs(p.x) - aside;
      if (p.x < 0.0f) {
        if (x < 1.5f && (px % 9) < 1 + (py / 40) % 3) p.truth = std::min(p.truth, 0.55f);     // lines, 1 to 3 pixels wide
        if (x >= 1.5f && x < 3.0f && Hash(px, py) < 0.4f) p.truth = std::min(p.truth, 0.4f);  // leaves
      } else {
        if (x < 1.5f) p.truth = std::min(p.truth, 0.45f + 0.55f * x / 1.5f);                  // a wall's foot
        if (x >= 1.5f && x < 3.0f && (px / 3 + py / 3) % 5 == 0) p.blinks = true;
      }
    }
  }
}

std::vector<Pixel> Scene() {
  std::vector<Pixel> pixels(size_t(kWidth) * size_t(kHeight));
  for (int py = 0; py < kHeight; ++py) {
    for (int px = 0; px < kWidth; ++px) {
      const float dx = ((float(px) + 0.5f) / kWidth * 2.0f - 1.0f) * kTanX;
      const float dy = (1.0f - (float(py) + 0.5f) / kHeight * 2.0f) * kTanY;
      Pixel& p = pixels[size_t(py) * kWidth + size_t(px)];
      const float road = dy < 0.0f ? -kCamera / dy : kSky;
      // The ray against the box (slabs; the ray's parameter is the view depth).
      float t0 = kRear, t1 = kRear + kLength;
      const auto slab = [&](float d, float lo, float hi) {
        if (d == 0.0f) {
          if (lo > 0.0f || hi < 0.0f) t1 = -1.0f;
          return;
        }
        float a = lo / d, b = hi / d;
        if (a > b) std::swap(a, b);
        t0 = std::max(t0, a);
        t1 = std::min(t1, b);
      };
      slab(dx, -kHalfWide, kHalfWide);
      slab(dy, -kCamera + kClear, -kCamera + kRoof);
      if (t1 >= t0 && t0 < road) {
        p.car = true;
        p.depth = t0;
      } else if (road < 200.0f) {
        p.depth = road;
        p.x = dx * road;
        p.z = road;
        const float ox = std::max(std::abs(p.x) - kHalfWide, 0.0f);
        const float oz = std::max({kRear - p.z, p.z - (kRear + kLength), 0.0f});
        const float near_car = std::max(1.0f - std::sqrt(ox * ox + oz * oz) / kReach, 0.0f);
        p.truth = 1.0f - kDepthOfShade * near_car * near_car;
        const float lit = std::max(1.0f - std::sqrt(ox * ox + oz * oz) / kBounceReach, 0.0f);
        p.bounce = lit * lit;
      }
    }
  }
  return pixels;
}

float Noise(int x, int y, int frame) {  // -1 to 1, independent from pixel to pixel and frame to frame
  uint32_t h = uint32_t(x) * 0x9E3779B1u ^ (uint32_t(y) + 0x7F4A7C15u) * 0x85EBCA6Bu ^ (uint32_t(frame) + 0x165667B1u) * 0xC2B2AE35u;
  h ^= h >> 16;
  h *= 0x7FEB352Du;
  h ^= h >> 15;
  h *= 0x846CA68Bu;
  h ^= h >> 16;
  return float(h) / 2147483648.0f - 1.0f;
}

constexpr uint32_t kAsItWas = 1u << 31;  // ao.cpp kOldUncoveredRoadFlag

struct Settings {
  float fps = 60.0f;
  float speed = kSpeed;  // the camera's, and the car's with it unless it stands
  bool car_stands = false;  // the car is parked in the world: it moves as the camera's motion says
  int cap = 12;          // mcla_gpu_ao_history
  float noise = 0.0f;    // the half width of this frame's sampling noise
  uint32_t extra_flags = 0;
};

// Runs the form until the history has run well past its cap and calls on_frame with the last `keep` frames' outputs.
template <class OnFrame>
void Execute(Pass& pass, Form form, const std::vector<Pixel>& scene, const Settings& s, int keep, OnFrame on_frame) {
  std::vector<float> current(Pass::kCount, 0.0f), depth(Pass::kCount, 0.0f), history(Pass::kCount, 0.0f), depth_history(Pass::kCount, 0.0f);
  std::vector<float> stencil(size_t(kWidth) * size_t(kHeight), 0.0f), table(4u * 24u * 4u, 0.0f);
  for (size_t i = 0; i < scene.size(); ++i) {
    // The depth pass marks a vehicle's pixel in the lowest bit of its depth (ao_common.hlsli AoSetVehicleBit).
    const uint32_t bits = std::bit_cast<uint32_t>(scene[i].depth);
    depth[i * 4] = std::bit_cast<float>(scene[i].car ? (bits | 1u) : (bits & ~1u));
    // The quarter size trace keeps the vehicle's ID in its depth (ssgi_quarter.hlsli).
    if (form == Form::kBounce) depth[i * 4] = std::bit_cast<float>((bits & ~(31u << kVehicleShift)) | ((scene[i].car ? 1u : 0u) << kVehicleShift));
    depth_history[i * 4] = depth[i * 4];
    if (scene[i].car) stencil[i] = std::bit_cast<float>(0x00000404u);  // the stencil byte of vehicle 1 (ID << 2), in the plane both APIs' readers take
  }
  // Vehicle 1's row: this frame's view space into the last frame's. The car that drives with the camera has not moved in the view; a standing one has moved as the world has.
  {
    float* row = table.data() + 4u * 4u;
    row[0] = 1.0f;
    row[5] = 1.0f;
    row[10] = 1.0f;
    row[11] = s.car_stands ? s.speed / s.fps : 0.0f;
    row[12] = 1.0f;  // usable
  }
  std::array<uint32_t, 32> push{};
  const auto set = [&](int at, float value) { push[size_t(at)] = std::bit_cast<uint32_t>(value); };
  push[0] = kTableSlot;  // slots.x the vehicle table
  push[1] = 0;           // slots.y the normal image: none, the depth's normal
  push[2] = 1;           // slots.z this frame's visibility
  push[3] = 2;           // slots.w the linear depth
  push[4] = 3;           // slots2.x the history
  push[5] = 4;           // slots2.y the depth history (the bounce light's form)
  push[7] = kStencilSlot;  // slots2.w the stencil plane
  for (int i = 8; i < 12; i += 2) {
    set(i, float(kWidth));
    set(i + 1, float(kHeight));
  }
  set(12, kTanX);
  set(13, kTanY);
  // lin, shape, light: the camera's motion into the last frame. The camera moved v * dt forward, so a point of the road was that much farther.
  set(16, 1.0f);
  set(21, 1.0f);
  set(26, 1.0f);
  set(27, s.speed / s.fps);
  set(28, kTanX);
  set(29, 1000.0f);
  set(30, kTanY);
  const int frames = s.cap * 3 + keep;                   // three times the history's length to settle
  for (int frame = 0; frame < frames; ++frame) {
    for (int y = 0; y < kHeight; ++y) {
      for (int x = 0; x < kWidth; ++x) {
        const size_t i = (size_t(y) * kWidth + size_t(x));
        const float truth = scene[i].blinks && (frame % 4) < 2 ? 0.45f : scene[i].truth;
        const float v = std::clamp(truth + s.noise * Noise(x, y, frame), 0.0f, 1.0f);
        current[i * 4] = v;
        if (form == Form::kBounce) {  // the sample count, then the light, with noise that is a share of its own strength
          current[i * 4] = 1.0f;
          const float light = std::max(scene[i].bounce * (1.0f + s.noise * Noise(x, y, frame)), 0.0f);
          current[i * 4 + 1] = current[i * 4 + 2] = current[i * 4 + 3] = light;
        }
      }
    }
    const bool on = frame > 0;
    const int age = std::min(frame, s.cap);  // ao.cpp HistoryUse::age
    push[6] = (on ? 1u << 20 : 0u) | s.extra_flags | (form == Form::kContact ? 1u << 22 : 0u) | (form == Form::kOcclusion ? 1u << 23 : 0u);
    const float weight = on ? 1.0f - 1.0f / float(std::min(age + 2, s.cap)) : 0.0f;
    set(31, weight);                                                       // extra.w (the plain and the bounce forms)
    if (form == Form::kOcclusion) set(14, float(std::min(s.cap, 63)));     // lens.z the age cap
    if (form == Form::kBounce) {
      push[6] |= (1u << 30) | (3u << 26);            // the quarter size form; the history's own share of the clip box, 0.15 (ssgi_stable.h)
      set(14, float(std::min(s.cap, 16)));           // lens.z mcla_gpu_ssgi_test_history
      set(15, 2.0f);                                 // lens.w its clip's width
    }
    std::vector<float> out = pass.Frame({&current, &depth, &history, &depth_history, &stencil, &table}, push);
    history = out;
    if (frame >= frames - keep) on_frame(frames - 1 - frame, out);
  }
}

float Looked(float v) { return std::pow(std::clamp(v, 0.0f, 1.0f), kPower); }
// What the trail is measured in: the visibility, or for the bounce light its brightness with the sign turned, so that "darker" below reads "brighter".
float Raw(Form form, const std::vector<float>& out, size_t i) { return form == Form::kBounce ? -out[i * 4 + 1] : out[i * 4]; }
float Seen(Form form, const std::vector<float>& out, size_t i) { return form == Form::kBounce ? -out[i * 4 + 1] : Looked(out[i * 4]); }

// The road behind the car (within 1.5 m of its middle), in slices by distance behind the rear face. The car's own occlusion ends kReach behind it.
constexpr float kSlices[] = {0.0f, 0.6f, 1.2f, 2.0f, 3.0f, 4.0f, 5.0f};
constexpr int kSliceCount = int(sizeof(kSlices) / sizeof(kSlices[0])) - 1;
struct Trail {
  double darker[kSliceCount] = {};  // how much darker than the pass without a history (a cap of 1), the slice's mean, the visibility
  double looked[kSliceCount] = {};  // the same after the look's power
};

Trail Measure(Pass& pass, Form form, const std::vector<Pixel>& scene, const Settings& s) {
  constexpr int kKeep = 8;
  std::vector<double> mean(scene.size(), 0.0), mean_looked(scene.size(), 0.0), fresh(scene.size(), 0.0), fresh_looked(scene.size(), 0.0);
  Execute(pass, form, scene, s, kKeep, [&](int, const std::vector<float>& out) {
    for (size_t i = 0; i < scene.size(); ++i) {
      mean[i] += double(Raw(form, out, i)) / kKeep;
      mean_looked[i] += double(Seen(form, out, i)) / kKeep;
    }
  });
  Settings none = s;
  none.cap = 1;
  Execute(pass, form, scene, none, kKeep, [&](int, const std::vector<float>& out) {
    for (size_t i = 0; i < scene.size(); ++i) {
      fresh[i] += double(Raw(form, out, i)) / kKeep;
      fresh_looked[i] += double(Seen(form, out, i)) / kKeep;
    }
  });
  Trail t;
  size_t n[kSliceCount] = {};
  for (size_t i = 0; i < scene.size(); ++i) {
    const Pixel& p = scene[i];
    if (p.car || p.depth >= kSky || std::abs(p.x) > 1.5f) continue;
    const float behind = kRear - p.z;
    for (int k = 0; k < kSliceCount; ++k) {
      if (behind > kSlices[k] && behind <= kSlices[k + 1]) {
        t.darker[k] += fresh[i] - mean[i];
        t.looked[k] += fresh_looked[i] - mean_looked[i];
        ++n[k];
      }
    }
  }
  for (int k = 0; k < kSliceCount; ++k) {
    w::Require(n[k] > 0, "a slice of the road is not in the picture");
    t.darker[k] /= double(n[k]);
    t.looked[k] /= double(n[k]);
  }
  return t;
}

// Runs the pass as it is and as it was beside each other: every output of every kept frame, all four channels, of the pixels `where` picks must be the same bits.
template <class Where>
size_t Differing(Pass& pass, Form form, const std::vector<Pixel>& scene, Settings s, Where where) {
  constexpr int kKeep = 4;
  std::vector<std::vector<float>> now;
  Execute(pass, form, scene, s, kKeep, [&](int, const std::vector<float>& out) { now.push_back(out); });
  s.extra_flags |= kAsItWas;
  size_t frame = 0, differing = 0, asked = 0;
  Execute(pass, form, scene, s, kKeep, [&](int, const std::vector<float>& out) {
    for (size_t i = 0; i < scene.size(); ++i) {
      if (!where(scene[i])) continue;
      ++asked;
      if (std::memcmp(&out[i * 4], &now[frame][i * 4], 16) != 0) ++differing;
    }
    ++frame;
  });
  w::Require(asked > 1000, "too few pixels to compare");
  return differing;
}

// The shaded road near a car that drives: how far its mean over frames is from the answer, and how much a pixel changes from frame to frame, after the look's power.
struct Near {
  double bias = 0.0, spread = 0.0;
};
Near Beside(Pass& pass, Form form, const std::vector<Pixel>& scene, const Settings& s) {
  constexpr int kKeep = 16;
  std::vector<std::vector<float>> frames;
  Execute(pass, form, scene, s, kKeep, [&](int, const std::vector<float>& out) { frames.push_back(out); });
  Near result;
  size_t n = 0;
  for (size_t i = 0; i < scene.size(); ++i) {
    const Pixel& p = scene[i];
    if (p.car || p.depth >= kSky || p.truth >= 0.98f || p.z > kRear + kLength || std::abs(p.x) > kHalfWide + kReach) continue;
    double m = 0.0, q = 0.0;
    for (const auto& f : frames) {
      const double v = Looked(f[i * 4]);
      m += v / kKeep;
      q += v * v / kKeep;
    }
    result.spread += std::sqrt(std::max(q - m * m, 0.0));
    result.bias += m - double(Looked(p.truth));
    ++n;
  }
  result.spread /= double(std::max<size_t>(n, 1));
  result.bias /= double(std::max<size_t>(n, 1));
  return result;
}

}  // namespace

int main(int argc, char** argv) {
  w::fs::path gpu = w::fs::path(__FILE__).parent_path();
  if (argc > 1) gpu = argv[1];
  const std::string part = argc > 2 ? argv[2] : "";  // one part only: same-fused, same-plain, fused, plain, near, bounce (each runs in under a minute)
  const auto wanted = [&](const std::string& name) { return part.empty() || part == name; };
  try {
    std::ifstream file(gpu / "hlsl" / "ao_temporal_ps.hlsl", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    w::Require(!source.empty(), "cannot read ao_temporal_ps.hlsl");
    const std::vector<Pixel> scene = Scene();
    std::vector<Pixel> marked = Scene();
    Mark(marked, 0.0f);
    std::vector<Pixel> marked_aside = Scene();
    Mark(marked_aside, 4.0f);
    Pass plain(gpu, source, false);
    const auto row = [&](Pass& pass, Form form, uint32_t flags, float fps, float noise) {
      Settings s;
      s.fps = fps;
      s.noise = noise;
      s.extra_flags = flags;
      const Trail t = Measure(pass, form, scene, s);
      double worst = 0.0;
      std::printf("  %3.0f  %.2f  |", fps, noise);
      for (int k = 0; k < kSliceCount; ++k) {
        std::printf(" %.3f/%.3f |", t.darker[k], t.looked[k]);
        worst = std::max(worst, t.looked[k]);
      }
      std::printf("\n");
      std::fflush(stdout);
      return worst;
    };
    const auto head = [](const char* what) {
      std::printf("%s\n  fps  noise |", what);
      for (int k = 0; k < kSliceCount; ++k) std::printf("  %.1f-%.1f m  |", kSlices[k], kSlices[k + 1]);
      std::printf("\n");
    };
    const float rates[] = {30.0f, 60.0f, 240.0f};  // the slow and the fast end, where the trail is worst, and the usual
    struct Case {
      const char* name;
      Form form;
      double most;  // the darkest a slice may stay. The plain form restarts nothing, so a history can stay the whole margin below the answer
    };
    for (const Case c : {Case{"fused", Form::kOcclusion, 0.07}, Case{"plain", Form::kPlain, 0.1}}) {
      // Nothing changes but the road a moving car has been on.
      if (wanted(std::string("same-") + c.name)) {
        const auto everywhere = [](const Pixel& p) { return p.depth < kSky; };
        for (const float noise : {0.0f, 0.35f}) {
          Settings s;
          s.noise = noise;
          s.speed = 0.0f;
          const size_t parked = Differing(plain, c.form, marked, s, everywhere);
          s.speed = kSpeed;
          s.car_stands = true;
          const size_t passing = Differing(plain, c.form, marked, s, everywhere);
          s.car_stands = false;
          const size_t far_road = Differing(plain, c.form, marked_aside, s, [](const Pixel& p) { return !p.car && p.depth < kSky && std::abs(p.x) > 4.0f; });
          const size_t on_car = Differing(plain, c.form, marked, s, [](const Pixel& p) { return p.car; });
          const size_t contact = Differing(plain, Form::kContact, marked, s, everywhere);
          std::printf("%s, noise %.2f: pixel frames that differ from the pass as it was: standing car %zu, standing car and moving camera %zu, road far from a driving car %zu, the driving car %zu, contact image %zu\n",
                      c.name, noise, parked, passing, far_road, on_car, contact);
          std::fflush(stdout);
          w::Require(parked == 0, "a still scene is not as it was");
          w::Require(passing == 0, "a standing car seen by a moving camera changes the picture");
          w::Require(far_road == 0, "the road far from a driving car is not as it was");
          w::Require(on_car == 0, "a vehicle's own pixels are not as they were");
          w::Require(contact == 0, "the contact shadows' image is not as it was");
        }
      }
      if (!wanted(c.name)) continue;
      double worst_was = 0.0, worst_now = 0.0;
      for (const uint32_t flags : {kAsItWas, 0u}) {
        char what[160];
        std::snprintf(what, sizeof what, "occlusion, %s form, %s: darker than without a history (visibility / after the look's power)", c.name, flags ? "as it was" : "now");
        head(what);
        for (const float noise : {0.05f}) {  // the worse of with and without
          for (const float fps : rates) {
            double& worst = flags ? worst_was : worst_now;
            worst = std::max(worst, row(plain, c.form, flags, fps, noise));
          }
        }
      }
      std::printf("worst slice after the look's power: as it was %.3f, now %.3f\n", worst_was, worst_now);
      w::Require(worst_was > 0.2, "the pass as it was shows no trail here: this scene no longer tests one");
      w::Require(worst_now < c.most, "the road the car has left keeps a trail");
    }
    if (wanted("near")) {
      // Where the rule does act: the shaded road round a driving car, with the game's noise.
      std::printf("shaded road round a driving car, after the look's power (mean from the answer / change from frame to frame): without a history, as it was, now\n");
      for (const Form form : {Form::kOcclusion, Form::kPlain}) {
        for (const float noise : {0.05f, 0.2f}) {
          for (const float fps : {60.0f, 120.0f}) {
            Settings s;
            s.noise = noise;
            s.fps = fps;
            const Near now = Beside(plain, form, scene, s);
            s.extra_flags = kAsItWas;
            const Near was = Beside(plain, form, scene, s);
            s.cap = 1;
            const Near none = Beside(plain, form, scene, s);
            std::printf("  %s %3.0f fps noise %.2f: %+.4f / %.4f, %+.4f / %.4f, %+.4f / %.4f\n", form == Form::kOcclusion ? "fused" : "plain", fps, noise, none.bias, none.spread, was.bias, was.spread,
                        now.bias, now.spread);
            std::fflush(stdout);
            w::Require(now.spread <= none.spread * 0.8, "the road round a driving car is nearly as restless as with no history");
            if (form == Form::kOcclusion) w::Require(now.spread <= was.spread, "the road round a driving car is more restless than the pass as it was left it");
          }
        }
      }
    }
    if (part == "bounce") {  // only when asked for: it checks nothing
      // Measured, not checked: the bounce's colour is as it was. A pale car's paint lights the road round it.
      Pass gi(gpu, source, true);
      head("bounce light: BRIGHTER than without a history, as a share of the light at the paint");
      for (const float noise : {0.0f, 0.5f, 1.0f}) {
        for (const float fps : rates) row(gi, Form::kBounce, 0u, fps, noise);
      }
    }
    std::printf("PASS\n");
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
  return 0;
}
