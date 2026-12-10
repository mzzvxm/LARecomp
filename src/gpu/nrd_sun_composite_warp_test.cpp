// Exercise the city-sun layer composite on D3D12 WARP using odd-sized grids.
#define main resolve_range_test_main
#include "resolve_range_warp_test.cpp"
#undef main

static bool Fail(const char* text) {
  std::printf("FAIL: %s\n", text);
  return false;
}

static bool RunComposite(const fs::path& source, const fs::path& dxc) {
  const fs::path temp = fs::temp_directory_path() / ("larecomp_sun_composite_" + std::to_string(GetCurrentProcessId()));
  fs::create_directories(temp);
  const fs::path binary = temp / "composite.dxil";
  const auto args = L"-T cs_6_0 -E main -HV 2021 -all-resources-bound -Fo \"" + binary.wstring() +
                    L"\" \"" + (source / "hlsl/nrd_sun_composite_cs.hlsl").wstring() + L"\"";
  if (!RunDxc(dxc, args, temp / "dxc.log")) {
    std::printf("DXC log: %s\n", (temp / "dxc.log").string().c_str());
    return Fail("compile composite shader");
  }

  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> adapter;
  Rig rig;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) ||
      FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&rig.device))))
    return Fail("create WARP device");
  D3D12_COMMAND_QUEUE_DESC queue{};
  if (FAILED(rig.device->CreateCommandQueue(&queue, IID_PPV_ARGS(&rig.queue))) ||
      FAILED(rig.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&rig.allocator))) ||
      FAILED(rig.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, rig.allocator.Get(), nullptr,
                                           IID_PPV_ARGS(&rig.list))) ||
      FAILED(rig.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&rig.fence))))
    return Fail("create command objects");
  rig.list->Close();

  D3D12_DESCRIPTOR_RANGE ranges[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 0, 0, 0},
                                      {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 4, 0, 0}};
  D3D12_ROOT_PARAMETER params[2]{};
  for (uint32_t i = 0; i < 2; ++i) {
    params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[i].DescriptorTable = {1, &ranges[i]};
    params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  D3D12_ROOT_SIGNATURE_DESC root{};
  root.NumParameters = 2;
  root.pParameters = params;
  ComPtr<ID3DBlob> blob, errors;
  if (FAILED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &errors)) ||
      FAILED(rig.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                             IID_PPV_ARGS(&rig.root)))) return Fail("create root signature");
  const auto code = ReadFile(binary);
  D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
  pipeline.pRootSignature = rig.root.Get();
  pipeline.CS = {code.data(), code.size()};
  if (code.empty() || FAILED(rig.device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&rig.pso))))
    return Fail("create pipeline");
  D3D12_DESCRIPTOR_HEAP_DESC heap{};
  heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  heap.NumDescriptors = 6;
  heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if (FAILED(rig.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&rig.srv_heap)))) return Fail("create descriptor heap");

  constexpr uint32_t widths[] = {5, 3, 5, 3, 5, 5}, heights[] = {3, 2, 3, 2, 3, 3};
  constexpr DXGI_FORMAT formats[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
      DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R32_UINT};
  constexpr uint64_t offsets[] = {0, 1024, 1536, 2560};
  ComPtr<ID3D12Resource> images[6], upload, readback;
  const auto def = Heap(D3D12_HEAP_TYPE_DEFAULT), up = Heap(D3D12_HEAP_TYPE_UPLOAD), rb = Heap(D3D12_HEAP_TYPE_READBACK);
  auto cpu = rig.srv_heap->GetCPUDescriptorHandleForHeapStart();
  const UINT increment = rig.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  for (uint32_t i = 0; i < 6; ++i) {
    auto desc = Tex2D(widths[i], heights[i], i < 4 ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    desc.Format = formats[i];
    const auto state = i < 4 ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    if (FAILED(rig.device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                    IID_PPV_ARGS(&images[i])))) return Fail("create image");
    if (i < 4) {
      D3D12_SHADER_RESOURCE_VIEW_DESC view{};
      view.Format = formats[i]; view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      view.Texture2D.MipLevels = 1;
      rig.device->CreateShaderResourceView(images[i].Get(), &view, cpu);
    } else {
      D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
      view.Format = formats[i]; view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
      rig.device->CreateUnorderedAccessView(images[i].Get(), nullptr, &view, cpu);
    }
    cpu.ptr += increment;
  }
  D3D12_RESOURCE_DESC buffer{};
  buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width = 4096; buffer.Height = 1;
  buffer.DepthOrArraySize = 1; buffer.MipLevels = 1; buffer.SampleDesc.Count = 1;
  buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  if (FAILED(rig.device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                 nullptr, IID_PPV_ARGS(&upload))) ||
      FAILED(rig.device->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&readback)))) return Fail("create staging buffers");
  uint8_t* bytes = nullptr;
  if (FAILED(upload->Map(0, nullptr, reinterpret_cast<void**>(&bytes)))) return Fail("map upload");
  std::memset(bytes, 0, 4096);
  for (uint32_t y = 0; y < 3; ++y) for (uint32_t x = 0; x < 5; ++x) {
    auto* pixel = bytes + offsets[0] + y * 256 + x * 4;
    pixel[0] = pixel[2] = pixel[3] = 255;
    pixel[1] = x == 0 ? 51 : 255;
    if (x == 4 && y == 2) pixel[2] = 0;
    const float z = x == 4 ? 20.0f : x == 3 && y == 2 ? 30.0f : 10.0f;
    std::memcpy(bytes + offsets[2] + y * 256 + x * 4, &z, 4);
  }
  for (uint32_t y = 0; y < 2; ++y) for (uint32_t x = 0; x < 3; ++x) {
    auto* pixel = bytes + offsets[1] + y * 256 + x * 4;
    pixel[0] = pixel[2] = pixel[3] = 255;
    pixel[1] = x == 2 ? 204 : 128;
    const float z = x == 2 ? 20.0f : 10.0f;
    std::memcpy(bytes + offsets[3] + y * 256 + x * 4, &z, 4);
  }
  upload->Unmap(0, nullptr);
  rig.allocator->Reset();
  rig.list->Reset(rig.allocator.Get(), rig.pso.Get());
  for (uint32_t i = 0; i < 4; ++i) {
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
    src.pResource = upload.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Offset = offsets[i];
    src.PlacedFootprint.Footprint = {formats[i], widths[i], heights[i], 1, 256};
    dst.pResource = images[i].Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    rig.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    const auto barrier = Transition(images[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    rig.list->ResourceBarrier(1, &barrier);
  }
  ID3D12DescriptorHeap* heaps[] = {rig.srv_heap.Get()};
  rig.list->SetDescriptorHeaps(1, heaps);
  rig.list->SetComputeRootSignature(rig.root.Get());
  auto gpu = rig.srv_heap->GetGPUDescriptorHandleForHeapStart();
  rig.list->SetComputeRootDescriptorTable(0, gpu);
  gpu.ptr += 4 * increment;
  rig.list->SetComputeRootDescriptorTable(1, gpu);
  rig.list->Dispatch(1, 1, 1);
  for (uint32_t i = 4; i < 6; ++i) {
    const auto barrier = Transition(images[i].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    rig.list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
    src.pResource = images[i].Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = readback.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Offset = (i - 4) * 1024;
    dst.PlacedFootprint.Footprint = {formats[i], widths[i], heights[i], 1, 256};
    rig.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  }
  rig.list->Close();
  ID3D12CommandList* lists[] = {rig.list.Get()};
  rig.queue->ExecuteCommandLists(1, lists);
  if (!WaitIdle(rig)) return Fail("GPU completion");
  void* mapped = nullptr;
  if (FAILED(readback->Map(0, nullptr, &mapped))) return Fail("map result");
  const auto* result = static_cast<const uint8_t*>(mapped);
  const auto color = [&](uint32_t x, uint32_t y) { return result[y * 256 + x * 4 + 1]; };
  const auto coverage = [&](uint32_t x, uint32_t y) {
    uint32_t value;
    std::memcpy(&value, result + 1024 + y * 256 + x * 4, 4);
    return value;
  };
  const bool ok = color(0, 0) == 51 && color(1, 0) == 128 && color(2, 0) == 128 &&
                  color(4, 0) == 204 && color(3, 2) == 255 && coverage(3, 2) == 0 &&
                  color(4, 2) == 255 && coverage(4, 2) == 1;
  std::printf("near %u, far/miss %u, boundary %u, far depth %u, missing %u/%u, excluded %u/%u\n",
              color(0, 0), color(1, 0), color(2, 0), color(4, 0), color(3, 2), coverage(3, 2),
              color(4, 2), coverage(4, 2));
  readback->Unmap(0, nullptr);
  if (!ok) return Fail("depth-aware composite or missing coverage");
  std::puts("PASS: odd-grid composite preserves near, far, miss and depth separation");
  return true;
}

int main(int argc, char** argv) {
  if (argc != 3) {
    std::puts("SKIPPED: give the src/gpu folder and dxc.exe");
    return 0;
  }
  return RunComposite(argv[1], argv[2]) ? 0 : 1;
}
