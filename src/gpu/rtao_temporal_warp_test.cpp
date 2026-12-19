// The traced occlusion's accumulation (hlsl/ao_temporal_ps.hlsl, the fused traced variant that the default ray traced occlusion runs once a frame over its half size image) on the D3D12 software
// adapter: the pass's own text, compiled by dxc, wrapped in a compute shader that calls its pixel function once for every pixel of a synthetic flat surface, frame after frame, with each
// frame's result given back as the next frame's history, as the game does. The push block's flags are the host's own (rtao_rules.h SharedFilterFlags), so the view the host reports is what the shader runs.
//
// What it answers. One traced sample is one ray, open or blocked. A surface that is blocked now and then (a car's glass beside a pillar) keeps a few blocked samples in its history, each a dip
// of 1/age in the pixel's open fraction, and the compose pass raises the open fraction to the look's power (3.6 at the default look), which makes a dip three and a half times as deep. A
// pixel with no history takes the plane-aware mean of this frame's samples round it instead, and one blocked ray is then a round dark spot a few pixels wide.
//
// The pause, map and photo view has no vehicle table, so a vehicle's pixel there finds no row and, without the flag the host sets for the pause view (bit 21), has no history: a car's glass in the pause
// view came out as scattered round dark spots. With the flag the pixel takes the camera's motion like the world's and keeps its history.
//
// Scenes (all a flat surface facing the camera, a view whose space is the world's, the history's motion the identity):
//   D  no history          a blocked sample with the history off (a cut, a surface just come into view): the pixel is the plane-aware mean of the 3 x 3 samples round it. This is the disc.
//   E  a paused car        every pixel is a vehicle's. In the pause view one blocked sample against a history of 32 must dip like the world's own surface does; in the live flags, which give a vehicle with no
//                          table row no history, it must be the disc of scene D.
//   F  a steady paused car the same pixels blocked in 3 percent of their samples, 70 frames of one sample a pixel. The result, taken to the look's power as the compose does, is measured as the share of
//                          pixels at least 25 percent (and 6 percent) under the median of the 5 x 5 texels round them (11 x 11 pixels of the picture at the half size the trace runs at): in the pause view it
//                          must be the world's own, without the flag the discs make a share of the pixels deep spots.
//
//   cmake --build <build dir> --target larecomp_rtao_temporal_warp_test
//   <build dir>/src/gpu/larecomp_rtao_temporal_warp_test [<src/gpu dir>]     (Windows; it needs WARP and the dxc of the build)
#include "rtao_rules.h"
#include "warp_shader_harness.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace w = warp_test;
using w::ComPtr;

namespace {

constexpr float kTanX = 0.9f, kTanY = 0.6f;
constexpr float kPower = 3.6f;        // the default look's power (ao.cpp kLooks)
constexpr float kSurface = 10.0f;     // the flat surface's distance along the view axis
constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
constexpr int kImages = 5;            // raw samples (slot 1), normals (slot 2), linear depth (slot 3), history (slot 4), vehicle ids (slot 5)

// One frame of the pass on WARP over images of kW x kH; the images are RGBA 32 bit floats and the pass's output has the same layout (x the result, y the depth, z the age state, w the variance),
// so a frame's output is the next frame's history image as it stands.
class Pass {
 public:
  Pass(const w::fs::path& gpu, const std::string& source, int width, int height) : width_(width), height_(height) {
    const std::string shader = "#define AO_DEPTH_MS 0\n#define main PixelMain\n" + source +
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
    D3D12_DESCRIPTOR_RANGE uint_range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 2, 0};  // g_utextures: the pass reads the vehicle stencil in its other variants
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
    pitch_ = (UINT(width_) * 16u + 255u) & ~255u;
    for (int i = 0; i < kImages; ++i) {
      D3D12_RESOURCE_DESC td{};
      td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      td.Width = UINT64(width_);
      td.Height = UINT(height_);
      td.DepthOrArraySize = td.MipLevels = 1;
      td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      td.SampleDesc.Count = 1;
      w::Require(SUCCEEDED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&textures_[i]))), "texture");
      const auto bd = w::Buffer(uint64_t(pitch_) * uint64_t(height_), D3D12_RESOURCE_FLAG_NONE);
      w::Require(SUCCEEDED(device_->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploads_[i]))), "upload");
      D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
      srv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.Texture2D.MipLevels = 1;
      D3D12_CPU_DESCRIPTOR_HANDLE handle = heap_->GetCPUDescriptorHandleForHeapStart();
      handle.ptr += size_t(increment) * size_t(i + 1);  // slots 1 to 5
      device_->CreateShaderResourceView(textures_[i].Get(), &srv, handle);
    }
    count_ = size_t(width_) * size_t(height_) * 4u;
    const auto output_desc = w::Buffer(count_ * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), read_desc = w::Buffer(count_ * 4, D3D12_RESOURCE_FLAG_NONE);
    w::Require(SUCCEEDED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &output_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&output_))) &&
                   SUCCEEDED(device_->CreateCommittedResource(&read, D3D12_HEAP_FLAG_NONE, &read_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&result_))),
               "output buffers");
  }

  // Runs one frame over the four images (each width x height RGBA floats) with the push block, and returns the pass's output (RGBA floats, a pixel after another).
  std::vector<float> Frame(const std::array<const std::vector<float>*, kImages>& images, const std::array<uint32_t, 32>& push) {
    for (int i = 0; i < kImages; ++i) {
      w::Require(images[size_t(i)]->size() == count_, "image size");
      void* mapped = nullptr;
      D3D12_RANGE no_read{0, 0};
      w::Require(SUCCEEDED(uploads_[i]->Map(0, &no_read, &mapped)), "map");
      for (int y = 0; y < height_; ++y) {
        std::memcpy(static_cast<char*>(mapped) + size_t(y) * pitch_, images[size_t(i)]->data() + size_t(y) * size_t(width_) * 4u, size_t(width_) * 16u);
      }
      uploads_[i]->Unmap(0, nullptr);
    }
    w::Require(SUCCEEDED(allocator_->Reset()) && SUCCEEDED(list_->Reset(allocator_.Get(), pipeline_.Get())), "reset list");
    for (int i = 0; i < kImages; ++i) {
      Transition(textures_[i].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
      D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
      src.pResource = uploads_[i].Get();
      src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      src.PlacedFootprint.Footprint = {DXGI_FORMAT_R32G32B32A32_FLOAT, UINT(width_), UINT(height_), 1, pitch_};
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
    list_->Dispatch(UINT((size_t(width_) * size_t(height_) + 63) / 64), 1, 1);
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
    D3D12_RANGE wanted{0, count_ * 4};
    w::Require(SUCCEEDED(result_->Map(0, &wanted, &mapped)), "result map");
    std::vector<float> out(count_);
    std::memcpy(out.data(), mapped, count_ * 4);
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

  int width_, height_;
  UINT pitch_ = 0;
  size_t count_ = 0;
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

uint32_t Hash(uint32_t x, uint32_t y, uint32_t frame) {
  uint32_t h = x * 0x9E3779B1u ^ (y + 0x7F4A7C15u) * 0x85EBCA6Bu ^ (frame + 0x165667B1u) * 0xC2B2AE35u;
  h ^= h >> 16;
  h *= 0x7FEB352Du;
  h ^= h >> 15;
  h *= 0x846CA68Bu;
  h ^= h >> 16;
  return h;
}

struct Run {
  int width = 48, height = 48;
  int frames = 1;
  float cap = 32.0f;
  bool history = true;        // the history is on (the host's rt_history.on)
  bool pause_view = false;    // the host's trigger_pause_: the pause, map and photo view
  uint32_t vehicle = 0;       // the vehicle id of every pixel (0 = the world)
  // The depth of the pixel (the flat surface unless a scene changes it) and the open value of its sample this frame (1 open, 0 blocked).
  std::function<float(int, int)> depth = [](int, int) { return kSurface; };
  std::function<float(int, int, int)> open = [](int, int, int) { return 1.0f; };
  // Called with every frame's output.
  std::function<void(int, const std::vector<float>&)> on_frame;
};

// Runs the frames: every frame's samples go in as the raw image (open, valid, rays / 4, 1), the output of the last frame as the history.
std::vector<float> Execute(Pass& pass, const Run& run) {
  const size_t count = size_t(run.width) * size_t(run.height);
  std::vector<float> raw(count * 4), normal(count * 4), depth(count * 4), history(count * 4, 0.0f), ids(count * 4, 0.0f), out;
  for (int y = 0; y < run.height; ++y) {
    for (int x = 0; x < run.width; ++x) {
      const size_t i = size_t(y) * size_t(run.width) + size_t(x);
      normal[i * 4 + 2] = -1.0f;  // the surface faces the camera
      depth[i * 4] = run.depth(x, y);
      ids[i * 4] = float(run.vehicle);
      // the depth pass marks a vehicle's pixel in the lowest bit of its depth (ao_common.hlsli AoSetVehicleBit)
      if (run.vehicle != 0u) depth[i * 4] = std::bit_cast<float>(std::bit_cast<uint32_t>(depth[i * 4]) | 1u);
    }
  }
  std::array<uint32_t, 32> push{};
  const auto set = [&](int at, float value) { push[size_t(at)] = std::bit_cast<uint32_t>(value); };
  push[0] = kNoSlot;  // slots.x the vehicle table: none (the pause view has none; a vehicle's id has no row)
  push[1] = 2;        // slots.y the normal image
  push[2] = 1;        // slots.z the raw samples
  push[3] = 3;        // slots.w the linear depth
  push[4] = 4;        // slots2.x the history
  push[5] = 5;        // slots2.y the vehicle ids
  push[6] = mcla::gpu::rtao::SharedFilterFlags(run.history, run.pause_view);  // slots2.z the flags, as the host composes them
  push[7] = kNoSlot;  // slots2.w the stencil plane: none
  set(8, float(run.width));
  set(9, float(run.height));
  set(10, float(run.width));
  set(11, float(run.height));
  set(12, kTanX);
  set(13, kTanY);
  set(14, run.cap);
  set(16, 1.0f);  // lin, shape, light: the rows of the identity motion
  set(21, 1.0f);
  set(26, 1.0f);
  set(28, kTanX);   // extra.x the history's lens
  set(29, 1000.0f); // extra.y the farthest distance the pass takes
  set(30, kTanY);
  set(31, 1.0f);
  for (int frame = 0; frame < run.frames; ++frame) {
    for (int y = 0; y < run.height; ++y) {
      for (int x = 0; x < run.width; ++x) {
        const size_t i = (size_t(y) * size_t(run.width) + size_t(x)) * 4u;
        raw[i] = run.open(x, y, frame);
        raw[i + 1] = 1.0f;   // valid
        raw[i + 2] = 0.25f;  // one ray of four
        raw[i + 3] = 1.0f;
      }
    }
    out = pass.Frame({&raw, &normal, &depth, &history, &ids}, push);
    history = out;
    if (run.on_frame) run.on_frame(frame, out);
  }
  return out;
}

// The open fraction of the output pixel (x, y).
float OpenAt(const std::vector<float>& out, int width, int x, int y) { return out[(size_t(y) * size_t(width) + size_t(x)) * 4u]; }
float Looked(float open) { return std::pow(std::clamp(open, 0.0f, 1.0f), kPower); }

// The share of the pixels (percent) whose value after the look's power is at least `depth` (a fraction) under the median of the 5 x 5 pixels round them, which is the 11 x 11 pixels of the picture
// at the half size the trace runs at: how much of the surface shows as dark spots against its own tone.
double SpotShare(const std::vector<float>& out, int width, int height, float depth) {
  int spots = 0, checked = 0;
  for (int y = 4; y < height - 4; ++y) {
    for (int x = 4; x < width - 4; ++x) {
      float window[25];
      int n = 0;
      for (int j = -2; j <= 2; ++j) {
        for (int i = -2; i <= 2; ++i) window[n++] = Looked(OpenAt(out, width, x + i, y + j));
      }
      std::nth_element(window, window + 12, window + 25);
      const float median = window[12];
      if (median > 0.0f && (median - Looked(OpenAt(out, width, x, y))) / median >= depth) ++spots;
      ++checked;
    }
  }
  return 100.0 * double(spots) / double(checked);
}

// Scene F: the spot share at `depth`, averaged over the last frames of a steady surface (a vehicle's, or the world's with id 0) blocked in `block` of its samples.
double SteadySurface(Pass& pass, float block, uint32_t vehicle, bool pause_view, float depth) {
  Run run;
  run.frames = 70;
  run.vehicle = vehicle;
  run.pause_view = pause_view;
  run.open = [block](int x, int y, int frame) { return float(Hash(uint32_t(x), uint32_t(y), uint32_t(frame))) / 4294967296.0f >= block ? 1.0f : 0.0f; };
  double total = 0.0;
  int taken = 0;
  run.on_frame = [&](int frame, const std::vector<float>& out) {
    if (frame < 46 || frame % 4 != 2) return;  // six frames, four apart: the history has run past its age cap
    total += SpotShare(out, run.width, run.height, depth);
    ++taken;
  };
  Execute(pass, run);
  return total / taken;
}

// Scenes D and E: a full history (all open, `warm` frames) and one blocked sample in the next frame (with `history` false the frame has none). Returns the deepest dip of the looked value under
// the surface's own, as a share of it, in the 7 x 7 pixels round the sample.
double OneBlockedSample(Pass& pass, bool history, int warm, uint32_t vehicle = 0, bool pause_view = false) {
  Run run;
  run.frames = warm + 1;
  run.history = history;
  run.vehicle = vehicle;
  run.pause_view = pause_view;
  const int cx = 24, cy = 24;
  run.open = [=](int x, int y, int frame) { return frame == warm && x == cx && y == cy ? 0.0f : 1.0f; };
  const auto out = Execute(pass, run);
  const float own = Looked(1.0f);
  double peak = 0.0;
  for (int j = -3; j <= 3; ++j) {
    for (int i = -3; i <= 3; ++i) peak = std::max(peak, double((own - Looked(OpenAt(out, run.width, cx + i, cy + j))) / own));
  }
  return peak;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const w::fs::path gpu = argc > 1 ? w::fs::path(argv[1]) : w::fs::path(__FILE__).parent_path();
    std::ifstream file(gpu / "hlsl/ao_temporal_ps.hlsl", std::ios::binary);
    w::Require(bool(file), "cannot read the temporal pass");
    const std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    Pass pass(gpu, source, 48, 48);
    int failures = 0;
    const auto verdict = [&](bool ok) { failures += !ok; return ok ? "PASS" : "FAIL"; };

    // Scene D. The blocked sample where the history does not hold: the plane-aware mean of the 3 x 3 samples round the pixel.
    const double disc = OneBlockedSample(pass, false, 0);
    {
      // The 3 x 3 weights are exp(-0.5 d^2): the pixel's own 1, an edge neighbour's e^-0.5, a corner's e^-1; the sample's own pixel keeps 1 / (1 + 4 e^-0.5 + 4 e^-1) of the dip.
      const double want_open = 1.0 - 1.0 / (1.0 + 4.0 * std::exp(-0.5) + 4.0 * std::exp(-1.0));
      std::printf("%s D no history: the deepest dip is %.2f percent (the mean of the 3 x 3 says %.2f)\n", verdict(std::abs((1.0 - disc) - std::pow(want_open, kPower)) < 0.002), disc * 100.0,
                  100.0 * (1.0 - std::pow(want_open, kPower)));
    }

    // Scene E. A paused car's glass, one blocked sample against a history of 32.
    {
      const double world = OneBlockedSample(pass, true, 40), paused = OneBlockedSample(pass, true, 40, 5, true), live_flags = OneBlockedSample(pass, true, 40, 5, false);
      std::printf("E a car's pixel, one blocked sample against a history of 32: the deepest dip %.1f percent in the pause view (the world's own %.1f), %.1f percent with the live flags\n", paused * 100.0,
                  world * 100.0, live_flags * 100.0);
      std::printf("%s E in the pause view a vehicle pixel takes the history like the world (%.2f against %.2f percent, the dip of 1/32 of the open fraction at the power)\n",
                  verdict(std::abs(paused - world) < 0.002 && paused > 0.08 && paused < 0.14), paused * 100.0, world * 100.0);
      std::printf("%s E without the flag a vehicle pixel has no history and shows the disc of scene D (%.1f against %.1f percent)\n", verdict(std::abs(live_flags - disc) < 0.002 && live_flags > 0.4),
                  live_flags * 100.0, disc * 100.0);
    }

    // Scene F. A steady paused car whose samples are blocked in 3 percent of the frames: the dark spots at 25 percent under their surroundings, and at 6 percent.
    {
      const auto share = [&](uint32_t vehicle, bool pause_view, float depth) { return SteadySurface(pass, 0.03f, vehicle, pause_view, depth); };
      const double world_deep = share(0, false, 0.25f), paused_deep = share(5, true, 0.25f), live_deep = share(5, false, 0.25f);
      const double world_all = share(0, false, 0.06f), paused_all = share(5, true, 0.06f), live_all = share(5, false, 0.06f);
      std::printf("F a car's pixels blocked in 3 percent of their samples, pixels under their surroundings by 25 percent: %.2f percent in the pause view (the world's own %.2f), %.2f percent with the live flags\n",
                  paused_deep, world_deep, live_deep);
      std::printf("F the same by 6 percent: %.2f percent in the pause view (the world's own %.2f), %.2f percent with the live flags\n", paused_all, world_all, live_all);
      std::printf("%s F in the pause view the car's glass shows the world's spots (%.2f and %.2f percent against %.2f and %.2f)\n",
                  verdict(std::abs(paused_deep - world_deep) < 0.5 && std::abs(paused_all - world_all) < 0.5), paused_deep, paused_all, world_deep, world_all);
      std::printf("%s F without the flag the car's glass shows deep dark spots the world's surface does not (%.2f against %.2f percent)\n", verdict(live_deep > world_deep + 5.0), live_deep, world_deep);
    }
    std::printf("%s: the traced occlusion's accumulation on WARP\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
