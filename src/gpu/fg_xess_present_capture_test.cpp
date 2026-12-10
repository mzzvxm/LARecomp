#include "fg_xess_present_capture.h"

#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#include <d3d12.h>

using Microsoft::WRL::ComPtr;
using namespace mcla::gpu::fg_capture;

int main() {
  int failures = 0;
  const auto check = [&](bool ok, const char* text) {
    if (!ok) { std::printf("FAIL: %s\n", text); ++failures; }
    return ok;
  };
  ComPtr<IDXGIFactory4> native; ComPtr<IDXGIAdapter> adapter; ComPtr<ID3D12Device> device;
  if (!check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&native))) &&
             SUCCEEDED(native->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
             SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))),
             "WARP device and DXGI factory")) return 1;
  ComPtr<ID3D12CommandQueue> queue; D3D12_COMMAND_QUEUE_DESC q{};
  if (!check(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))), "queue")) return 1;
  WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr);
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
    check(!std::filesystem::exists(folder / "xess-present-0.png"), "unarmed capture writes nothing");
    std::ofstream(folder / "xess-present-capture.arm").put('1');
    chain4->Present(0, 0);
    DXGI_PRESENT_PARAMETERS pp{};
    chain4->Present1(0, 0, &pp);
    check(calls == 3, "both native present methods capture once");
    readback.Finish();
    check(std::filesystem::exists(folder / "xess-present-0.png") &&
          std::filesystem::exists(folder / "xess-present-1.png"), "native presents are read back into images");
  }
  chain.Reset(); queried6.Reset(); queried.Reset(); factory->Release();
  ComPtr<IDXGISwapChain1> plain;
  check(SUCCEEDED(native->CreateSwapChainForHwnd(queue.Get(), window, &d, nullptr, nullptr, &plain)),
        "capture off can create the plain chain");
  plain.Reset();
  check(SUCCEEDED(native->CreateSwapChainForHwnd(queue.Get(), window, &d, nullptr, nullptr, &plain)),
        "capture off can recreate the plain chain");
  plain.Reset();
  for (int delay : {1000, 2100}) {
    ComPtr<IDXGISwapChain1> first, replacement; ComPtr<IDXGISwapChain4> first4; ComPtr<ID3D12Fence> gate, done;
    auto delayed = std::make_shared<Readback>(queue.Get(), folder);
    auto* wrapping = new Factory(native.Get(), [delayed](IDXGISwapChain4* native_chain) { delayed->Record(native_chain); });
    check(SUCCEEDED(wrapping->CreateSwapChainForHwnd(queue.Get(), window, &d, nullptr, nullptr, &first)) &&
          SUCCEEDED(first.As(&first4)) && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))) &&
          SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done))), "setup delayed readback");
    std::ofstream(folder / "xess-present-capture.arm").put('1');
    queue->Wait(gate.Get(), 1);
    std::thread release([&] { std::this_thread::sleep_for(std::chrono::milliseconds(delay)); gate->Signal(1); });
    delayed->Record(first4.Get());
    check(gate->GetCompletedValue() == 0, "readback returns without waiting for the GPU");
    first4.Reset(); first.Reset(); delayed.reset(); wrapping->Release();
    release.join();
    queue->Signal(done.Get(), 1);
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    done->SetEventOnCompletion(1, event); WaitForSingleObject(event, 5000); CloseHandle(event);
    check(SUCCEEDED(native->CreateSwapChainForHwnd(queue.Get(), window, &d, nullptr, nullptr, &replacement)),
          delay == 1000 ? "a pending readback permits chain recreation" : "a delayed readback permits chain recreation");
  }
  std::filesystem::remove(folder / "xess-present-capture.arm");
  std::filesystem::remove(folder / "xess-present-0.png");
  std::filesystem::remove(folder / "xess-present-1.png");
  DestroyWindow(window);
  UnregisterClassW(wc.lpszClassName, wc.hInstance);
  std::printf("XeSS present capture forwarding: %d failure(s)\n", failures);
  return failures != 0;
}
