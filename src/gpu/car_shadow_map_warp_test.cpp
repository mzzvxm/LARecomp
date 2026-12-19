#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <iterator>

#include "car_shadow_map_rules.h"
#include "contact_trace.h"
#include "warp_shader_harness.h"
using namespace warp_test;
// PCSS search/filter reach on an 8 m map, plus one texel for gather and half for normal offset.
static_assert(mcla::gpu::contact_trace::kCarMapSoftRadiusMetres == .03f && mcla::gpu::contact_trace::kCarMapFilterMaxRadii == 2.f && mcla::gpu::contact_trace::kCarMapNormalOffsetTexels == .5f);
constexpr uint32_t kMapSize = 2048;
constexpr float kMapTexelMetres = 8.0f / float(kMapSize);
constexpr float kFootprint = 2.f * .03f / kMapTexelMetres + 1.5f;
constexpr float kLitTolerance = .02f;  // Curved-grazing baseline max is 0.011343; 0.008657 headroom for D32 interpolation.
constexpr float kSunFacingLow = .03f;   // ao_contact_ps.hlsl
struct MaskStats {
  double sum = 0.0;
  uint32_t samples = 0;
  uint32_t lit_acne = 0;
  float max_lit_shadow_outside = 0.0f;
};

// Compile the production depth-only vertex shader; the shared helper compiles compute shaders.
std::vector<uint8_t> MapVertexShader(const fs::path& gpu) {
  Scratch scratch;
  const auto binary = scratch.path / "map.dxil";
  const fs::path dxc = LARECOMP_TEST_DXC;
  std::wstring cmd =
      L"\"" + dxc.wstring() + L"\" -T vs_6_0 -E main -HV 2021 -Fo \"" + binary.wstring() + L"\" \"" + (gpu / "hlsl/car_shadow_map_vs.hlsl").wstring() + L"\"";
  std::vector<wchar_t> command(cmd.begin(), cmd.end());
  command.push_back(0);
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  Require(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process), "cannot start DXC");
  DWORD wait = WaitForSingleObject(process.hProcess, 120000);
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
D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  return b;
}
struct V {
  float x, y, z;
};
struct Box {
  V lo, hi;
};
float Dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V Normalize(V a) {
  const float length = std::sqrt(Dot(a, a));
  return {a.x / length, a.y / length, a.z / length};
}
V RotateEdgeOn(V p) { return {p.x, -.432f * p.y - .902f * p.z, .902f * p.y - .432f * p.z}; }
V ReceiverPoint(int x, int z, bool edge_on, bool slope_receiver, bool curved_receiver, float curvature) {
  const float px = (float(x) + .5f) / 128.f - 1.0f, pz = (float(z) + .5f) / 128.f - 1.0f;
  float y = slope_receiver ? curvature * pz : 0.0f;
  if (curved_receiver) {
    constexpr float step = 1.5f / 8.0f;
    const float cell = std::clamp(std::floor((px + .75f) / step), 0.0f, 7.0f);
    const float c0 = -.75f + cell * step, c1 = c0 + step;
    y = curvature * c0 * c0 + (curvature * c1 * c1 - curvature * c0 * c0) * (px - c0) / step;
  }
  const V p{px, y, pz};
  return edge_on ? RotateEdgeOn(p) : p;
}
V ReceiverNormal(float x, bool edge_on, bool slope_receiver, bool curved_receiver, float curvature) {
  const V n = slope_receiver ? Normalize({0.0f, 1.0f, -curvature})
              : curved_receiver ? Normalize({-2.0f * curvature * x, 1.0f, 0.0f})
                                : V{0.0f, 1.0f, 0.0f};
  return edge_on ? RotateEdgeOn(n) : n;
}
std::array<float, 2> MapTexel(V p, float map_size) {
  return {(0.125f * p.x + .5f) * map_size, (-.0625f * p.y + .108253175f * p.z + .5f) * map_size};
}
void Triangle(std::vector<V>& v, V a, V b, V c) {
  v.push_back(a);
  v.push_back(b);
  v.push_back(c);
}
void Quad(std::vector<V>& v, V a, V b, V c, V d) {
  Triangle(v, a, b, c);
  Triangle(v, a, c, d);
}
void AddBox(std::vector<V>& v, Box b) {
  auto [x, y, z] = b.lo;
  auto [X, Y, Z] = b.hi;
  Quad(v, {x, y, z}, {X, y, z}, {X, y, Z}, {x, y, Z});
  Quad(v, {x, Y, z}, {x, Y, Z}, {X, Y, Z}, {X, Y, z});
  Quad(v, {x, y, z}, {x, Y, z}, {X, Y, z}, {X, y, z});
  Quad(v, {x, y, Z}, {X, y, Z}, {X, Y, Z}, {x, Y, Z});
  Quad(v, {x, y, z}, {x, y, Z}, {x, Y, Z}, {x, Y, z});
  Quad(v, {X, y, z}, {X, Y, z}, {X, Y, Z}, {X, y, Z});
}
void AddSlopedReceiver(std::vector<V>& v, float slope) {
  constexpr float half = 2.0f, thickness = 0.05f;
  const float inv_length = 1.0f / std::sqrt(1.0f + slope * slope);
  const V lift{0, -inv_length * thickness, slope * inv_length * thickness};
  const auto top = [=](float x, float z) { return V{x, slope * z, z}; };
  const auto bottom = [&](float x, float z) {
    const V p = top(x, z);
    return V{p.x + lift.x, p.y + lift.y, p.z + lift.z};
  };
  Quad(v, top(-half, -half), top(half, -half), top(half, half), top(-half, half));
  Quad(v, bottom(-half, half), bottom(half, half), bottom(half, -half), bottom(-half, -half));
  Quad(v, top(-half, -half), top(-half, half), bottom(-half, half), bottom(-half, -half));
  Quad(v, top(half, half), top(half, -half), bottom(half, -half), bottom(half, half));
  Quad(v, top(-half, half), top(half, half), bottom(half, half), bottom(-half, half));
  Quad(v, top(half, -half), top(-half, -half), bottom(-half, -half), bottom(half, -half));
}
void AddCurvedReceiver(std::vector<V>& v, float curvature) {
  constexpr int segments = 8;
  constexpr float half = 0.75f;
  const auto surface = [=](float x, float z) {
    return V{x, curvature * x * x, z};
  };
  for (int z = 0; z < segments; ++z) {
    for (int x = 0; x < segments; ++x) {
      const float x0 = -half + 2.0f * half * float(x) / float(segments);
      const float x1 = -half + 2.0f * half * float(x + 1) / float(segments);
      const float z0 = -half + 2.0f * half * float(z) / float(segments);
      const float z1 = -half + 2.0f * half * float(z + 1) / float(segments);
      Quad(v, surface(x0, z0), surface(x1, z0), surface(x1, z1), surface(x0, z1));
    }
  }
}
bool Hit(V p, V d, Box box) {
  const float o[3] = {p.x, p.y, p.z}, a[3] = {d.x, d.y, d.z}, lo[3] = {box.lo.x, box.lo.y, box.lo.z}, hi[3] = {box.hi.x, box.hi.y, box.hi.z};
  float t_near = 0.00001f, t_far = 100.f;
  for (int i = 0; i < 3; i++) {
    if (std::abs(a[i]) < 1e-7f) {
      if (o[i] < lo[i] || o[i] > hi[i]) return false;
    } else {
      float x = (lo[i] - o[i]) / a[i], y = (hi[i] - o[i]) / a[i];
      if (x > y) std::swap(x, y);
      t_near = std::max(t_near, x);
      t_far = std::min(t_far, y);
      if (t_near > t_far) return false;
    }
  }
  return true;
}
bool HitTriangles(V p, V d, const std::vector<V>& triangles) {
  for (size_t i = 0; i + 2 < triangles.size(); i += 3) {
    const V a = triangles[i], b = triangles[i + 1], c = triangles[i + 2];
    const V e1{b.x - a.x, b.y - a.y, b.z - a.z}, e2{c.x - a.x, c.y - a.y, c.z - a.z};
    const V q{d.y * e2.z - d.z * e2.y, d.z * e2.x - d.x * e2.z, d.x * e2.y - d.y * e2.x};
    const float det = Dot(e1, q);
    if (std::abs(det) < 1e-8f) continue;
    const float inv_det = 1.0f / det;
    const V s{p.x - a.x, p.y - a.y, p.z - a.z};
    const float u = Dot(s, q) * inv_det;
    if (u < 0.0f || u > 1.0f) continue;
    const V r{s.y * e1.z - s.z * e1.y, s.z * e1.x - s.x * e1.z, s.x * e1.y - s.y * e1.x};
    const float v = Dot(d, r) * inv_det;
    if (v < 0.0f || u + v > 1.0f) continue;
    if (Dot(e2, r) * inv_det > .001f) return true;
  }
  return false;
}
void Root(ID3D12Device* d, D3D12_ROOT_SIGNATURE_DESC& desc, ComPtr<ID3D12RootSignature>& root) {
  ComPtr<ID3DBlob> blob, errors;
  auto hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors);
  if (FAILED(hr) && errors.Get()) std::fprintf(stderr, "root: %s\n", (const char*)errors->GetBufferPointer());
  Require(SUCCEEDED(hr) && SUCCEEDED(d->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root))), "root creation");
}
int Run(bool edge_on, bool plant, const std::vector<uint8_t>& vs, const std::vector<uint8_t>& cs,
        float producer_slope_bias = mcla::gpu::car_shadow_map::kSlopeScaledDepthBias, bool slope_receiver = false, bool curved_receiver = false,
        uint32_t map_size = kMapSize, MaskStats* mask_stats = nullptr, std::vector<float>* output_mask = nullptr, float receiver_footprint = .001f,
        float receiver_curvature = 3.0f) {
  try {
    const float map_texel_metres = 8.0f / float(map_size);
    const float footprint_radius = 2.0f * .03f / map_texel_metres + 1.5f;
    const float map_scale = float(map_size) / float(kMapSize);
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D12Device> device;
    Require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
                SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))),
            "WARP unavailable");
    ComPtr<ID3D12RootSignature> graphics, compute;
    D3D12_ROOT_PARAMETER gp{};
    gp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    gp.Constants = {0, 0, 16};
    D3D12_ROOT_SIGNATURE_DESC gd{};
    gd.NumParameters = 1;
    gd.pParameters = &gp;
    gd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    Root(device.Get(), gd, graphics);
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 3, 0, 4, 0};
    D3D12_ROOT_PARAMETER cp[4]{};
    cp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    cp[0].DescriptorTable = {1, &ranges[0]};
    cp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    cp[1].Descriptor = {0, 4};
    cp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    cp[2].Descriptor = {0, 7};
    cp[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    cp[3].DescriptorTable = {1, &ranges[1]};
    D3D12_ROOT_SIGNATURE_DESC cd{};
    cd.NumParameters = 4;
    cd.pParameters = cp;
    Root(device.Get(), cd, compute);
    D3D12_INPUT_ELEMENT_DESC input{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC g{};
    g.pRootSignature = graphics.Get();
    g.VS = {vs.data(), vs.size()};
    g.InputLayout = {&input, 1};
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    g.RasterizerState.DepthClipEnable = TRUE;
    g.RasterizerState.SlopeScaledDepthBias = producer_slope_bias;
    g.DepthStencilState.DepthEnable = TRUE;
    g.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    g.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    g.SampleMask = UINT_MAX;
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    g.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    g.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> gpso, cpso;
    Require(SUCCEEDED(device->CreateGraphicsPipelineState(&g, IID_PPV_ARGS(&gpso))), "map pipeline");
    D3D12_COMPUTE_PIPELINE_STATE_DESC c{};
    c.pRootSignature = compute.Get();
    c.CS = {cs.data(), cs.size()};
    Require(SUCCEEDED(device->CreateComputePipelineState(&c, IID_PPV_ARGS(&cpso))), "contact lookup pipeline");
    D3D12_DESCRIPTOR_HEAP_DESC dh{};
    dh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dh.NumDescriptors = 1;
    ComPtr<ID3D12DescriptorHeap> dsv, srv, samp;
    Require(SUCCEEDED(device->CreateDescriptorHeap(&dh, IID_PPV_ARGS(&dsv))), "DSV heap");
    dh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    dh.NumDescriptors = 32768;
    dh.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    Require(SUCCEEDED(device->CreateDescriptorHeap(&dh, IID_PPV_ARGS(&srv))), "SRV heap");
    dh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    dh.NumDescriptors = 3;
    Require(SUCCEEDED(device->CreateDescriptorHeap(&dh, IID_PPV_ARGS(&samp))), "sampler heap");
    D3D12_SAMPLER_DESC sd{};
    sd.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sd.MaxLOD = D3D12_FLOAT32_MAX;
    auto sh = samp->GetCPUDescriptorHandleForHeapStart();
    auto ss = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    for (int i = 0; i < 3; i++) {
      device->CreateSampler(&sd, sh);
      sh.ptr += ss;
    }
    auto def = Heap(D3D12_HEAP_TYPE_DEFAULT), up = Heap(D3D12_HEAP_TYPE_UPLOAD), read = Heap(D3D12_HEAP_TYPE_READBACK);
    D3D12_RESOURCE_DESC tex{};
    tex.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tex.Width = map_size;
    tex.Height = map_size;
    tex.DepthOrArraySize = tex.MipLevels = 1;
    tex.Format = DXGI_FORMAT_R32_TYPELESS;
    tex.SampleDesc.Count = 1;
    tex.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = DXGI_FORMAT_D32_FLOAT;
    clear.DepthStencil.Depth = 1;
    ComPtr<ID3D12Resource> map, matrix, upload, vertices, constants, out, back;
    Require(SUCCEEDED(device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &tex, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear, IID_PPV_ARGS(&map))),
            "map texture");
    D3D12_DEPTH_STENCIL_VIEW_DESC dview{};
    dview.Format = DXGI_FORMAT_D32_FLOAT;
    dview.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device->CreateDepthStencilView(map.Get(), &dview, dsv->GetCPUDescriptorHandleForHeapStart());
    tex.Width = 4;
    tex.Height = 1;
    tex.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    tex.Flags = D3D12_RESOURCE_FLAG_NONE;
    Require(SUCCEEDED(device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &tex, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&matrix))),
            "matrix texture");
    auto b = Buffer(256, D3D12_RESOURCE_FLAG_NONE);
    Require(SUCCEEDED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload))),
            "matrix upload");
    void* mem = nullptr;
    D3D12_RANGE none{0, 0};
    Require(SUCCEEDED(upload->Map(0, &none, &mem)), "matrix map");
    const float rows[16] = {.125f, 0, 0, .5f, 0, -.0625f, .108253175f, .5f, 0, -.10188534f, -.05882353f, .5f, map_texel_metres, 8.5f, float(map_size), 576.f};
    std::memcpy(mem, rows, sizeof(rows));
    upload->Unmap(0, nullptr);
    std::vector<Box> boxes = {{{-.8f, .5f, -.10f}, {.8f, .55f, .10f}},
                              {{-.65f, .0f, -.035f}, {-.58f, .5f, .035f}},
                              {{.58f, .0f, -.035f}, {.65f, .5f, .035f}},
                              {{-.22f, .015f, .45f}, {.22f, .017f, .75f}}};
    std::vector<V> verts;
    if (slope_receiver || curved_receiver) {
      if (slope_receiver) AddSlopedReceiver(verts, receiver_curvature);  // an isolated sun-facing panel: every receiver pixel must remain lit
      if (curved_receiver) AddCurvedReceiver(verts, receiver_curvature);  // smooth receiver normals over a faceted car-body mesh
      boxes.clear();
    } else {
      AddBox(verts, {{-1, -.35f, -1}, {1, 0, 1}});  // the car body is a caster and receiver
      for (auto box : boxes) AddBox(verts, box);
    }
    const std::vector<V> analytic_verts = verts;
    if (edge_on)
      for (auto& p : verts) {
        float y = p.y, z = p.z;
        p.y = -.432f * y - .902f * z;
        p.z = .902f * y - .432f * z;
      }
    b = Buffer(verts.size() * sizeof(V), D3D12_RESOURCE_FLAG_NONE);
    Require(SUCCEEDED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&vertices))),
            "vertices");
    Require(SUCCEEDED(vertices->Map(0, &none, &mem)), "vertices map");
    std::memcpy(mem, verts.data(), verts.size() * sizeof(V));
    vertices->Unmap(0, nullptr);
    b = Buffer(256, D3D12_RESOURCE_FLAG_NONE);
    Require(SUCCEEDED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&constants))),
            "constant buffer");
    Require(SUCCEEDED(constants->Map(0, &none, &mem)), "constants map");
    std::memset(mem, 0, 256);
    auto* u = static_cast<unsigned*>(mem);
    u[3] = 0;
    u[4] = 1;
    auto* push = reinterpret_cast<float*>(mem);
    push[12] = slope_receiver ? 2.f : curved_receiver ? (edge_on ? 4.f : 3.f) : edge_on ? 1.f : 0.f;
    push[13] = receiver_curvature;
    push[14] = receiver_footprint;
    constants->Unmap(0, nullptr);
    b = Buffer(256 * 256 * sizeof(float), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    Require(SUCCEEDED(device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&out))),
            "output");
    b.Flags = D3D12_RESOURCE_FLAG_NONE;
    Require(SUCCEEDED(device->CreateCommittedResource(&read, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&back))),
            "readback");
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Format = DXGI_FORMAT_R32_FLOAT;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    auto handle = srv->GetCPUDescriptorHandleForHeapStart();
    device->CreateShaderResourceView(map.Get(), &view, handle);
    handle.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    view.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    device->CreateShaderResourceView(matrix.Get(), &view, handle);
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    D3D12_COMMAND_QUEUE_DESC q{};
    Require(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))) &&
                SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
                SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), gpso.Get(), IID_PPV_ARGS(&list))) &&
                SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))),
            "command setup");
    auto dhandle = dsv->GetCPUDescriptorHandleForHeapStart();
    list->ClearDepthStencilView(dhandle, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
    list->OMSetRenderTargets(0, nullptr, FALSE, &dhandle);
    D3D12_VIEWPORT vp{0, 0, float(map_size), float(map_size), 0, 1};
    D3D12_RECT sc{0, 0, LONG(map_size), LONG(map_size)};
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &sc);
    list->SetGraphicsRootSignature(graphics.Get());
    const float transform[16] = {.25f, 0, 0, 0, 0, .125f, -.10188534f, 0, 0, -.21650635f, -.05882353f, 0, 0, 0, .5f, 1};
    list->SetGraphicsRoot32BitConstants(0, 16, transform, 0);
    D3D12_VERTEX_BUFFER_VIEW vb{vertices->GetGPUVirtualAddress(), UINT(verts.size() * sizeof(V)), sizeof(V)};
    list->IASetVertexBuffers(0, 1, &vb);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(UINT(verts.size()), 1, 0, 0);
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
    src.pResource = upload.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Footprint = {DXGI_FORMAT_R32G32B32A32_FLOAT, 4, 1, 1, 256};
    dst.pResource = matrix.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER barriers[] = {Transition(map.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                                         Transition(matrix.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
    list->ResourceBarrier(2, barriers);
    ID3D12DescriptorHeap* heaps[] = {srv.Get(), samp.Get()};
    list->SetDescriptorHeaps(2, heaps);
    list->SetPipelineState(cpso.Get());
    list->SetComputeRootSignature(compute.Get());
    list->SetComputeRootDescriptorTable(0, srv->GetGPUDescriptorHandleForHeapStart());
    list->SetComputeRootConstantBufferView(1, constants->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(2, out->GetGPUVirtualAddress());
    list->SetComputeRootDescriptorTable(3, samp->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch(1024, 1, 1);
    auto barrier = Transition(out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &barrier);
    list->CopyResource(back.Get(), out.Get());
    Require(SUCCEEDED(list->Close()), "close");
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    Require(SUCCEEDED(queue->Signal(fence.Get(), 1)), "signal");
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Require(event != nullptr, "event");
    if (fence->GetCompletedValue() < 1) {
      fence->SetEventOnCompletion(1, event);
      Require(WaitForSingleObject(event, 60000) == WAIT_OBJECT_0, "GPU timeout");
    }
    CloseHandle(event);
    D3D12_RANGE rr{0, 256 * 256 * sizeof(float)};
    Require(SUCCEEDED(back->Map(0, &rr, &mem)), "readback map");
    auto* actual = static_cast<float*>(mem);
    if (mask_stats) *mask_stats = {};
    if (output_mask) output_mask->assign(256 * 256, -1.0f);
    std::vector<bool> truth(256 * 256);
    const V sun{0, .8660254f, .5f};
    const V analytic_sun = edge_on ? V{0, .0768f, -.9970f} : sun;
    for (int z = 0; z < 256; z++)
      for (int x = 0; x < 256; x++) {
        const float px = (x + .5f) / 128.f - 1.0f, pz = (z + .5f) / 128.f - 1.0f;
        if ((slope_receiver || curved_receiver) && (std::abs(px) > .75f || std::abs(pz) > .75f)) continue;
        const V p = ReceiverPoint(x, z, false, slope_receiver, curved_receiver, receiver_curvature);
        const V n = ReceiverNormal(px, false, slope_receiver, curved_receiver, receiver_curvature);
        if (Dot(n, analytic_sun) > kSunFacingLow) {
          const V origin{p.x + .001f * n.x, p.y + .001f * n.y, p.z + .001f * n.z};
          truth[z * 256 + x] = HitTriangles(origin, analytic_sun, analytic_verts);
        }
      }
    int inside = 0, outside = 0, lit = 0, dark = 0, post_only = 0, post_seen = 0, lit_acne = 0;
    float max_lit_shadow_outside = 0.0f;
    float minv = 1, maxv = 0;
    for (int z = 0; z < 256; z++)
      for (int x = 0; x < 256; x++) {
        int i = z * 256 + x;
        float v = actual[i];
        Require(std::isfinite(v), "non-finite map lookup");
        const float px = (x + .5f) / 128.f - 1.0f, pz = (z + .5f) / 128.f - 1.0f;
        if (v < 0.0f || ((slope_receiver || curved_receiver) && (std::abs(px) > .75f || std::abs(pz) > .75f))) continue;
        if (mask_stats) {
          mask_stats->sum += v;
          ++mask_stats->samples;
        }
        if (output_mask) (*output_mask)[i] = v;
        const V probe = ReceiverPoint(x, z, edge_on, slope_receiver, curved_receiver, receiver_curvature);
        const V original_probe = ReceiverPoint(x, z, false, slope_receiver, curved_receiver, receiver_curvature);
        if (!slope_receiver && !curved_receiver && !Hit(original_probe, analytic_sun, boxes[0]) &&
            (Hit(original_probe, analytic_sun, boxes[1]) || Hit(original_probe, analytic_sun, boxes[2]))) {
          ++post_only;
          if (v >= .5f) ++post_seen;
        }
        minv = std::min(minv, v);
        maxv = std::max(maxv, v);
        (truth[i] ? dark : lit)++;
        bool edge = false;
        if ((v >= .5f) != truth[i] || (!truth[i] && v > kLitTolerance)) {
          const int max_dx = std::min(255, int(std::ceil(footprint_radius / (2.0f * map_scale))) + 1);
          const float v_per_pixel = edge_on ? .154f : 1.732051f;
          const int max_dz = std::min(255, int(std::ceil(footprint_radius / (v_per_pixel * map_scale))) + 1);
          const auto centre = MapTexel(probe, float(map_size));
          for (int dz = -max_dz; dz <= max_dz; dz++)
            for (int dx = -max_dx; dx <= max_dx; dx++) {
              int xx = x + dx, zz = z + dz;
              if (xx < 0 || xx >= 256 || zz < 0 || zz >= 256 || truth[zz * 256 + xx] == truth[i]) continue;
              const float neighbor_px = (xx + .5f) / 128.f - 1.0f;
              const float neighbor_pz = (zz + .5f) / 128.f - 1.0f;
              if ((slope_receiver || curved_receiver) && (std::abs(neighbor_px) > .75f || std::abs(neighbor_pz) > .75f)) continue;
              const V neighbor = ReceiverPoint(xx, zz, edge_on, slope_receiver, curved_receiver, receiver_curvature);
              const auto texel = MapTexel(neighbor, float(map_size));
              const float du = texel[0] - centre[0], dv = texel[1] - centre[1];
              if (du * du + dv * dv <= footprint_radius * footprint_radius) edge = true;
            }
          if ((v >= .5f) != truth[i]) (edge ? inside : outside)++;
        }
        if (!truth[i] && v > kLitTolerance && !edge) {
          ++lit_acne;
          max_lit_shadow_outside = std::max(max_lit_shadow_outside, v);
        }
      }
    if (mask_stats) {
      mask_stats->lit_acne = uint32_t(lit_acne);
      mask_stats->max_lit_shadow_outside = max_lit_shadow_outside;
    }
    const auto centre = MapTexel(ReceiverPoint(128, 128, edge_on, slope_receiver, curved_receiver, receiver_curvature), float(map_size));
    const auto next_x = MapTexel(ReceiverPoint(129, 128, edge_on, slope_receiver, curved_receiver, receiver_curvature), float(map_size));
    const auto next_z = MapTexel(ReceiverPoint(128, 129, edge_on, slope_receiver, curved_receiver, receiver_curvature), float(map_size));
    const float texels_per_pixel_x = std::hypot(next_x[0] - centre[0], next_x[1] - centre[1]);
    const float texels_per_pixel_z = std::hypot(next_z[0] - centre[0], next_z[1] - centre[1]);
    const V centre_normal = ReceiverNormal(0.0f, edge_on, slope_receiver, curved_receiver, receiver_curvature);
    std::printf(
        "%s %s: N.L=%.4f lit=%d shadow=%d result=[%f,%f] sum=%.5f disagreements inside=%d outside=%d lit-acne=%d max-lit-outside=%.5f footprint=%.2f map texels "
        "(%.2f x %.2f receiver pixels)\n",
        slope_receiver ? "slope" : curved_receiver ? edge_on ? "curved grazing body" : "curved body"
                                             : edge_on ? "grazing panel" : "boot",
        plant ? "plant" : "normal", Dot(centre_normal, edge_on ? sun : analytic_sun), lit, dark, minv, maxv,
        mask_stats ? mask_stats->sum : 0.0,
        inside, outside, lit_acne,
        max_lit_shadow_outside, footprint_radius, footprint_radius / std::max(texels_per_pixel_x, 1.0e-6f),
        footprint_radius / std::max(texels_per_pixel_z, 1.0e-6f));
    std::printf("post-only analytic=%d map-shadowed=%d\n", post_only, post_seen);
    Require(lit > 100 && (slope_receiver || curved_receiver || dark > 100),
            "fixture needs lit receivers and, outside the isolated surface case, shadow receivers");
    if (!edge_on && !slope_receiver && !curved_receiver && !plant) Require(post_only > 100 && post_seen > post_only * 8 / 10, "post-only shadows must remain visible");
    back->Unmap(0, nullptr);
    return outside || lit_acne ? 1 : 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAILED: %s\n", e.what());
    return 2;
  }
}

int main(int argc, char** argv) {
  try {
    const fs::path gpu = argc > 1 ? fs::path(argv[1]) : fs::path(__FILE__).parent_path();
    const auto vs = MapVertexShader(gpu);
    const std::string tail = R"(
#undef main
RWStructuredBuffer<float> result : register(u0, space7);
[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID) {
  uint x=id.x%256, z=id.x/256;
  float3 p=float3((float(x)+0.5)/128.0-1.0,0,(float(z)+0.5)/128.0-1.0);
  float3 n=float3(0,1,0);
  if (g_push.lens.x > 1.5) {
    if (abs(p.x)>0.75 || abs(p.z)>0.75) { result[id.x]=-1.0; return; }
    if (g_push.lens.x < 2.5) {
      p.y=g_push.lens.y*p.z;
      n=normalize(float3(0.0,1.0,-g_push.lens.y));
    } else {
      const float mesh_step=1.5/8.0;
      const float cell=clamp(floor((p.x+0.75)/mesh_step),0.0,7.0);
      const float x0=-0.75+cell*mesh_step, x1=x0+mesh_step;
      const float y0=g_push.lens.y*x0*x0, y1=g_push.lens.y*x1*x1;
      p.y=y0+(y1-y0)*(p.x-x0)/mesh_step;
      n=normalize(float3(-2.0*g_push.lens.y*p.x,1.0,0.0));
      if (g_push.lens.x > 3.5) { p=float3(p.x,-0.902*p.z-0.432*p.y,0.902*p.y-0.432*p.z); n=float3(n.x,-0.432*n.y-0.902*n.z,0.902*n.y-0.432*n.z); }
    }
  } else if (g_push.lens.x > 0.5) { p=float3(p.x,-0.902*p.z,-0.432*p.z); n=float3(0,-0.432,0.902); }
  bool covered;
  result[id.x] = dot(n,float3(0,0.8660254,0.5)) > kSunFacingLow ? CarMapShadow(p,n,g_push.lens.z,0.5,covered) : 0;
}
)";
    const std::string prefix = "#define main ContactPixelMain\n";
    const std::string real = prefix + "#include \"ao_contact_ps.hlsl\"\n" + tail;
    auto cs = Compile(gpu, real.c_str());
    std::ifstream file(gpu / "hlsl/ao_contact_ps.hlsl", std::ios::binary);
    const std::string shader((std::istreambuf_iterator<char>(file)), {});
    const auto changed_shader = [&](const char* constant, const char* replacement) {
      std::string changed = shader;
      const std::string declaration = std::string(constant) + " = ";
      const size_t at = changed.find(declaration);
      Require(at != std::string::npos && changed.find(declaration, at + declaration.size()) == std::string::npos,
              "cannot find a unique car-map constant");
      const size_t end = changed.find(';', at + declaration.size());
      Require(end != std::string::npos, "car-map constant has no terminator");
      changed.replace(at + declaration.size(), end - at - declaration.size(), replacement);
      return Compile(gpu, (prefix + changed + tail).c_str());
    };
    auto doubled_bias_source = changed_shader("kCarMapBiasFloor", "0.02f");
    auto normal_offset_zero = changed_shader("kCarMapNormalOffsetTexels", "0.0f");
    auto max_tan_two = changed_shader("kCarMapMaxTan", "2.0f");
    constexpr float grazing_slope = 1.61f;  // N.L = 0.032: the sun-facing panel runs almost along the map's depth axis.
    int boot = Run(false, false, vs, cs), rear = Run(true, false, vs, cs);
    int slope = Run(false, false, vs, cs, mcla::gpu::car_shadow_map::kSlopeScaledDepthBias, true, false, kMapSize, nullptr, nullptr,
                    .001f, grazing_slope);
    int curved = Run(false, false, vs, cs, mcla::gpu::car_shadow_map::kSlopeScaledDepthBias, false, true, kMapSize, nullptr, nullptr, .008f,
                     3.0f);
    MaskStats baseline_curve_stats;
    std::vector<float> baseline_curve_mask;
    int grazing_body = Run(true, false, vs, cs, mcla::gpu::car_shadow_map::kSlopeScaledDepthBias, false, true, kMapSize,
                           &baseline_curve_stats, &baseline_curve_mask, .008f, 3.0f);
    MaskStats repeat_curve_stats;
    std::vector<float> repeat_curve_mask;
    int repeat_curve = Run(true, false, vs, cs, mcla::gpu::car_shadow_map::kSlopeScaledDepthBias, false, true, kMapSize,
                           &repeat_curve_stats, &repeat_curve_mask, .008f, 3.0f);
    uint32_t repeat_changed_pixels = 0;
    for (size_t i = 0; i < repeat_curve_mask.size(); ++i) repeat_changed_pixels += repeat_curve_mask[i] != baseline_curve_mask[i];
    std::printf("curved grazing repeat: max=%.6f sum=%.5f changed-pixels=%u\n",
                *std::max_element(baseline_curve_mask.begin(), baseline_curve_mask.end()), baseline_curve_stats.sum, repeat_changed_pixels);
    int fault = Run(false, true, vs, doubled_bias_source);
    std::printf("pose statuses: boot=%d grazing=%d slope=%d curved=%d curved-grazing=%d doubled-bias=%d\n", boot, rear, slope, curved,
                grazing_body, fault);
    Require(boot == 0 && rear == 0 && slope == 0 && curved == 0 && grazing_body == 0 && repeat_curve == 0 && repeat_changed_pixels == 0 && fault == 1,
            "normal surfaces must pass and excessive bias must fail");
    bool caught_all = true;
    const auto catches_lit_surface_fault = [&](const char* name, const std::vector<uint8_t>& mutant, float producer_bias) {
      MaskStats slope_stats, curve_stats;
      const int sloped = Run(false, false, vs, mutant, producer_bias, true, false, kMapSize, &slope_stats, nullptr, .001f,
                             grazing_slope);
      const int curved_grazing = Run(true, false, vs, mutant, producer_bias, false, true, kMapSize, &curve_stats, nullptr, .008f,
                                     3.0f);
      const bool slope_acne = slope_stats.lit_acne >= 1 && slope_stats.max_lit_shadow_outside > kLitTolerance;
      const bool curve_acne = curve_stats.lit_acne >= 1 && curve_stats.max_lit_shadow_outside > kLitTolerance;
      std::printf("mutant %s: grazing plane lit-acne=%u max=%.5f; curved body lit-acne=%u max=%.5f "
                  "(required >=1 pixel and >%.3f)\n",
                  name, slope_stats.lit_acne, slope_stats.max_lit_shadow_outside, curve_stats.lit_acne,
                  curve_stats.max_lit_shadow_outside, kLitTolerance);
      caught_all &= (slope_acne || curve_acne) && sloped != 2 && curved_grazing != 2;
    };
    catches_lit_surface_fault("normal-offset-zero", normal_offset_zero, mcla::gpu::car_shadow_map::kSlopeScaledDepthBias);
    catches_lit_surface_fault("max-tan-two", max_tan_two, mcla::gpu::car_shadow_map::kSlopeScaledDepthBias);
    catches_lit_surface_fault("producer-slope-bias-zero", cs, 0.0f);
    Require(caught_all, "a named under-bias or slope mutant escaped the lit-surface checks");
    // Dropped reader-bias 0, footprint-bias 0, and reader-bias -2 texels: the receiver stayed lit on this 2048 map.
    // Its 1 cm floor is about ten times the 0.25-texel reader bias (0.98 mm at 3.906 mm/texel), so those plants did not
    // move it outside the filter footprint. The baseline curved-grazing leak is 0.011343; the 0.02 tolerance leaves 0.008657.
    std::puts("PASS analytic poses; three robust under-bias faults and the doubled-bias control rejected");
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAILED: %s\n", e.what());
    return 1;
  }
}
