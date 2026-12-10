#define main original_resolve_range_main
#include "resolve_range_warp_test.cpp"
#undef main

static bool fail(const char* message, HRESULT hr = S_OK) {
  std::printf("FAIL %s (0x%08lx)\n", message, static_cast<unsigned long>(hr));
  return false;
}
// Compile the project's shader against the player-local NRD headers, then use
// WARP to read two distinct samples from a 4x MSAA render target.
static bool RunMsaa(const fs::path& gpu, const fs::path& dxc, const fs::path& nrd) {
  const fs::path root = fs::temp_directory_path() / ("larecomp_bounce_msaa_" + std::to_string(GetCurrentProcessId()));
  fs::create_directories(root);
  std::ofstream(root / "probe.hlsl") << "#define BOUNCE_MS 1\n#include \"nrd_bounce_cs.hlsl\"\n"
    "[numthreads(1,1,1)] void Probe(uint3 id : SV_DispatchThreadID) { g_output[id.xy] = Surface(g.slots.x, int2(id.xy), true); }\n";
  std::ofstream(root / "fill.hlsl") << "float4 Fill(float4 p:SV_Position, uint s:SV_SampleIndex):SV_Target { return float4(float(s+1),0,0,1); }\n";
  const auto inc = L" -I \"" + (gpu / "hlsl").wstring() + L"\" -I \"" + nrd.wstring() + L"\"";
  auto compile = [&](const fs::path& in, const wchar_t* profile, const wchar_t* entry, const wchar_t* name) {
    fs::path out = root / (std::wstring(name) + L".dxil");
    return RunDxc(dxc, L"-T " + std::wstring(profile) + L" -E " + entry + L" -O3 -WX" + inc + L" -Fo \"" + out.wstring() + L"\" \"" + in.wstring() + L"\"", root / (std::wstring(name) + L".log"));
  };
  if (!compile(root / "probe.hlsl", L"cs_6_0", L"Probe", L"probe") ||
      !compile(root / "fill.hlsl", L"ps_6_0", L"Fill", L"fill") ||
      !compile(gpu / "hlsl/fullscreen_vs.hlsl", L"vs_6_0", L"main", L"vs")) return fail("shader compilation");
  ComPtr<IDXGIFactory4> factory; ComPtr<IDXGIAdapter> warp; Rig r;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
      FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&r.device)))) return fail("WARP device");
  D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS quality{}; quality.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; quality.SampleCount = 4;
  if (FAILED(r.device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &quality, sizeof(quality))) || !quality.NumQualityLevels) return fail("4x MSAA unsupported");
  D3D12_COMMAND_QUEUE_DESC qd{};
  if (FAILED(r.device->CreateCommandQueue(&qd, IID_PPV_ARGS(&r.queue))) ||
      FAILED(r.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&r.allocator))) ||
      FAILED(r.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, r.allocator.Get(), nullptr, IID_PPV_ARGS(&r.list))) ||
      FAILED(r.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&r.fence)))) return fail("command objects");
  r.list->Close();
  D3D12_ROOT_SIGNATURE_DESC empty{}; ComPtr<ID3DBlob> blob, err; ComPtr<ID3D12RootSignature> fill_root;
  if (FAILED(D3D12SerializeRootSignature(&empty,D3D_ROOT_SIGNATURE_VERSION_1_0,&blob,&err)) ||
      FAILED(r.device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&fill_root)))) return fail("fill root signature");
  auto vs=ReadFile(root / "vs.dxil"), ps=ReadFile(root / "fill.dxil"), cs=ReadFile(root / "probe.dxil");
  D3D12_GRAPHICS_PIPELINE_STATE_DESC gp{}; gp.pRootSignature=fill_root.Get(); gp.VS={vs.data(),vs.size()};gp.PS={ps.data(),ps.size()};
  gp.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;gp.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;gp.RasterizerState.DepthClipEnable=TRUE;
  gp.BlendState.RenderTarget[0].RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;gp.SampleMask=UINT_MAX;
  gp.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;gp.NumRenderTargets=1;gp.RTVFormats[0]=DXGI_FORMAT_R16G16B16A16_FLOAT;gp.SampleDesc.Count=4;
  ComPtr<ID3D12PipelineState> fill_pso; if (FAILED(r.device->CreateGraphicsPipelineState(&gp,IID_PPV_ARGS(&fill_pso)))) return fail("fill pipeline");
  D3D12_DESCRIPTOR_RANGE ranges[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,UINT_MAX,0,2,0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,1,5,1,0}};
  D3D12_ROOT_PARAMETER params[3]{};
  for (int i=0;i<2;++i) { params[i].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;params[i].DescriptorTable={1,&ranges[i]};params[i].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL; }
  params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;params[2].Constants={0,3,32};params[2].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
  D3D12_ROOT_SIGNATURE_DESC desc{};desc.NumParameters=3;desc.pParameters=params;
  blob.Reset();err.Reset();ComPtr<ID3D12RootSignature> compute_root;
  if (FAILED(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1_0,&blob,&err)) ||
      FAILED(r.device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&compute_root)))) return fail("compute root signature");
  D3D12_COMPUTE_PIPELINE_STATE_DESC cp{};cp.pRootSignature=compute_root.Get();cp.CS={cs.data(),cs.size()};
  ComPtr<ID3D12PipelineState> compute_pso;if (FAILED(r.device->CreateComputePipelineState(&cp,IID_PPV_ARGS(&compute_pso)))) return fail("compute pipeline");
  D3D12_DESCRIPTOR_HEAP_DESC hd{};hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;hd.NumDescriptors=2;hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if (FAILED(r.device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&r.srv_heap)))) return fail("SRV heap");
  hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV;hd.NumDescriptors=1;hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
  if (FAILED(r.device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&r.rtv_heap)))) return fail("RTV heap");
  auto def=Heap(D3D12_HEAP_TYPE_DEFAULT),rb=Heap(D3D12_HEAP_TYPE_READBACK);
  auto msdesc=Tex2D(1,1,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);msdesc.SampleDesc.Count=4;
  auto outdesc=Tex2D(1,1,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  ComPtr<ID3D12Resource> ms,out,readback;
  if (FAILED(r.device->CreateCommittedResource(&def,D3D12_HEAP_FLAG_NONE,&msdesc,D3D12_RESOURCE_STATE_RENDER_TARGET,nullptr,IID_PPV_ARGS(&ms))) ||
      FAILED(r.device->CreateCommittedResource(&def,D3D12_HEAP_FLAG_NONE,&outdesc,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,IID_PPV_ARGS(&out)))) return fail("textures");
  D3D12_RESOURCE_DESC buf{};buf.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;buf.Width=256;buf.Height=1;buf.DepthOrArraySize=1;buf.MipLevels=1;buf.SampleDesc.Count=1;buf.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  if (FAILED(r.device->CreateCommittedResource(&rb,D3D12_HEAP_FLAG_NONE,&buf,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&readback)))) return fail("readback");
  D3D12_RENDER_TARGET_VIEW_DESC rtv{};rtv.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;rtv.ViewDimension=D3D12_RTV_DIMENSION_TEXTURE2DMS;
  auto rtv_handle=r.rtv_heap->GetCPUDescriptorHandleForHeapStart();r.device->CreateRenderTargetView(ms.Get(),&rtv,rtv_handle);
  D3D12_SHADER_RESOURCE_VIEW_DESC srv{};srv.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;srv.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2DMS;srv.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  auto cpu=r.srv_heap->GetCPUDescriptorHandleForHeapStart();r.device->CreateShaderResourceView(ms.Get(),&srv,cpu);
  const UINT inc_size=r.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  cpu.ptr+=inc_size;D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};uav.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;uav.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
  r.device->CreateUnorderedAccessView(out.Get(),nullptr,&uav,cpu);
  r.allocator->Reset();r.list->Reset(r.allocator.Get(),fill_pso.Get());r.list->SetGraphicsRootSignature(fill_root.Get());
  r.list->OMSetRenderTargets(1,&rtv_handle,FALSE,nullptr);D3D12_VIEWPORT vp{0,0,1,1,0,1};D3D12_RECT sc{0,0,1,1};
  r.list->RSSetViewports(1,&vp);r.list->RSSetScissorRects(1,&sc);r.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);r.list->DrawInstanced(3,1,0,0);
  auto barrier=Transition(ms.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);r.list->ResourceBarrier(1,&barrier);
  r.list->Close();ID3D12CommandList* lists[]={r.list.Get()};r.queue->ExecuteCommandLists(1,lists);if(!WaitIdle(r)) return fail("fill wait");
  for (unsigned sample : {0u,3u}) {
    r.allocator->Reset();r.list->Reset(r.allocator.Get(),compute_pso.Get());ID3D12DescriptorHeap* heaps[]={r.srv_heap.Get()};r.list->SetDescriptorHeaps(1,heaps);
    r.list->SetComputeRootSignature(compute_root.Get());auto gpu_handle=r.srv_heap->GetGPUDescriptorHandleForHeapStart();r.list->SetComputeRootDescriptorTable(0,gpu_handle);gpu_handle.ptr+=inc_size;r.list->SetComputeRootDescriptorTable(1,gpu_handle);
    uint32_t push[32]{};push[11]=sample;r.list->SetComputeRoot32BitConstants(2,32,push,0);r.list->Dispatch(1,1,1);
    barrier=Transition(out.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE);r.list->ResourceBarrier(1,&barrier);
    D3D12_TEXTURE_COPY_LOCATION from{},to{};from.pResource=out.Get();from.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;to.pResource=readback.Get();to.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;to.PlacedFootprint.Footprint={DXGI_FORMAT_R16G16B16A16_FLOAT,1,1,1,256};
    r.list->CopyTextureRegion(&to,0,0,0,&from,nullptr);barrier=Transition(out.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);r.list->ResourceBarrier(1,&barrier);
    r.list->Close();r.queue->ExecuteCommandLists(1,lists);if(!WaitIdle(r))return fail("compute wait");
    void* mapped=nullptr;D3D12_RANGE range{0,8};if(FAILED(readback->Map(0,&range,&mapped)))return fail("map readback");
    const float value=HalfToFloat(*static_cast<uint16_t*>(mapped));readback->Unmap(0,nullptr);
    std::printf("sample %u = %.1f (expected %u)\n",sample,value,sample+1);if(value!=float(sample+1))return fail("wrong sample read");
  }
  std::puts("PASS actual NRD bounce Surface reads requested MSAA sample on WARP");return true;
}
int main(int argc, char** argv) {
  if (argc != 4) {
    std::puts("SKIPPED: give the src/gpu folder, dxc.exe and the player-local NRD shader include folder");
    return 0;
  }
  const fs::path gpu = argv[1], dxc = argv[2], nrd = argv[3];
  if (!fs::exists(gpu / "hlsl/nrd_bounce_cs.hlsl") || !fs::exists(dxc) || !fs::exists(nrd / "NRD.hlsli")) {
    std::puts("FAIL: the supplied shader, compiler or NRD headers are missing");
    return 1;
  }
  return RunMsaa(gpu, dxc, nrd) ? 0 : 1;
}
