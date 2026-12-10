#include "fg_xess_present_capture.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <d3d12.h>

using Microsoft::WRL::ComPtr;
using namespace mcla::gpu::fg_capture;

int main() {
  int failures = 0;
  const auto check = [&](bool ok, const char* text) {
    if (!ok) { std::printf("FAIL: %s\n", text); ++failures; }
    return ok;
  };
  ComPtr<IDXGIFactory4> native;
  ComPtr<IDXGIAdapter> adapter;
  ComPtr<ID3D12Device> device;
  if (!check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&native))) &&
             SUCCEEDED(native->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
             SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))),
             "WARP device and DXGI factory")) return 1;
  ComPtr<ID3D12CommandQueue> queue;
  D3D12_COMMAND_QUEUE_DESC q{};
  if (!check(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))), "queue")) return 1;
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"LarecompFgCaptureFixture";
  RegisterClassW(&wc);
  HWND window = CreateWindowW(wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 128, 72,
                              nullptr, nullptr, wc.hInstance, nullptr);
  if (!check(window != nullptr, "hidden window")) return 1;
  int calls = 0;
  const auto folder = std::filesystem::current_path();
  Readback readback(queue.Get(), folder);
  auto* factory = new Factory(native.Get(), [&](IDXGISwapChain4* real) {
    UINT index = real->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> buffer;
    check(SUCCEEDED(real->GetBuffer(index, IID_PPV_ARGS(&buffer))) && buffer, "native buffer is readable");
    readback.Record(real);
    ++calls;
  });
  ComPtr<IDXGIFactory2> queried;
  check(SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&queried))), "factory preserves interface identity");
  ComPtr<IDXGIFactory6> queried6;
  check(SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&queried6))), "factory version six preserves the wrapper");
  DXGI_SWAP_CHAIN_DESC1 d{};
  d.Width = 128; d.Height = 72; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  d.BufferCount = 2; d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  ComPtr<IDXGISwapChain1> chain;
  if (check(SUCCEEDED(queried->CreateSwapChainForHwnd(queue.Get(), window, &d, nullptr, nullptr, &chain)),
            "factory returns the wrapped native chain")) {
    ComPtr<IDXGISwapChain4> chain4;
    check(SUCCEEDED(chain.As(&chain4)), "swap chain exposes version four");
    chain4->Present(0, DXGI_PRESENT_TEST);
    check(calls == 0, "test present does not capture");
    chain4->Present(0, 0);
    check(!std::filesystem::exists(folder / "xess-present-0.bmp"), "unarmed capture writes nothing");
    std::ofstream(folder / "xess-present-capture.arm").put('1');
    chain4->Present(0, 0);
    DXGI_PRESENT_PARAMETERS pp{};
    chain4->Present1(0, 0, &pp);
    check(calls == 3, "both native present methods capture once");
    check(std::filesystem::exists(folder / "xess-present-0.bmp") &&
          std::filesystem::file_size(folder / "xess-present-0.bmp") == 54 + 128 * 72 * 4 &&
          std::filesystem::exists(folder / "xess-present-1.bmp"), "native presents are read back into images");
  }
  chain.Reset(); queried6.Reset(); queried.Reset(); factory->Release();
  std::filesystem::remove(folder / "xess-present-capture.arm");
  std::filesystem::remove(folder / "xess-present-0.bmp");
  std::filesystem::remove(folder / "xess-present-1.bmp");
  DestroyWindow(window);
  UnregisterClassW(wc.lpszClassName, wc.hInstance);
  std::printf("XeSS present capture forwarding: %d failure(s)\n", failures);
  return failures != 0;
}
