// The dented vertex shader of the car's sun shadow map (hlsl/car_shadow_map_damage_vs.hlsl) on the D3D12 software adapter: a
// planted damage texture, the push block made by the production rules, and the moved positions read back by stream output.
// Also what ReadDamage takes and refuses.
//
//   larecomp_car_shadow_map_damage_warp_test <src/gpu>     exit 0 = passed
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iostream>
#include <iterator>
#include <limits>

#include "car_shadow_map_rules.h"
#include "warp_shader_harness.h"

using namespace warp_test;
namespace rules = mcla::gpu::car_shadow_map;

namespace {

int failures = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    ++failures;
    std::cout << "FAILED: " << what << "\n";
  }
}

std::vector<uint8_t> VertexShader(const fs::path& gpu) {
  Scratch scratch;
  const auto binary = scratch.path / "vs.dxil";
  const fs::path dxc = LARECOMP_TEST_DXC;
  std::wstring text = L"\"" + dxc.wstring() + L"\" -T vs_6_0 -E main -HV 2021 -Fo \"" + binary.wstring() + L"\" \"" +
                      (gpu / "hlsl/car_shadow_map_damage_vs.hlsl").wstring() + L"\"";
  std::vector<wchar_t> command(text.begin(), text.end());
  command.push_back(0);
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  Require(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process),
          "cannot start DXC");
  const DWORD wait = WaitForSingleObject(process.hProcess, 120000);
  if (wait != WAIT_OBJECT_0) {
    TerminateProcess(process.hProcess, 1);
    WaitForSingleObject(process.hProcess, INFINITE);
  }
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  Require(wait == WAIT_OBJECT_0 && code == 0, "vertex shader compilation failed");
  std::ifstream f(binary, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), {});
  Require(!bytes.empty(), "empty vertex shader");
  return bytes;
}

// A vertex constant file as the guest holds it: big-endian floats.
struct Bank {
  uint8_t bytes[256 * 16] = {};
  void Set(uint32_t reg, float x, float y, float z, float w) {
    const float v[4] = {x, y, z, w};
    for (int c = 0; c < 4; ++c) {
      const uint32_t u = std::bit_cast<uint32_t>(v[c]);
      uint8_t* b = bytes + reg * 16 + c * 4;
      b[0] = uint8_t(u >> 24);
      b[1] = uint8_t(u >> 16);
      b[2] = uint8_t(u >> 8);
      b[3] = uint8_t(u);
    }
  }
};

constexpr uint64_t kPaint = 0x23FB35FC659D4A67ull;   // centre at c205
constexpr uint64_t kGlass = 0x3B4E4762B73D5239ull;   // centre at c208
constexpr uint64_t kPlate = 0xC4476703882CE051ull;   // half the depth
constexpr uint32_t kTexture = 7, kSampler = 1;
// The planted texture, 2 x 2: (u, v) quadrants with their own two channels.
constexpr float kTexels[4][2] = {{0.9f, 0.5f}, {0.3f, 0.7f}, {0.6f, 0.2f}, {0.8f, 0.8f}};

struct P {
  float x, y, z;
};

// The game's move, written out again: the reference the shader is held to.
P Expected(P p, const float rest[4][3], const float centre[3], float depth) {
  float r[3];
  for (int c = 0; c < 3; ++c) r[c] = p.x * rest[0][c] + p.y * rest[1][c] + p.z * rest[2][c] + rest[3][c];
  const float length = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
  const float u = r[0] / length * 0.5f + 0.5f, v = r[2] / length * 0.5f + 0.5f;
  const float* t = kTexels[(v >= 0.5f ? 2 : 0) + (u >= 0.5f ? 1 : 0)];
  const float in[3] = {centre[0] - r[0], centre[1] - r[1], centre[2] - r[2]};
  const float n = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
  const float s = t[0] * t[1] * depth / n;
  return {p.x + in[0] * s, p.y + in[1] * s, p.z + in[2] * s};
}

}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: <src/gpu>");
  const fs::path gpu = argv[1];
  // A rest pose that turns and moves, so a wrong row or column shows.
  const float rest[4][3] = {{0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {0.1f, -0.2f, 0.05f}};
  const float centre[3] = {0.05f, 0.3f, -0.1f};
  Bank bank;
  for (uint32_t row = 0; row < 4; ++row) bank.Set(188 + row, rest[row][0], rest[row][1], rest[row][2], 0.0f);
  bank.Set(205, centre[0], centre[1], centre[2], 0.4f);
  bank.Set(208, centre[0], centre[1], centre[2], 0.25f);

  const uint32_t null = 0;
  const rules::Damage paint = rules::ReadDamage(kPaint, 1, bank.bytes, kTexture, kSampler, null);
  const rules::Damage glass = rules::ReadDamage(kGlass, 1, bank.bytes, kTexture, kSampler, null);
  const rules::Damage plate = rules::ReadDamage(kPlate, 1, bank.bytes, kTexture, kSampler, null);
  Check(paint.valid && glass.valid && plate.valid, "a listed shader with the bool and a texture is dented");
  Check(paint.centre[3] == 0.4f && glass.centre[3] == 0.25f && plate.centre[3] == 0.125f, "each shader's register and share");
  Check(paint.slots == (kTexture | (kSampler << 16)), "the two slots");
  Check(!rules::ReadDamage(kPaint, 0, bank.bytes, kTexture, kSampler, null).valid, "the bool off: not dented");
  Check(!rules::ReadDamage(kPaint, 2, bank.bytes, kTexture, kSampler, null).valid, "another bool: not dented");
  Check(!rules::ReadDamage(0x1234, 1, bank.bytes, kTexture, kSampler, null).valid, "an unlisted shader: not dented");
  Check(!rules::ReadDamage(kPaint, 1, bank.bytes, null, kSampler, null).valid, "no texture: not dented");
  Check(!rules::ReadDamage(kPaint, 1, bank.bytes, kTexture | 0x80000000u, kSampler, null).valid, "a gamma read: not dented");
  Bank bad = bank;
  bad.Set(189, std::numeric_limits<float>::quiet_NaN(), 0, 0, 0);
  Check(!rules::ReadDamage(kPaint, 1, bad.bytes, kTexture, kSampler, null).valid, "a number that is not finite: not dented");
  Check(rules::VariantStride(rules::VariantKey(rules::PositionKind::kFloat3, 3, 28) | rules::kDamagedVariant) == 28,
        "the dented variant keeps its stride");

  // A repaired part's key differs from the dented one that was drawn, so the kept map is not used for it.
  rules::PartKey dented_key;
  dented_key.mesh = 1;
  dented_key.variant = rules::VariantKey(rules::PositionKind::kFloat3, 3, 28) | rules::kDamagedVariant;
  rules::PartKey repaired_key = dented_key;
  repaired_key.variant &= ~rules::kDamagedVariant;
  rules::Fit fit;
  fit.half_extent = 3.0;
  fit.depth_m = 10.0;
  fit.texel_m = 0.003;
  const double extent[3] = {1.0, 1.0, 1.0};
  Check(rules::SamePart(dented_key, dented_key, extent, fit), "the same key is the same part");
  Check(!rules::SamePart(dented_key, repaired_key, extent, fit), "dented and repaired are not the same part");

  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> adapter;
  ComPtr<ID3D12Device> device;
  Require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
              SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))),
          "WARP unavailable");
  const auto vs = VertexShader(gpu);

  D3D12_DESCRIPTOR_RANGE ranges[2]{};
  ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 0, 0};
  ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, UINT_MAX, 0, 1, 0};
  D3D12_ROOT_PARAMETER params[3]{};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[0].DescriptorTable = {1, &ranges[0]};
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[1].DescriptorTable = {1, &ranges[1]};
  params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[2].Constants = {0, 2, sizeof(rules::DamagedPush) / 4};
  D3D12_ROOT_SIGNATURE_DESC root_desc{};
  root_desc.NumParameters = 3;
  root_desc.pParameters = params;
  root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT;
  ComPtr<ID3DBlob> blob, errors;
  ComPtr<ID3D12RootSignature> root;
  Require(SUCCEEDED(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) &&
              SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root))),
          "root signature");
  const D3D12_INPUT_ELEMENT_DESC input{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                                       D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
  const D3D12_SO_DECLARATION_ENTRY entry{0, "SV_Position", 0, 0, 4, 0};
  const UINT so_stride = 16;
  D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc{};
  pso_desc.pRootSignature = root.Get();
  pso_desc.VS = {vs.data(), vs.size()};
  pso_desc.InputLayout = {&input, 1};
  pso_desc.StreamOutput = {&entry, 1, &so_stride, 1, D3D12_SO_NO_RASTERIZED_STREAM};
  pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  pso_desc.SampleMask = UINT_MAX;
  pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
  pso_desc.SampleDesc.Count = 1;
  ComPtr<ID3D12PipelineState> pso;
  Require(SUCCEEDED(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pso))), "pipeline");

  // The planted texture at slot kTexture, a point sampler at slot kSampler.
  D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
  heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  heap_desc.NumDescriptors = 16;
  heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  ComPtr<ID3D12DescriptorHeap> srv, samplers;
  Require(SUCCEEDED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&srv))), "SRV heap");
  heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
  heap_desc.NumDescriptors = 2;
  Require(SUCCEEDED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&samplers))), "sampler heap");
  D3D12_SAMPLER_DESC sampler{};
  sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
  sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  sampler.MaxLOD = D3D12_FLOAT32_MAX;
  auto sampler_handle = samplers->GetCPUDescriptorHandleForHeapStart();
  device->CreateSampler(&sampler, sampler_handle);
  sampler_handle.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
  device->CreateSampler(&sampler, sampler_handle);

  const auto default_heap = Heap(D3D12_HEAP_TYPE_DEFAULT), upload_heap = Heap(D3D12_HEAP_TYPE_UPLOAD),
             read_heap = Heap(D3D12_HEAP_TYPE_READBACK);
  D3D12_RESOURCE_DESC texture_desc{};
  texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  texture_desc.Width = texture_desc.Height = 2;
  texture_desc.DepthOrArraySize = texture_desc.MipLevels = 1;
  texture_desc.Format = DXGI_FORMAT_R32G32_FLOAT;
  texture_desc.SampleDesc.Count = 1;
  ComPtr<ID3D12Resource> texture, texture_upload, vertices, stream, counter, read;
  Require(SUCCEEDED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture))),
          "texture");
  auto buffer = Buffer(512, D3D12_RESOURCE_FLAG_NONE);
  Require(SUCCEEDED(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                    nullptr, IID_PPV_ARGS(&texture_upload))),
          "texture upload");
  const D3D12_RANGE none{0, 0};
  uint8_t* mapped = nullptr;
  Require(SUCCEEDED(texture_upload->Map(0, &none, reinterpret_cast<void**>(&mapped))), "map");
  std::memcpy(mapped, kTexels[0], 16);
  std::memcpy(mapped + 256, kTexels[2], 16);
  texture_upload->Unmap(0, nullptr);
  auto srv_handle = srv->GetCPUDescriptorHandleForHeapStart();
  srv_handle.ptr += kTexture * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  device->CreateShaderResourceView(texture.Get(), nullptr, srv_handle);

  // One point in each quadrant of the rest pose's (x, z).
  const std::array<P, 4> points = {{{0.9f, 0.4f, 1.2f}, {-1.1f, 0.1f, 0.8f}, {0.7f, -0.3f, -1.4f}, {-0.8f, 0.5f, -0.9f}}};
  buffer = Buffer(sizeof(points), D3D12_RESOURCE_FLAG_NONE);
  Require(SUCCEEDED(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                    nullptr, IID_PPV_ARGS(&vertices))),
          "vertices");
  Require(SUCCEEDED(vertices->Map(0, &none, reinterpret_cast<void**>(&mapped))), "map");
  std::memcpy(mapped, points.data(), sizeof(points));
  vertices->Unmap(0, nullptr);
  buffer = Buffer(1024, D3D12_RESOURCE_FLAG_NONE);
  Require(SUCCEEDED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_STREAM_OUT,
                                                    nullptr, IID_PPV_ARGS(&stream))) &&
              SUCCEEDED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                        D3D12_RESOURCE_STATE_STREAM_OUT, nullptr, IID_PPV_ARGS(&counter))) &&
              SUCCEEDED(device->CreateCommittedResource(&read_heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                                        nullptr, IID_PPV_ARGS(&read))),
          "output buffers");

  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  const D3D12_COMMAND_QUEUE_DESC queue_desc{};
  Require(SUCCEEDED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))) &&
              SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
              SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pso.Get(),
                                                  IID_PPV_ARGS(&list))) &&
              SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))),
          "command setup");
  D3D12_TEXTURE_COPY_LOCATION source{}, target{};
  source.pResource = texture_upload.Get();
  source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  source.PlacedFootprint.Footprint = {DXGI_FORMAT_R32G32_FLOAT, 2, 2, 1, 256};
  target.pResource = texture.Get();
  target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
  auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &b);
  };
  transition(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  ID3D12DescriptorHeap* heaps[] = {srv.Get(), samplers.Get()};
  list->SetDescriptorHeaps(2, heaps);
  list->SetGraphicsRootSignature(root.Get());
  list->SetGraphicsRootDescriptorTable(0, srv->GetGPUDescriptorHandleForHeapStart());
  list->SetGraphicsRootDescriptorTable(1, samplers->GetGPUDescriptorHandleForHeapStart());
  // The identity as the clip matrix (row vectors), so the output is the moved position.
  const float clip[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  const rules::Damage cases[3] = {paint, glass, plate};
  const D3D12_VERTEX_BUFFER_VIEW view{vertices->GetGPUVirtualAddress(), sizeof(points), sizeof(P)};
  list->IASetVertexBuffers(0, 1, &view);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
  const D3D12_STREAM_OUTPUT_BUFFER_VIEW so{stream->GetGPUVirtualAddress(), 1024, counter->GetGPUVirtualAddress()};
  list->SOSetTargets(0, 1, &so);
  for (const rules::Damage& d : cases) {
    const rules::DamagedPush push = rules::MakeDamagedPush(clip, d);
    list->SetGraphicsRoot32BitConstants(2, sizeof(push) / 4, &push, 0);
    list->DrawInstanced(UINT(points.size()), 1, 0, 0);
  }
  transition(stream.Get(), D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
  list->CopyResource(read.Get(), stream.Get());
  Require(SUCCEEDED(list->Close()), "close");
  ID3D12CommandList* lists[] = {list.Get()};
  queue->ExecuteCommandLists(1, lists);
  Require(SUCCEEDED(queue->Signal(fence.Get(), 1)), "signal");
  HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Require(done && SUCCEEDED(fence->SetEventOnCompletion(1, done)) && WaitForSingleObject(done, 30000) == WAIT_OBJECT_0, "GPU");
  CloseHandle(done);
  float* out = nullptr;
  const D3D12_RANGE all{0, 1024};
  Require(SUCCEEDED(read->Map(0, &all, reinterpret_cast<void**>(&out))), "readback");
  float largest = 0.0f;
  for (int c = 0; c < 3; ++c) {
    for (size_t i = 0; i < points.size(); ++i) {
      const float* got = out + (c * 4 + i) * 4;
      const P want = Expected(points[i], rest, centre, cases[c].centre[3]);
      const float error = std::max({std::fabs(got[0] - want.x), std::fabs(got[1] - want.y), std::fabs(got[2] - want.z)});
      largest = std::max(largest, error);
      Check(error < 1e-4f && got[3] == 1.0f, "a vertex moves by the game's formula");
      const float moved = std::fabs(want.x - points[i].x) + std::fabs(want.y - points[i].y) + std::fabs(want.z - points[i].z);
      Check(moved > 0.01f, "the planted texture moves every point (the check can fail)");
    }
  }
  read->Unmap(0, nullptr);
  std::cout << "largest error " << largest << "\n" << (failures ? "FAILED " : "passed ") << failures << "\n";
  return failures ? 1 : 0;
} catch (const std::exception& e) {
  std::cout << "error: " << e.what() << "\n";
  return 1;
}
