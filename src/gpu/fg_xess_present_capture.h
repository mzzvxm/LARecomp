#pragma once

// Debug-only DXGI forwarding objects. The callback observes the native chain
// immediately before it presents; the application's proxy buffers are separate.
#if defined(_WIN32)
#include <atomic>
#include <array>
#include <functional>
#include <filesystem>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <d3d12.h>
#include <utility>
#include <vector>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include "mc_engine/cinematic/director/png_writer.h"

namespace mcla::gpu::fg_capture {
using Microsoft::WRL::ComPtr;
using BeforePresent = std::function<void(IDXGISwapChain4*)>;
#define FG_FORWARD(type, name, params, args) type STDMETHODCALLTYPE name params override { return inner_->name args; }

class Chain final : public IDXGISwapChain4 {
 public:
  Chain(IDXGISwapChain4* inner, BeforePresent before) : inner_(inner), before_(std::move(before)) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (id == __uuidof(IUnknown) || id == __uuidof(IDXGIObject) || id == __uuidof(IDXGIDeviceSubObject) ||
        id == __uuidof(IDXGISwapChain) || id == __uuidof(IDXGISwapChain1) || id == __uuidof(IDXGISwapChain2) ||
        id == __uuidof(IDXGISwapChain3) || id == __uuidof(IDXGISwapChain4)) {
      *out = static_cast<IDXGISwapChain4*>(this); AddRef(); return S_OK;
    }
    return inner_->QueryInterface(id, out);
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override { auto n = --refs_; if (!n) delete this; return n; }
  FG_FORWARD(HRESULT, SetPrivateData, (REFGUID a, UINT b, const void* c), (a,b,c))
  FG_FORWARD(HRESULT, SetPrivateDataInterface, (REFGUID a, const IUnknown* b), (a,b))
  FG_FORWARD(HRESULT, GetPrivateData, (REFGUID a, UINT* b, void* c), (a,b,c))
  FG_FORWARD(HRESULT, GetParent, (REFIID a, void** b), (a,b))
  FG_FORWARD(HRESULT, GetDevice, (REFIID a, void** b), (a,b))
  HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override {
    if (!(flags & DXGI_PRESENT_TEST) && before_) { try { before_(inner_.Get()); } catch (...) {} }
    return inner_->Present(sync, flags);
  }
  FG_FORWARD(HRESULT, GetBuffer, (UINT a, REFIID b, void** c), (a,b,c))
  FG_FORWARD(HRESULT, SetFullscreenState, (BOOL a, IDXGIOutput* b), (a,b))
  FG_FORWARD(HRESULT, GetFullscreenState, (BOOL* a, IDXGIOutput** b), (a,b))
  FG_FORWARD(HRESULT, GetDesc, (DXGI_SWAP_CHAIN_DESC* a), (a))
  FG_FORWARD(HRESULT, ResizeBuffers, (UINT a, UINT b, UINT c, DXGI_FORMAT d, UINT e), (a,b,c,d,e))
  FG_FORWARD(HRESULT, ResizeTarget, (const DXGI_MODE_DESC* a), (a))
  FG_FORWARD(HRESULT, GetContainingOutput, (IDXGIOutput** a), (a))
  FG_FORWARD(HRESULT, GetFrameStatistics, (DXGI_FRAME_STATISTICS* a), (a))
  FG_FORWARD(HRESULT, GetLastPresentCount, (UINT* a), (a))
  FG_FORWARD(HRESULT, GetDesc1, (DXGI_SWAP_CHAIN_DESC1* a), (a))
  FG_FORWARD(HRESULT, GetFullscreenDesc, (DXGI_SWAP_CHAIN_FULLSCREEN_DESC* a), (a))
  FG_FORWARD(HRESULT, GetHwnd, (HWND* a), (a))
  FG_FORWARD(HRESULT, GetCoreWindow, (REFIID a, void** b), (a,b))
  HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params) override {
    if (!(flags & DXGI_PRESENT_TEST) && before_) { try { before_(inner_.Get()); } catch (...) {} }
    return inner_->Present1(sync, flags, params);
  }
  FG_FORWARD(BOOL, IsTemporaryMonoSupported, (), ())
  FG_FORWARD(HRESULT, GetRestrictToOutput, (IDXGIOutput** a), (a))
  FG_FORWARD(HRESULT, SetBackgroundColor, (const DXGI_RGBA* a), (a))
  FG_FORWARD(HRESULT, GetBackgroundColor, (DXGI_RGBA* a), (a))
  FG_FORWARD(HRESULT, SetRotation, (DXGI_MODE_ROTATION a), (a))
  FG_FORWARD(HRESULT, GetRotation, (DXGI_MODE_ROTATION* a), (a))
  FG_FORWARD(HRESULT, SetSourceSize, (UINT a, UINT b), (a,b))
  FG_FORWARD(HRESULT, GetSourceSize, (UINT* a, UINT* b), (a,b))
  FG_FORWARD(HRESULT, SetMaximumFrameLatency, (UINT a), (a))
  FG_FORWARD(HRESULT, GetMaximumFrameLatency, (UINT* a), (a))
  FG_FORWARD(HANDLE, GetFrameLatencyWaitableObject, (), ())
  FG_FORWARD(HRESULT, SetMatrixTransform, (const DXGI_MATRIX_3X2_F* a), (a))
  FG_FORWARD(HRESULT, GetMatrixTransform, (DXGI_MATRIX_3X2_F* a), (a))
  FG_FORWARD(UINT, GetCurrentBackBufferIndex, (), ())
  FG_FORWARD(HRESULT, CheckColorSpaceSupport, (DXGI_COLOR_SPACE_TYPE a, UINT* b), (a,b))
  FG_FORWARD(HRESULT, SetColorSpace1, (DXGI_COLOR_SPACE_TYPE a), (a))
  FG_FORWARD(HRESULT, ResizeBuffers1, (UINT a, UINT b, UINT c, DXGI_FORMAT d, UINT e, const UINT* f, IUnknown* const* g), (a,b,c,d,e,f,g))
  FG_FORWARD(HRESULT, SetHDRMetaData, (DXGI_HDR_METADATA_TYPE a, UINT b, void* c), (a,b,c))
 private:
  std::atomic<ULONG> refs_{1};
  ComPtr<IDXGISwapChain4> inner_;
  BeforePresent before_;
};

// Captures the native back buffer before DXGI presents it. All GPU work is
// queued after the producer's work and completed before mapping the readback.
class Readback {
 public:
  using Reporter = std::function<void(const std::string&)>;
  using Writer = std::function<bool(const std::string&, const uint8_t*, uint32_t, uint32_t, size_t, bool, std::string*)>;
  using Mapper = std::function<HRESULT(ID3D12Resource*, void**)>;
  Readback(ID3D12CommandQueue* queue, std::filesystem::path folder, Reporter report = {},
           Writer write = mc::cinematic::director::WritePngFile, Mapper map = {})
      : queue_(queue), folder_(std::move(folder)), report_(std::move(report)), write_(std::move(write)), map_(std::move(map)) {
    if (queue_) queue_->GetDevice(IID_PPV_ARGS(&device_));
    pending_.reserve(8);
  }
  ~Readback() { Finish(); }
  void Finish() {
    std::lock_guard lock(mutex_); closed_ = true;
    // A permanently stuck GPU cannot retire these references safely.
    Reap(true);
  }
  uint32_t Written() { std::lock_guard lock(mutex_); return count_; }
  void Poll() { std::lock_guard lock(mutex_); Reap(false); }
  void Record(IDXGISwapChain4* chain) {
    std::lock_guard lock(mutex_);
    try {
    Reap(false);
    std::error_code ec;
    if (closed_ || count_ >= 8 || folder_.empty() || !std::filesystem::exists(folder_ / "xess-present-capture.arm", ec)) return;
    if (!device_ || FAILED(device_->GetDeviceRemovedReason())) { Warn(1, "GPU readback unavailable or device removed"); return; }
    size_t index = 0;
    while (index < used_.size() && used_[index]) ++index;
    if (index == used_.size()) { Warn(2, "all capture slots are in flight"); return; }
    auto work = std::make_unique<Work>();
    work->index = static_cast<uint32_t>(index);
    if (!chain || FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&work->image)))) {
      Warn(3, "could not obtain the present buffer"); return;
    }
    const auto desc = work->image->GetDesc();
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
      Warn(4, "unsupported present buffer format " + std::to_string(desc.Format)); return;
    }
    UINT64 bytes = 0;
    work->width = static_cast<uint32_t>(desc.Width); work->height = desc.Height;
    device_->GetCopyableFootprints(&desc, 0, 1, 0, &work->footprint, nullptr, nullptr, &bytes);
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC buffer{}; buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = bytes; buffer.Height = 1; buffer.DepthOrArraySize = 1; buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1; buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                                nullptr, IID_PPV_ARGS(&work->readback))) ||
        FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&work->allocator))) ||
        FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, work->allocator.Get(), nullptr,
                                          IID_PPV_ARGS(&work->list))) ||
        FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&work->fence)))) {
      Warn(5, "could not create GPU readback resources"); return;
    }
    D3D12_RESOURCE_BARRIER barrier{}; barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = work->image.Get(); barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT; barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    work->list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION source{}; source.pResource = work->image.Get(); source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION target{}; target.pResource = work->readback.Get(); target.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    target.PlacedFootprint = work->footprint;
    work->list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    work->list->ResourceBarrier(1, &barrier);
    if (FAILED(work->list->Close())) { Warn(6, "could not close the GPU readback list"); return; }
    ID3D12CommandList* lists[] = {work->list.Get()};
    queue_->ExecuteCommandLists(1, lists);
    work->signaled = SUCCEEDED(queue_->Signal(work->fence.Get(), 1));
    if (!work->signaled) Warn(7, "could not signal the GPU readback; retrying");
    used_[index] = true;
    pending_.push_back(std::move(work));
    } catch (const std::exception& error) { Warn(12, std::string("capture failed: ") + error.what()); }
      catch (...) { Warn(12, "capture failed with an exception"); }
  }
 private:
  void Warn(unsigned reason, const std::string& message) {
    const auto bit = uint32_t{1} << reason;
    if (!(warned_ & bit)) { warned_ |= bit; if (report_) report_(message); }
  }
  struct Work {
    ComPtr<ID3D12Resource> image, readback;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    uint32_t width = 0, height = 0, index = 0;
    bool signaled = false;
  };
  void Reap(bool wait) {
    for (auto it = pending_.begin(); it != pending_.end();) {
      auto& work = **it;
      while (wait && !work.signaled && SUCCEEDED(device_->GetDeviceRemovedReason())) {
        work.signaled = SUCCEEDED(queue_->Signal(work.fence.Get(), 1));
        if (!work.signaled) Sleep(1);
      }
      if (!work.signaled && !wait) work.signaled = SUCCEEDED(queue_->Signal(work.fence.Get(), 1));
      while (wait && work.signaled && work.fence->GetCompletedValue() < 1 &&
             SUCCEEDED(device_->GetDeviceRemovedReason())) Sleep(1);
      const auto completed = work.signaled ? work.fence->GetCompletedValue() : 0;
      if (SUCCEEDED(device_->GetDeviceRemovedReason()) && completed < 1) { ++it; continue; }
      void* mapped = nullptr;
      bool written = false;
      if (completed == UINT64_MAX || FAILED(device_->GetDeviceRemovedReason())) {
        Warn(8, "GPU readback dropped after device removal");
      } else if (FAILED(map_ ? map_(work.readback.Get(), &mapped) : work.readback->Map(0, nullptr, &mapped)) || !mapped) {
        Warn(9, "could not map GPU readback");
      } else {
        try {
          const auto path = (folder_ / ("xess-present-" + std::to_string(work.index) + ".png")).u8string();
          std::string error;
          written = write_(std::string(path.begin(), path.end()),
              static_cast<const uint8_t*>(mapped) + work.footprint.Offset, work.width, work.height,
              work.footprint.Footprint.RowPitch, true, &error);
          if (!written) Warn(10, "PNG write failed: " + error);
        } catch (...) { Warn(11, "PNG write raised an exception"); }
        work.readback->Unmap(0, nullptr);
      }
      if (written) ++count_; else used_[work.index] = false;
      it = pending_.erase(it);
    }
  }
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Device> device_;
  std::filesystem::path folder_;
  std::mutex mutex_;
  Reporter report_; Writer write_; Mapper map_;
  std::array<bool, 8> used_{}; uint32_t warned_ = 0;
  uint32_t count_ = 0; bool closed_ = false;
  std::vector<std::unique_ptr<Work>> pending_;
};

class Factory final : public IDXGIFactory6 {
 public:
  Factory(IDXGIFactory4* inner, BeforePresent before) : inner_(inner), before_(std::move(before)) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (id == __uuidof(IUnknown) || id == __uuidof(IDXGIObject) || id == __uuidof(IDXGIFactory) ||
        id == __uuidof(IDXGIFactory1) || id == __uuidof(IDXGIFactory2) || id == __uuidof(IDXGIFactory3) ||
        id == __uuidof(IDXGIFactory4)) { *out = static_cast<IDXGIFactory6*>(this); AddRef(); return S_OK; }
    if (id == __uuidof(IDXGIFactory5) || id == __uuidof(IDXGIFactory6)) {
      ComPtr<IDXGIFactory6> six; ComPtr<IDXGIFactory5> five;
      if ((id == __uuidof(IDXGIFactory6) && SUCCEEDED(inner_.As(&six))) ||
          (id == __uuidof(IDXGIFactory5) && SUCCEEDED(inner_.As(&five)))) {
        *out = static_cast<IDXGIFactory6*>(this); AddRef(); return S_OK;
      }
    }
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override { auto n = --refs_; if (!n) delete this; return n; }
  FG_FORWARD(HRESULT, SetPrivateData, (REFGUID a, UINT b, const void* c), (a,b,c))
  FG_FORWARD(HRESULT, SetPrivateDataInterface, (REFGUID a, const IUnknown* b), (a,b))
  FG_FORWARD(HRESULT, GetPrivateData, (REFGUID a, UINT* b, void* c), (a,b,c))
  FG_FORWARD(HRESULT, GetParent, (REFIID a, void** b), (a,b))
  FG_FORWARD(HRESULT, EnumAdapters, (UINT a, IDXGIAdapter** b), (a,b))
  FG_FORWARD(HRESULT, MakeWindowAssociation, (HWND a, UINT b), (a,b))
  FG_FORWARD(HRESULT, GetWindowAssociation, (HWND* a), (a))
  HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** chain) override {
    if (!chain) return E_POINTER;
    *chain = nullptr;
    ComPtr<IDXGISwapChain> native; ComPtr<IDXGISwapChain4> native4;
    HRESULT hr = inner_->CreateSwapChain(device, desc, &native);
    if (FAILED(hr) || FAILED(hr = native.As(&native4))) return hr;
    *chain = new (std::nothrow) Chain(native4.Get(), before_);
    return *chain ? S_OK : E_OUTOFMEMORY;
  }
  FG_FORWARD(HRESULT, CreateSoftwareAdapter, (HMODULE a, IDXGIAdapter** b), (a,b))
  FG_FORWARD(HRESULT, EnumAdapters1, (UINT a, IDXGIAdapter1** b), (a,b))
  FG_FORWARD(BOOL, IsCurrent, (), ())
  FG_FORWARD(BOOL, IsWindowedStereoEnabled, (), ())
  HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IUnknown* device, HWND window, const DXGI_SWAP_CHAIN_DESC1* desc,
      const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* output, IDXGISwapChain1** chain) override {
    if (!chain) return E_POINTER;
    *chain = nullptr;
    ComPtr<IDXGISwapChain1> native;
    HRESULT hr = inner_->CreateSwapChainForHwnd(device, window, desc, fullscreen, output, &native);
    if (FAILED(hr)) return hr;
    ComPtr<IDXGISwapChain4> native4;
    if (FAILED(hr = native.As(&native4))) return hr;
    *chain = new (std::nothrow) Chain(native4.Get(), before_);
    return *chain ? S_OK : E_OUTOFMEMORY;
  }
  FG_FORWARD(HRESULT, CreateSwapChainForCoreWindow, (IUnknown* a, IUnknown* b, const DXGI_SWAP_CHAIN_DESC1* c, IDXGIOutput* d, IDXGISwapChain1** e), (a,b,c,d,e))
  FG_FORWARD(HRESULT, GetSharedResourceAdapterLuid, (HANDLE a, LUID* b), (a,b))
  FG_FORWARD(HRESULT, RegisterStereoStatusWindow, (HWND a, UINT b, DWORD* c), (a,b,c))
  FG_FORWARD(HRESULT, RegisterStereoStatusEvent, (HANDLE a, DWORD* b), (a,b))
  FG_FORWARD(void, UnregisterStereoStatus, (DWORD a), (a))
  FG_FORWARD(HRESULT, RegisterOcclusionStatusWindow, (HWND a, UINT b, DWORD* c), (a,b,c))
  FG_FORWARD(HRESULT, RegisterOcclusionStatusEvent, (HANDLE a, DWORD* b), (a,b))
  FG_FORWARD(void, UnregisterOcclusionStatus, (DWORD a), (a))
  FG_FORWARD(HRESULT, CreateSwapChainForComposition, (IUnknown* a, const DXGI_SWAP_CHAIN_DESC1* b, IDXGIOutput* c, IDXGISwapChain1** d), (a,b,c,d))
  FG_FORWARD(UINT, GetCreationFlags, (), ())
  FG_FORWARD(HRESULT, EnumAdapterByLuid, (LUID a, REFIID b, void** c), (a,b,c))
  FG_FORWARD(HRESULT, EnumWarpAdapter, (REFIID a, void** b), (a,b))
  HRESULT STDMETHODCALLTYPE CheckFeatureSupport(DXGI_FEATURE a, void* b, UINT c) override {
    ComPtr<IDXGIFactory5> f; const HRESULT hr = inner_.As(&f);
    return FAILED(hr) ? hr : f->CheckFeatureSupport(a, b, c);
  }
  HRESULT STDMETHODCALLTYPE EnumAdapterByGpuPreference(UINT a, DXGI_GPU_PREFERENCE b, REFIID c, void** d) override {
    ComPtr<IDXGIFactory6> f; const HRESULT hr = inner_.As(&f);
    return FAILED(hr) ? hr : f->EnumAdapterByGpuPreference(a, b, c, d);
  }
 private:
  std::atomic<ULONG> refs_{1};
  ComPtr<IDXGIFactory4> inner_;
  BeforePresent before_;
};
#undef FG_FORWARD
}  // namespace mcla::gpu::fg_capture
#endif
