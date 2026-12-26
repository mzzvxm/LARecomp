#include "graphics_support.h"

#include <cstdlib>
#include <vector>

#if defined(LARECOMP_GPU_HAS_D3D12)
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#endif

#include "backend_impl.h"

namespace mcla::gpu::support {
namespace {

#if defined(LARECOMP_GPU_HAS_D3D12)
Answer AskD3D12(std::string& card) {
  using Microsoft::WRL::ComPtr;
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return Answer::kUnknown;
  // The process's own copy of the system library; never freed, the renderer loads it next.
  const HMODULE library = LoadLibraryW(L"d3d12.dll");
  const auto create = library ? reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(library, "D3D12CreateDevice")) : nullptr;
  if (!create) return Answer::kUnknown;
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; ++i) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
    if (card.empty()) {
      char name[256] = {};
      if (WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name) - 1, nullptr, nullptr) > 0) card = name;
    }
    if (SUCCEEDED(create(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) return Answer::kYes;
  }
  return Answer::kNo;
}
#endif

}  // namespace

Facts Probe() {
  Facts facts = Ask(
      []([[maybe_unused]] std::string& card) {
#if defined(LARECOMP_GPU_HAS_D3D12)
        return AskD3D12(card);
#else
        return Answer::kNo;
#endif
      },
      []([[maybe_unused]] std::string& card) {
#if defined(LARECOMP_GPU_HAS_VULKAN)
        const int devices = backend::vulkan::HardwareDeviceCount(card);
        return devices > 0 ? Answer::kYes : devices == 0 ? Answer::kNo : Answer::kUnknown;
#else
        return Answer::kUnknown;
#endif
      });
  if (const char* test = std::getenv("LARECOMP_TEST_NO_GRAPHICS"); test && test[0] == '1') {
    facts.d3d12 = facts.vulkan = Answer::kNo;
  }
  return facts;
}

}  // namespace mcla::gpu::support
