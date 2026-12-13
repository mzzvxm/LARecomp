// Run the visibility-only shader against the CPU twin on D3D12 WARP.
#define main ao_geometry_test_main
#include "ao_bitmask_test.cpp"
#undef main
#include "warp_shader_harness.h"

#include <bit>

namespace w = warp_test;
using w::ComPtr;

namespace {
float Probe(const std::vector<uint8_t>& code, const t::Chains& c, const std::array<uint32_t, 32>& push) {
  ComPtr<IDXGIFactory4> factory; ComPtr<IDXGIAdapter> adapter; ComPtr<ID3D12Device> device;
  w::Require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
             SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
             SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "WARP unavailable");
  D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 0, 0};
  D3D12_ROOT_PARAMETER root_params[3]{};
  root_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  root_params[0].DescriptorTable = {1, &range};
  root_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  root_params[1].Descriptor = {0, 5};
  root_params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  root_params[2].Constants = {0, 4, 32};
  D3D12_ROOT_SIGNATURE_DESC desc{}; desc.NumParameters = 3; desc.pParameters = root_params;
  ComPtr<ID3DBlob> blob, errors; ComPtr<ID3D12RootSignature> root;
  w::Require(SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) &&
             SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root))), "root signature");
  D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{}; pipeline_desc.pRootSignature = root.Get(); pipeline_desc.CS = {code.data(), code.size()};
  ComPtr<ID3D12PipelineState> pipeline;
  w::Require(SUCCEEDED(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline))), "pipeline");
  D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 3; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  ComPtr<ID3D12DescriptorHeap> heap;
  w::Require(SUCCEEDED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))), "descriptor heap");
  D3D12_COMMAND_QUEUE_DESC qd{}; ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list; ComPtr<ID3D12Fence> fence;
  w::Require(SUCCEEDED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) &&
             SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
             SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pipeline.Get(), IID_PPV_ARGS(&list))) &&
             SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "command setup");
  const auto def = w::Heap(D3D12_HEAP_TYPE_DEFAULT), upload = w::Heap(D3D12_HEAP_TYPE_UPLOAD), read = w::Heap(D3D12_HEAP_TYPE_READBACK);
  std::array<ComPtr<ID3D12Resource>, 3> textures, uploads;
  auto handle = heap->GetCPUDescriptorHandleForHeapStart();
  const UINT increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  for (int level = 0; level < 3; ++level) {
    D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = c.w[level]; td.Height = c.h[level];
    td.DepthOrArraySize = td.MipLevels = 1; td.Format = DXGI_FORMAT_R32_FLOAT; td.SampleDesc.Count = 1;
    w::Require(SUCCEEDED(device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&textures[level]))), "depth texture");
    const UINT pitch = (UINT(c.w[level]) * 4u + 255u) & ~255u;
    const auto bd = w::Buffer(uint64_t(pitch) * c.h[level], D3D12_RESOURCE_FLAG_NONE);
    w::Require(SUCCEEDED(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploads[level]))), "depth upload");
    void* mapped = nullptr; D3D12_RANGE no_read{0, 0};
    w::Require(SUCCEEDED(uploads[level]->Map(0, &no_read, &mapped)), "depth map");
    for (int y = 0; y < c.h[level]; ++y) std::memcpy(static_cast<char*>(mapped) + size_t(y) * pitch, c.depth[level].data() + size_t(y) * c.w[level], size_t(c.w[level]) * 4);
    uploads[level]->Unmap(0, nullptr);
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{}; src.pResource = uploads[level].Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, UINT(c.w[level]), UINT(c.h[level]), 1, pitch};
    dst.pResource = textures[level].Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER barrier{}; barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; barrier.Transition.pResource = textures[level].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST; barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &barrier);
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{}; srv.Format = DXGI_FORMAT_R32_FLOAT; srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; srv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(textures[level].Get(), &srv, handle); handle.ptr += increment;
  }
  const auto output_desc = w::Buffer(4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), read_desc = w::Buffer(4, D3D12_RESOURCE_FLAG_NONE);
  ComPtr<ID3D12Resource> output, result;
  w::Require(SUCCEEDED(device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &output_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&output))) &&
             SUCCEEDED(device->CreateCommittedResource(&read, D3D12_HEAP_FLAG_NONE, &read_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&result))), "output buffers");
  ID3D12DescriptorHeap* heaps[] = {heap.Get()}; list->SetDescriptorHeaps(1, heaps); list->SetComputeRootSignature(root.Get());
  list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart()); list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
  list->SetComputeRoot32BitConstants(2, 32, push.data(), 0); list->Dispatch(1, 1, 1);
  D3D12_RESOURCE_BARRIER barrier{}; barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; barrier.Transition.pResource = output.Get();
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS; barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
  list->ResourceBarrier(1, &barrier); list->CopyResource(result.Get(), output.Get());
  w::Require(SUCCEEDED(list->Close()), "close list"); ID3D12CommandList* lists[] = {list.Get()}; queue->ExecuteCommandLists(1, lists);
  w::Require(SUCCEEDED(queue->Signal(fence.Get(), 1)), "signal"); HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  w::Require(event != nullptr, "event"); const HRESULT armed = fence->SetEventOnCompletion(1, event);
  const DWORD waited = SUCCEEDED(armed) ? WaitForSingleObject(event, 60000) : WAIT_FAILED; CloseHandle(event); w::Require(waited == WAIT_OBJECT_0, "GPU wait");
  void* mapped = nullptr; D3D12_RANGE wanted{0, 4}; w::Require(SUCCEEDED(result->Map(0, &wanted, &mapped)), "result map");
  const float value = *static_cast<float*>(mapped); D3D12_RANGE empty{0, 0}; result->Unmap(0, &empty); return value;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const w::fs::path gpu = argc > 1 ? w::fs::path(argv[1]) : w::fs::path(__FILE__).parent_path();
    std::ifstream file(gpu / "hlsl/ao_main_ps.hlsl", std::ios::binary);
    w::Require(bool(file), "cannot read AO shader");
    const std::string project((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto compile = [&](bool plant, bool force_sector = false) {
      std::string shader = project;
      if (plant) {
        const std::string from = "g_push.shape.z, limit_vehicles", to = "0.0f, limit_vehicles";
        size_t pos = 0, count = 0;
        while ((pos = shader.find(from, pos)) != std::string::npos) { shader.replace(pos, from.size(), to); pos += to.size(); ++count; }
        w::Require(count == 2, "cannot plant the ignored-thickness defect");
      }
      if (force_sector) {
        const std::string from = "uint width = stop > start ? stop - start : 0u;";
        const auto pos = shader.find(from);
        w::Require(pos != std::string::npos, "cannot plant the forced-sector defect");
        shader.replace(pos, from.size(), from + " if (width == 0u && hi > lo + 1e-4f) width = 1u;");
      }
      shader = "#define AO_BITMASK 1\n#define AO_SLICES 3\n#define AO_STEPS 3\n#define main ProjectAo\n" + shader +
               "\n#undef main\nRWStructuredBuffer<float> output_value : register(u0, space5);\n"
               "[numthreads(1,1,1)] void main(uint3 id : SV_DispatchThreadID) { output_value[0] = ProjectAo(float4(g_push.light.xy, 0, 1)).x; }\n";
      return w::Compile(gpu, shader.c_str());
    };
    const auto good = compile(false), planted = compile(true), forced_sector = compile(false, true);
    h::Params params; params.power = 1; params.floor = 0; params.noise_lattice = 13;
    t::GiParams gi; gi.ao = params; gi.thickness = 1; gi.noise_lattice = 13; gi.far_reach = 0; gi.far_steps = 0; gi.facing_weight = 0;
    bool caught = false; int failures = 0;
    constexpr int height = 360, width = 640;
    for (const Scene& scene : kScenes) {
      if (scene.kind != Kind::kRoad && scene.kind != Kind::kPole && scene.kind != Kind::kBars) continue;
      t::ChainInput input; input.width = width; input.height = height; input.tan_y = kTanY;
      input.depth = [&](int x, int y) { const V3 ray = PixelRay(x, y, width, height); return std::min(Hit(scene.kind, {0, 0, 0}, ray) * ray.z, kInf); };
      input.colour = [](int, int) { return t::Rgb{}; };
      const auto chains = t::BuildChains(input, params);
      int px = int((scene.receiver.x / scene.receiver.z / chains.tan_x + 1.0f) * 0.5f * width);
      int py = int((1.0f - scene.receiver.y / scene.receiver.z / kTanY) * 0.5f * height);
      int frame = 0; float separation = 0;
      if (scene.kind != Kind::kRoad) {
        const int cx = px, cy = py;
        for (int y = cy - 6; y <= cy + 6; y += 3) for (int x = cx - 12; x <= cx + 12; x += 2) for (int f = 0; f < 13; ++f) {
          if (std::fabs(t::Depth0(chains, x, y) - 8.0f) > 0.01f) continue;
          gi.thickness = 1; const float finite = t::GiMain(chains, gi, x, y, f).visibility;
          gi.thickness = 0; const float solid = t::GiMain(chains, gi, x, y, f).visibility;
          if (std::fabs(finite - solid) > separation) { separation = std::fabs(finite - solid); px = x; py = y; frame = f; }
        }
      }
      gi.thickness = 1; const float expected = t::GiMain(chains, gi, px, py, frame).visibility;
      std::array<uint32_t, 32> push{};
      const auto set = [&](int at, float value) { push[at] = std::bit_cast<uint32_t>(value); };
      push[2] = 0; push[3] = 1; push[4] = 2; push[5] = (1u << 30) | uint32_t(frame);
      set(8, width); set(9, height); set(10, width); set(11, height);
      set(12, chains.tan_x); set(13, chains.tan_y); set(14, params.radius); set(15, params.ratio);
      set(20, 1); set(21, 0); set(22, 1); set(24, float(px) + 0.5f); set(25, float(py) + 0.5f); set(29, 1000);
      const float actual = Probe(good, chains, push), defect = Probe(planted, chains, push);
      const bool ok = std::fabs(actual - expected) <= 1.0f / 32.0f;
      const bool detects = std::fabs(defect - expected) > 1.0f / 32.0f;
      caught |= detects; failures += !ok;
      std::printf("%s %s: shader %.5f twin %.5f planted %.5f (tolerance 1/32)\n", ok ? "PASS" : "FAIL", scene.name, actual, expected, defect);
    }
    {
      const auto chains = GrazingRoadChains();
      h::Params road; road.noise_lattice = 13;
      t::GiParams road_gi; road_gi.ao = road; road_gi.thickness = 1; road_gi.noise_lattice = 13;
      road_gi.far_reach = 0; road_gi.far_steps = 0; road_gi.facing_weight = 0;
      std::array<uint32_t, 32> push{};
      const auto set = [&](int at, float value) { push[at] = std::bit_cast<uint32_t>(value); };
      push[2] = 0; push[3] = 1; push[4] = 2;
      set(8, 640); set(9, 360); set(10, 640); set(11, 360);
      set(12, chains.tan_x); set(13, chains.tan_y); set(14, road.radius); set(15, road.ratio);
      set(20, road.power); set(21, road.floor); set(22, 1); set(29, 1000);
      double actual = 0, expected = 0, defect = 0;
      int count = 0;
      for (int y : {315, 325}) for (int x : {300, 320, 340}) for (int frame = 0; frame < 13; ++frame) {
        push[5] = (1u << 30) | uint32_t(frame);
        set(24, float(x) + 0.5f); set(25, float(y) + 0.5f);
        expected += t::GiMain(chains, road_gi, x, y, frame).visibility;
        actual += Probe(good, chains, push);
        defect += Probe(forced_sector, chains, push);
        ++count;
      }
      actual /= count; expected /= count; defect /= count;
      const bool ok = std::fabs(actual - expected) <= 1.0 / 32.0 && actual - defect > 0.004;
      failures += !ok;
      std::printf("%s grazing road: shader %.5f twin %.5f forced-sector %.5f\n",
                  ok ? "PASS" : "FAIL", actual, expected, defect);
    }
    if (!caught) { std::puts("FAIL: ignoring thickness escaped the test"); ++failures; }
    std::printf("%s: AO shader on WARP; planted defect %s\n", failures ? "FAIL" : "PASS", caught ? "caught" : "not caught");
    return failures ? 1 : 0;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what()); return 1;
  }
}
