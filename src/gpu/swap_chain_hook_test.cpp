#include <plume_d3d12.h>

#include <array>
#include <climits>
#include <cstdio>

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

bool HandleIsOpen(HANDLE handle) {
  DWORD flags = 0;
  return handle && GetHandleInformation(handle, &flags);
}

// Keep the objects observable after their last Release so a double release is counted too.
template <typename Interface>
struct Counted : Interface {
  int refs = 1;
  int adds = 0;
  int releases = 0;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    *out = nullptr;
    if (iid != __uuidof(IUnknown) && iid != __uuidof(Interface)) {
      return E_NOINTERFACE;
    }
    *out = static_cast<Interface*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {
    ++adds;
    return ++refs;
  }
  ULONG STDMETHODCALLTYPE Release() override {
    ++releases;
    return --refs;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override {
    return E_NOTIMPL;
  }
};

struct Buffer final : Counted<ID3D12Resource> {
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void**) override { return E_NOTIMPL; }
  void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {}
#if defined(_MSC_VER)
  D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
#else
  D3D12_RESOURCE_DESC* STDMETHODCALLTYPE GetDesc(D3D12_RESOURCE_DESC* out) override {
    *out = {};
    return out;
  }
#endif
  D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return 0; }
  HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT,
                                               UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT,
                                                const D3D12_BOX*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS*) override {
    return E_NOTIMPL;
  }
};

struct Chain final : Counted<IDXGISwapChain3> {
  std::array<Buffer, 2> buffers;
  DXGI_SWAP_CHAIN_DESC1 desc{};
  HANDLE event = nullptr;
  int get_handle_calls = 0;
  UINT max_latency = 0;
  UINT sync_interval = UINT_MAX;
  int fail_buffer = -1;
  bool fail_handle = false;
  bool fail_latency = false;
  bool fail_resize = false;
  bool hdr_supported = true;
  bool released_in_order = false;

  ULONG STDMETHODCALLTYPE Release() override {
    released_in_order = buffers[0].refs == 1 && buffers[1].refs == 1 && !HandleIsOpen(event);
    return Counted::Release();
  }
  HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT) override {
    sync_interval = sync;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** out) override {
    *out = nullptr;
    if (index >= buffers.size() || static_cast<int>(index) == fail_buffer) {
      return DXGI_ERROR_INVALID_CALL;
    }
    return buffers[index].QueryInterface(iid, out);
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format,
                                           UINT flags) override {
    Check(refs == 2 && buffers[0].refs == 1 && buffers[1].refs == 1,
          "ResizeBuffers sees the chain retained and only its own buffer refs");
    Check(count == 0 && width == 0 && height == 0 && format == DXGI_FORMAT_UNKNOWN &&
              flags == desc.Flags,
          "ResizeBuffers keeps the created chain's flags, format and count");
    return fail_resize ? DXGI_ERROR_INVALID_CALL : S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* out) override {
    *out = desc;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT latency) override {
    max_latency = latency;
    return fail_latency ? DXGI_ERROR_INVALID_CALL : S_OK;
  }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
    ++get_handle_calls;
    event = fail_handle ? nullptr : CreateEventW(nullptr, TRUE, TRUE, nullptr);
    return event;
  }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return 1; }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE, UINT* support) override {
    *support = hdr_supported ? DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT : 0;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE) override { return S_OK; }

  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL*, IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Present1(UINT, UINT, const DXGI_PRESENT_PARAMETERS*) override {
    return E_NOTIMPL;
  }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT*, UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*,
                                            IUnknown* const*) override { return E_NOTIMPL; }
};

struct Creation {
  plume::D3D12CommandQueue& queue;
  HWND window;
  Chain native;
  HRESULT status = S_OK;
  bool set_latency = false;
  bool get_handle = false;
  int calls = 0;

  std::unique_ptr<plume::RenderSwapChain> Create(bool hdr = false) {
    using plume::RenderFormat;
    using plume::RenderSwapChainColorSpace;
    return queue.createSwapChain(
        {window, hdr ? RenderFormat::R10G10B10A2_UNORM : RenderFormat::B8G8R8A8_UNORM,
         2, true, 2, hdr ? RenderSwapChainColorSpace::HDR10_ST2084
                        : RenderSwapChainColorSpace::SRGB_NONLINEAR},
        {this, [](void* data, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1& desc,
                  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIFactory4* factory,
                  ID3D12CommandQueue* direct_queue) -> plume::D3D12SwapChainCreateResult {
           auto& test = *static_cast<Creation*>(data);
           ++test.calls;
           Check(hwnd == test.window && !fullscreen &&
                     factory == test.queue.device->renderInterface->dxgiFactory &&
                     direct_queue == test.queue.d3d,
                 "hook receives the window, fullscreen description, factory and direct queue");
           RECT client{};
           GetClientRect(hwnd, &client);
           Check(desc.BufferCount == 2 && desc.Width == static_cast<UINT>(client.right) &&
                     desc.Height == static_cast<UINT>(client.bottom) &&
                     desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD &&
                     (desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT),
                 "hook receives Plume's ordinary chain description");
           test.native.desc = desc;
           if (!test.set_latency && !test.get_handle) {
             test.native.desc.Flags &= ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
           }
           test.native.AddRef();
           return {test.status, &test.native, test.set_latency, test.get_handle};
         }});
  }

  void CheckReleased(int first_buffer_acquires, int second_buffer_acquires) {
    Check(calls == 1 && native.adds == 1 && native.releases == 1 && native.refs == 1,
          "Plume releases precisely the transferred chain reference");
    Check(native.released_in_order, "Plume releases buffers and closes the handle before the chain");
    Check(native.buffers[0].adds == first_buffer_acquires &&
              native.buffers[0].releases == first_buffer_acquires &&
              native.buffers[1].adds == second_buffer_acquires &&
              native.buffers[1].releases == second_buffer_acquires,
          "every acquired back buffer ref is released once");
    Check(native.Release() == 0, "creator can release its retained chain reference");
    for (auto& buffer : native.buffers) {
      Check(buffer.Release() == 0, "fake chain can release its own buffer reference");
    }
  }
};

void TestResize(plume::D3D12CommandQueue& queue, HWND window) {
  Creation test{queue, window};
  auto chain = test.Create();
  Check(chain && test.native.refs == 2 &&
            test.native.buffers[0].refs == 2 && test.native.buffers[1].refs == 2,
        "creation adopts one chain ref and acquires each buffer once");
  if (chain) {
    uint32_t image = 0;
    Check(chain->acquireTexture(nullptr, &image) && image == 1 &&
              chain->present(image, nullptr, 0) && test.native.sync_interval == 1,
          "acquire and present use the adopted chain with vsync when the handle is skipped");
    chain->wait();
    Check(SetWindowPos(window, nullptr, 0, 0, 400, 300,
                       SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER) &&
              chain->needsResize() && chain->resize(),
          "adopted chain resizes in place");
    test.native.fail_resize = true;
    Check(!chain->resize() && chain->isEmpty(),
          "failed ResizeBuffers leaves no usable Plume buffers");
    test.native.fail_resize = false;
    Check(chain->resize() && !chain->isEmpty(),
          "resize can recover without re-creating or releasing the chain");
  }
  Check(test.native.max_latency == 0 && test.native.get_handle_calls == 0,
        "proxy can decline both latency steps");
  chain.reset();
  test.CheckReleased(3, 3);
}

void TestFailures(plume::D3D12CommandQueue& queue, HWND window) {
  Creation failed_create{queue, window};
  failed_create.status = E_FAIL;
  Check(!failed_create.Create(), "failed callback never falls back to native creation");
  failed_create.CheckReleased(0, 0);

  Creation failed_latency{queue, window};
  failed_latency.set_latency = true;
  failed_latency.native.fail_latency = true;
  Check(!failed_latency.Create() && failed_latency.native.max_latency == 2 &&
            failed_latency.native.get_handle_calls == 0,
        "latency can be set independently and a failed call fails creation");
  failed_latency.CheckReleased(0, 0);

  Creation failed_handle{queue, window};
  failed_handle.get_handle = true;
  failed_handle.native.fail_handle = true;
  Check(!failed_handle.Create() && failed_handle.native.get_handle_calls == 1 &&
            failed_handle.native.max_latency == 0,
        "wait handle can be requested independently and a missing handle fails creation");
  failed_handle.CheckReleased(0, 0);

  Creation failed_buffer{queue, window};
  failed_buffer.set_latency = true;
  failed_buffer.get_handle = true;
  failed_buffer.native.fail_buffer = 1;
  Check(!failed_buffer.Create() && failed_buffer.native.max_latency == 2 &&
            failed_buffer.native.get_handle_calls == 1 && failed_buffer.native.event,
        "partial buffer acquisition fails after latency setup");
  failed_buffer.CheckReleased(1, 0);
}

void TestHdrResize(plume::D3D12CommandQueue& queue, HWND window) {
  Creation refused{queue, window};
  refused.get_handle = true;
  refused.native.hdr_supported = false;
  Check(!refused.Create(true) && refused.native.get_handle_calls == 0,
        "initial HDR refusal releases the chain before opening a handle or acquiring buffers");
  refused.CheckReleased(0, 0);

  Creation test{queue, window};
  test.get_handle = true;
  auto chain = test.Create(true);
  Check(chain && HandleIsOpen(test.native.event), "HDR chain owns its wait handle");
  if (chain) {
    test.native.hdr_supported = false;
    Check(!chain->resize() && HandleIsOpen(test.native.event) && test.native.get_handle_calls == 1,
          "HDR refusal after resize drops buffers and retains the existing handle");
  }
  chain.reset();
  test.CheckReleased(2, 2);
}

}  // namespace

int main() {
  int upgrades = 0;
  plume::D3D12InterfaceHooks hooks;
  hooks.userData = &upgrades;
  hooks.upgradeSwapChain = hooks.upgradeSwapChainAtPresent = [](void* data, IDXGISwapChain1**) {
    ++*static_cast<int*>(data);
  };
  auto iface = plume::CreateD3D12Interface(hooks);
  auto device = iface ? iface->createDevice("") : nullptr;
  auto queue = device ? device->createCommandQueue(plume::RenderCommandListType::DIRECT) : nullptr;
  HWND window = CreateWindowExW(0, L"STATIC", L"Swap chain test", WS_OVERLAPPEDWINDOW,
                                0, 0, 320, 240, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (queue && window) {
    auto& direct = static_cast<plume::D3D12CommandQueue&>(*queue);
    TestResize(direct, window);
    TestFailures(direct, window);
    TestHdrResize(direct, window);
    Check(upgrades == 0, "the existing interface upgrade hooks never receive the adopted chain");
  } else {
    Check(false, "D3D12 test queue and window are available");
  }
  if (window) {
    DestroyWindow(window);
  }
  std::printf("D3D12 swap chain hook: %d failure(s)\n", failures);
  return failures != 0;
}
