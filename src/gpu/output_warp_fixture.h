#pragma once

#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
#include <plume_d3d12.h>
#include <memory>

// Own the interface and software device together: tests keep both alive while
// the production callers hold textures created by the device.
class OutputWarpFixture {
 public:
  OutputWarpFixture() {
    plume::D3D12InterfaceHooks hooks;
    hooks.upgradeDevice = UseWarp;
    interface_ = plume::CreateD3D12Interface(hooks);
    if (interface_) device_ = interface_->createDevice("");
  }
  plume::RenderDevice* get() const { return selected_ ? device_.get() : nullptr; }

 private:
  static inline bool selected_ = false;
  static void UseWarp(void*, ID3D12Device8** device) {
    IDXGIFactory4* factory = nullptr;
    IDXGIAdapter* adapter = nullptr;
    ID3D12Device8* software = nullptr;
    selected_ = SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
                SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
                SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&software)));
    if (selected_) { (*device)->Release(); *device = software; }
    else if (software) software->Release();
    if (adapter) adapter->Release();
    if (factory) factory->Release();
  }
  std::unique_ptr<plume::RenderInterface> interface_;
  std::unique_ptr<plume::RenderDevice> device_;
};
#endif
