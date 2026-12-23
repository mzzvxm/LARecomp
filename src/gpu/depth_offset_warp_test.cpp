// The game's large depth offset (depth_offset_rules.h) on the D3D12 software adapter (WARP), over a D32 float depth target and
// reverse Z, as the renderer draws the cockpit. A front surface is drawn, then a surface a little behind it whose largest depth is
// past a power of two where the front one's is not:
//   * given to the host as a constant depth bias (the offset's integer, as pipelines.cpp makes it), the back surface comes out in
//     front: the fault, which must still reproduce or this program checks nothing;
//   * given as the shift of the viewport's near depth (the rule), the front surface stays in front at every depth tried, on both
//     sides of 1/8 and 1/4;
//   * the shift moves no clipping: a surface just short of the near plane is still drawn and one just past it still is not;
//   * the depth the front surface gets at the reference depth is the guest offset / 8 above its own, what the host bias gave it.
// And the rule's own cases (which offsets are large).
//
// Needs no renderer and no game files. Without the WARP adapter it says SKIPPED and exits 0. Exit 0 = passed.
// Build the CMake target larecomp_depth_offset_warp_test.

#include "depth_offset_rules.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
namespace rules = mcla::gpu::depth_offset;

namespace {

int failures = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    ++failures;
    std::printf("FAILED: %s\n", what);
  }
}

constexpr uint32_t kSize = 8;

// A triangle over the whole target, its depth running from z0 at the left edge to z1 at the right one.
const char* const kShader = R"(
cbuffer C : register(b0) { float z0; float z1; float id; };
float4 vs(uint v : SV_VertexID) : SV_Position {
  float2 p = v == 0 ? float2(-1, 3) : v == 1 ? float2(-1, -1) : float2(3, -1);
  float z = z0 + (z1 - z0) * (p.x + 1) * 0.5;
  return float4(p, z, 1);
}
float4 ps() : SV_Target { return float4(id, 0, 0, 1); }
)";

struct Gpu {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12DescriptorHeap> rtv, dsv;
  ComPtr<ID3D12Resource> color, depth, readback;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  ComPtr<ID3DBlob> vs, ps;
  uint64_t fence_value = 0;

  bool Create() {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
        FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
      return false;
    }
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue));
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
    list->Close();
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants.Num32BitValues = 3;
    D3D12_ROOT_SIGNATURE_DESC root_desc{1, &parameter};
    ComPtr<ID3DBlob> blob, error;
    D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
    device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
    if (FAILED(D3DCompile(kShader, std::strlen(kShader), nullptr, nullptr, nullptr, "vs", "vs_5_1", 0, 0, &vs, &error)) ||
        FAILED(D3DCompile(kShader, std::strlen(kShader), nullptr, nullptr, nullptr, "ps", "ps_5_1", 0, 0, &ps, &error))) {
      Check(false, "the test's shaders compile");
      return false;
    }
    D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&rtv));
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&dsv));
    D3D12_HEAP_PROPERTIES local{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC texture{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, kSize, kSize, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}};
    texture.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    device->CreateCommittedResource(&local, D3D12_HEAP_FLAG_NONE, &texture, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&color));
    device->CreateRenderTargetView(color.Get(), nullptr, rtv->GetCPUDescriptorHandleForHeapStart());
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&texture, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
    D3D12_HEAP_PROPERTIES back{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC buffer{D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    device->CreateCommittedResource(&back, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback));
    texture.Format = DXGI_FORMAT_D32_FLOAT;
    texture.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    device->CreateCommittedResource(&local, D3D12_HEAP_FLAG_NONE, &texture, D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&depth));
    device->CreateDepthStencilView(depth.Get(), nullptr, dsv->GetCPUDescriptorHandleForHeapStart());
    return true;
  }

  ComPtr<ID3D12PipelineState> Pipeline(int32_t bias) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root.Get();
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = 0xF;
    desc.SampleMask = ~0u;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.RasterizerState.DepthBias = bias;
    desc.DepthStencilState.DepthEnable = TRUE;
    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    desc.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> pipeline;
    Check(SUCCEEDED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline))), "the test's pipeline");
    return pipeline;
  }

  struct Surface {
    float z0, z1, id;
  };

  // Draws the surfaces in order and returns the red byte of one row (left to right).
  bool Draw(ID3D12PipelineState* pipeline, float min_depth, const Surface* surfaces, int count, uint8_t (&row)[kSize]) {
    allocator->Reset();
    list->Reset(allocator.Get(), pipeline);
    const D3D12_CPU_DESCRIPTOR_HANDLE target = rtv->GetCPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE depth_view = dsv->GetCPUDescriptorHandleForHeapStart();
    const float black[4] = {};
    list->ClearRenderTargetView(target, black, 0, nullptr);
    list->ClearDepthStencilView(depth_view, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
    list->OMSetRenderTargets(1, &target, FALSE, &depth_view);
    const D3D12_VIEWPORT viewport{0, 0, float(kSize), float(kSize), min_depth, 1.0f};
    const D3D12_RECT scissor{0, 0, LONG(kSize), LONG(kSize)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->SetGraphicsRootSignature(root.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (int i = 0; i < count; ++i) {
      list->SetGraphicsRoot32BitConstants(0, 3, &surfaces[i], 0);
      list->DrawInstanced(3, 1, 0, 0);
    }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {color.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION to{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    to.PlacedFootprint = footprint;
    D3D12_TEXTURE_COPY_LOCATION from{color.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    barrier.Transition = {color.Get(), 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET};
    list->ResourceBarrier(1, &barrier);
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence.Get(), ++fence_value);
    const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    fence->SetEventOnCompletion(fence_value, event);
    WaitForSingleObject(event, 30000);
    CloseHandle(event);
    uint8_t* mapped = nullptr;
    if (FAILED(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return false;
    for (uint32_t x = 0; x < kSize; ++x) row[x] = mapped[footprint.Footprint.RowPitch * (kSize / 2) + x * 4];
    readback->Unmap(0, nullptr);
    return true;
  }
};

bool All(const uint8_t (&row)[kSize], uint8_t value) {
  for (uint8_t v : row) {
    if (v != value) return false;
  }
  return true;
}

void Rules() {
  constexpr float kCockpit = 0.275000006f;
  Check(rules::IsLarge(true, kCockpit), "the cockpit's offset is large");
  Check(!rules::IsLarge(false, kCockpit), "nothing on a unorm24 buffer is");
  Check(!rules::IsLarge(true, 9.99999997e-07f) && !rules::IsLarge(true, -9.99999975e-06f) && !rules::IsLarge(true, 0.0f),
        "the decals' and the road markings' offsets are not");
  Check(!rules::IsLarge(true, -kCockpit), "a large negative offset is left to the host");
  // What pipelines.cpp's IntegerPolygonOffset makes of the threshold on a float24 buffer.
  Check(rules::kLargeConstant == (int32_t(std::ceil(rules::kLargeOffset * float(1u << 21))) << 3), "the two thresholds are one");
  const float k = rules::RangeShift(kCockpit);
  const float moved = rules::ShiftedMinDepth(0.0f, 1.0f, k);
  const float at_reference = moved + (1.0f - moved) * rules::kReferenceDepth;
  Check(std::fabs(at_reference - (rules::kReferenceDepth + kCockpit / 8.0f)) < 1e-6f, "offset / 8 at the reference depth");
  Check(rules::ShiftedMinDepth(0.0f, 0.0f, k) == 0.0f, "an empty range stays empty");
}

}  // namespace

int main() {
  Rules();
  Gpu gpu;
  if (!gpu.Create()) {
    std::printf("SKIPPED the adapter part: no D3D12 WARP adapter\n");
    return failures ? 1 : 0;
  }
  constexpr float kCockpit = 0.275000006f;
  const int32_t host_bias = int32_t(std::ceil(kCockpit * float(1u << 21))) << 3;
  Check(host_bias == 4613736, "the host integer the game's draws were given");
  const auto biased = gpu.Pipeline(host_bias);
  const auto plain = gpu.Pipeline(0);
  const float shifted = rules::ShiftedMinDepth(0.0f, 1.0f, rules::RangeShift(kCockpit));
  uint8_t row[kSize];
  // The front surface (red 255) just short of a power of two, the back one (red 0x80) 0.0004 behind it, rising past it.
  int reproduced = 0;
  for (const float boundary : {0.125f, 0.25f, 0.0625f}) {
    const Gpu::Surface pair[2] = {{boundary - 0.0008f, boundary - 0.0001f, 1.0f}, {boundary - 0.0012f, boundary + 0.0004f, 128.0f / 255.0f}};
    Check(gpu.Draw(biased.Get(), 0.0f, pair, 2, row), "drawn");
    reproduced += All(row, 128) ? 1 : 0;
    Check(gpu.Draw(plain.Get(), shifted, pair, 2, row), "drawn");
    // (the back surface crosses the front one near the right edge only where it is truly nearer; here it never is on the left half)
    Check(row[0] == 255 && row[1] == 255 && row[2] == 255 && row[3] == 255, "range shift: the front surface stays in front");
  }
  Check(reproduced == 3, "the host bias still puts the back surface in front (the fault this rule is for)");
  // Parallel surfaces across a sweep of depths: the back one never shows.
  int wrong = 0;
  for (float d = 0.03f; d < 0.6f; d += 0.0041f) {
    const Gpu::Surface pair[2] = {{d, d, 1.0f}, {d - 0.0005f, d - 0.0005f, 128.0f / 255.0f}};
    gpu.Draw(plain.Get(), shifted, pair, 2, row);
    wrong += All(row, 255) ? 0 : 1;
  }
  Check(wrong == 0, "range shift: no depth at which a surface behind shows");
  // Clipping is unchanged: depth 1 is the near plane of reverse Z.
  const Gpu::Surface inside{0.999f, 0.999f, 1.0f};
  const Gpu::Surface outside{1.001f, 1.001f, 1.0f};
  gpu.Draw(plain.Get(), shifted, &inside, 1, row);
  Check(All(row, 255), "a surface short of the near plane is drawn");
  gpu.Draw(plain.Get(), shifted, &outside, 1, row);
  Check(All(row, 0), "a surface past it is not");
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}
