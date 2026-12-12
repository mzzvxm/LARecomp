// Compute shader fixtures on the D3D12 software adapter. Inputs and outputs
// are arrays of uint32_t so shaders can inspect float payloads with asfloat.
#pragma once

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace warp_test {
namespace fs = std::filesystem;

template <class T> class ComPtr {
 public:
  ComPtr() = default;
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  ~ComPtr() { if (p_) p_->Release(); }
  T* Get() const { return p_; }
  T* operator->() const { return p_; }
  T** operator&() { return &p_; }
 private:
  T* p_ = nullptr;
};

inline void Require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

// Each invocation has its own temporary directory, including on parallel runs.
struct Scratch {
  fs::path path;
  Scratch() {
    wchar_t temp[MAX_PATH], name[MAX_PATH];
    Require(GetTempPathW(MAX_PATH, temp) != 0 && GetTempFileNameW(temp, L"wst", 0, name) != 0,
            "cannot allocate temporary path");
    path = name;
    Require(DeleteFileW(name) && CreateDirectoryW(name, nullptr), "cannot create temporary directory");
  }
  ~Scratch() { std::error_code ec; fs::remove_all(path, ec); }
};

inline std::vector<uint8_t> Compile(const fs::path& gpu, const char* source) {
  Scratch scratch;
  const auto kernel = scratch.path / "fixture.hlsl";
  const auto binary = scratch.path / "fixture.dxil";
  const auto log = scratch.path / "dxc.log";
  { std::ofstream file(kernel, std::ios::binary); file << source; Require(bool(file), "cannot write fixture"); }
  const fs::path dxc = LARECOMP_TEST_DXC;
  std::wstring command = L"\"" + dxc.wstring() + L"\" -T cs_6_0 -E main -HV 2021 -all-resources-bound -I \"" +
                         (gpu / "hlsl").wstring() + L"\" -I \"" + (gpu / "../../thirdparty").wstring() +
                         L"\" -Fo \"" + binary.wstring() + L"\" \"" + kernel.wstring() + L"\"";
  SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
  HANDLE output = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  Require(output != INVALID_HANDLE_VALUE, "cannot create DXC log");
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = startup.hStdError = output;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  PROCESS_INFORMATION process{};
  std::vector<wchar_t> mutable_command(command.begin(), command.end());
  mutable_command.push_back(0);
  BOOL started = CreateProcessW(nullptr, mutable_command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  CloseHandle(output);
  Require(started != FALSE, "cannot start DXC");
  DWORD wait = WaitForSingleObject(process.hProcess, 120000);
  if (wait != WAIT_OBJECT_0) { TerminateProcess(process.hProcess, 1); WaitForSingleObject(process.hProcess, INFINITE); }
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  if (wait != WAIT_OBJECT_0 || code != 0) {
    std::ifstream errors(log, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(errors)), std::istreambuf_iterator<char>());
    throw std::runtime_error("DXC failed: " + text);
  }
  std::ifstream file(binary, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  Require(!bytes.empty(), "DXC produced no shader");
  return bytes;
}

inline D3D12_HEAP_PROPERTIES Heap(D3D12_HEAP_TYPE type) {
  D3D12_HEAP_PROPERTIES heap{};
  heap.Type = type;
  return heap;
}

inline D3D12_RESOURCE_DESC Buffer(uint64_t size, D3D12_RESOURCE_FLAGS flags) {
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = size;
  desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = flags;
  return desc;
}

// Returns false only when WARP or shader model 6.0 is unavailable.
inline bool Run(const fs::path& gpu, const char* shader, const std::vector<uint32_t>& input,
                std::vector<uint32_t>& output, uint32_t groups) {
  Require(!input.empty() && !output.empty() && groups, "empty fixture");
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> adapter;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)))) return false;
  ComPtr<ID3D12Device> device;
  if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return false;
  D3D12_FEATURE_DATA_SHADER_MODEL model{D3D_SHADER_MODEL_6_0};
  if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) || model.HighestShaderModel < D3D_SHADER_MODEL_6_0) return false;
  auto dxil = Compile(gpu, shader);

  D3D12_ROOT_PARAMETER params[2]{};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  D3D12_ROOT_SIGNATURE_DESC root_desc{};
  root_desc.NumParameters = 2;
  root_desc.pParameters = params;
  ComPtr<ID3DBlob> root_blob, errors;
  Require(SUCCEEDED(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &root_blob, &errors)), "root signature serialization failed");
  ComPtr<ID3D12RootSignature> root;
  Require(SUCCEEDED(device->CreateRootSignature(0, root_blob->GetBufferPointer(), root_blob->GetBufferSize(), IID_PPV_ARGS(&root))), "root signature creation failed");
  D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{};
  pipeline_desc.pRootSignature = root.Get();
  pipeline_desc.CS = {dxil.data(), dxil.size()};
  ComPtr<ID3D12PipelineState> pipeline;
  Require(SUCCEEDED(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline))), "compute pipeline creation failed");

  auto upload_heap = Heap(D3D12_HEAP_TYPE_UPLOAD), default_heap = Heap(D3D12_HEAP_TYPE_DEFAULT), read_heap = Heap(D3D12_HEAP_TYPE_READBACK);
  auto in_desc = Buffer(input.size() * sizeof(uint32_t), D3D12_RESOURCE_FLAG_NONE);
  auto out_desc = Buffer(output.size() * sizeof(uint32_t), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  auto read_desc = Buffer(output.size() * sizeof(uint32_t), D3D12_RESOURCE_FLAG_NONE);
  ComPtr<ID3D12Resource> in, out, read;
  Require(SUCCEEDED(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &in_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&in))) &&
          SUCCEEDED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &out_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&out))) &&
          SUCCEEDED(device->CreateCommittedResource(&read_heap, D3D12_HEAP_FLAG_NONE, &read_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&read))), "buffer creation failed");
  void* mapped = nullptr;
  D3D12_RANGE no_read{0, 0};
  Require(SUCCEEDED(in->Map(0, &no_read, &mapped)), "input map failed");
  std::memcpy(mapped, input.data(), input.size() * sizeof(uint32_t));
  in->Unmap(0, nullptr);
  D3D12_COMMAND_QUEUE_DESC queue_desc{};
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  Require(SUCCEEDED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))) &&
          SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
          SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pipeline.Get(), IID_PPV_ARGS(&list))) &&
          SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "command setup failed");
  list->SetComputeRootSignature(root.Get());
  list->SetComputeRootShaderResourceView(0, in->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(1, out->GetGPUVirtualAddress());
  list->Dispatch(groups, 1, 1);
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = out.Get();
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
  list->ResourceBarrier(1, &barrier);
  list->CopyResource(read.Get(), out.Get());
  Require(SUCCEEDED(list->Close()), "command list close failed");
  ID3D12CommandList* lists[] = {list.Get()};
  queue->ExecuteCommandLists(1, lists);
  Require(SUCCEEDED(queue->Signal(fence.Get(), 1)), "queue signal failed");
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Require(event != nullptr, "event creation failed");
  HRESULT armed = fence->SetEventOnCompletion(1, event);
  DWORD wait = SUCCEEDED(armed) ? WaitForSingleObject(event, 60000) : WAIT_FAILED;
  CloseHandle(event);
  Require(wait == WAIT_OBJECT_0 && fence->GetCompletedValue() >= 1, "GPU wait failed");
  D3D12_RANGE read_range{0, output.size() * sizeof(uint32_t)};
  Require(SUCCEEDED(read->Map(0, &read_range, &mapped)), "output map failed");
  std::memcpy(output.data(), mapped, output.size() * sizeof(uint32_t));
  read->Unmap(0, &no_read);
  return true;
}
}  // namespace warp_test
