#include "fg_xess_present_capture.h"

#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <d3d12.h>

using Microsoft::WRL::ComPtr;
using namespace mcla::gpu::fg_capture;

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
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
  const auto wait_queue = [&] {
    ComPtr<ID3D12Fence> fence;
    if (!check(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "test fence")) return;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    queue->Signal(fence.Get(), 1); fence->SetEventOnCompletion(1, event);
    check(WaitForSingleObject(event, 5000) == WAIT_OBJECT_0, "readback fence completes"); CloseHandle(event);
  };
  const auto make_chain = [&](DXGI_FORMAT format, ComPtr<IDXGISwapChain4>* result) {
    auto format_desc = d; format_desc.Format = format;
    ComPtr<IDXGISwapChain1> created;
    return SUCCEEDED(native->CreateSwapChainForHwnd(queue.Get(), window, &format_desc, nullptr, nullptr, &created)) &&
           SUCCEEDED(created.As(result));
  };
  const auto failures_dir = folder / "capture-failures";
  std::filesystem::create_directory(failures_dir);
  std::ofstream(failures_dir / "xess-present-capture.arm").put('1');
  for (const auto format : {DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT}) {
    std::printf("Checking unsupported format %d\n", static_cast<int>(format));
    std::vector<std::string> warnings;
    Readback capture(queue.Get(), failures_dir, [&](const std::string& warning) { warnings.push_back(warning); });
    ComPtr<IDXGISwapChain4> unsupported;
    if (check(make_chain(format, &unsupported), "create unsupported format chain")) {
      capture.Record(unsupported.Get()); capture.Record(unsupported.Get());
      check(capture.Written() == 0 && warnings.size() == 1 && warnings[0].find("unsupported present buffer format") != std::string::npos,
            "unsupported format is logged once and consumes no slot");
    }
    unsupported.Reset();
    ComPtr<IDXGISwapChain4> valid;
    if (check(make_chain(d.Format, &valid), "create supported format chain")) {
      capture.Record(valid.Get()); wait_queue(); capture.Poll();
      check(capture.Written() == 1 && std::filesystem::exists(failures_dir / "xess-present-0.png"),
            "supported format reuses the unconsumed slot");
    }
    valid.Reset();
    std::filesystem::remove(failures_dir / "xess-present-0.png");
  }
  ComPtr<IDXGISwapChain4> valid;
  if (check(make_chain(d.Format, &valid), "create chain for failure recovery")) {
    std::printf("Checking readback failure\n");
    std::vector<std::string> warnings;
    bool drop = true;
    Readback capture(queue.Get(), failures_dir, [&](const std::string& warning) { warnings.push_back(warning); },
        mc::cinematic::director::WritePngFile, [&](ID3D12Resource* resource, void** data) {
          return drop ? E_FAIL : resource->Map(0, nullptr, data);
        });
    for (int i = 0; i < 2; ++i) { capture.Record(valid.Get()); wait_queue(); capture.Poll(); }
    check(capture.Written() == 0 && warnings.size() == 1 && warnings[0].find("map GPU readback") != std::string::npos,
          "dropped readback is logged once and consumes no slot");
    drop = false; capture.Record(valid.Get()); wait_queue(); capture.Poll();
    check(capture.Written() == 1 && std::filesystem::exists(failures_dir / "xess-present-0.png"),
          "a successful readback reuses the dropped slot");
    std::filesystem::remove(failures_dir / "xess-present-0.png");
  }
  if (valid) {
    std::printf("Checking PNG failure\n");
    std::vector<std::string> warnings;
    bool fail = true;
    Readback capture(queue.Get(), failures_dir, [&](const std::string& warning) { warnings.push_back(warning); },
        [&](const std::string& path, const uint8_t* pixels, uint32_t width, uint32_t height, size_t stride, bool bgra, std::string* error) {
          if (fail) { *error = "injected write failure"; return false; }
          return mc::cinematic::director::WritePngFile(path, pixels, width, height, stride, bgra, error);
        });
    for (int i = 0; i < 2; ++i) { capture.Record(valid.Get()); wait_queue(); capture.Poll(); }
    check(capture.Written() == 0 && warnings.size() == 1 && warnings[0].find("injected write failure") != std::string::npos,
          "PNG write failure is logged once and consumes no slot");
    fail = false; capture.Record(valid.Get()); wait_queue(); capture.Poll();
    check(capture.Written() == 1 && std::filesystem::exists(failures_dir / "xess-present-0.png"),
          "a successful PNG write reuses the failed slot");
    std::filesystem::remove(failures_dir / "xess-present-0.png");
  }
  if (valid) {
    std::printf("Checking unavailable output folder\n");
    std::vector<std::string> warnings;
    Readback capture(queue.Get(), failures_dir, [&](const std::string& warning) { warnings.push_back(warning); });
    capture.Record(valid.Get());
    std::filesystem::remove(failures_dir / "xess-present-capture.arm");
    std::filesystem::remove(failures_dir);
    std::ofstream(failures_dir).put('x');
    wait_queue(); capture.Poll();
    check(capture.Written() == 0 && warnings.size() == 1 && warnings[0].find("PNG write failed") != std::string::npos,
          "unavailable output folder is logged and consumes no slot");
    std::filesystem::remove(failures_dir);
    std::filesystem::create_directory(failures_dir);
    std::ofstream(failures_dir / "xess-present-capture.arm").put('1');
    capture.Record(valid.Get()); wait_queue(); capture.Poll();
    check(capture.Written() == 1 && std::filesystem::exists(failures_dir / "xess-present-0.png"),
          "a restored output folder reuses the failed slot");
    std::filesystem::remove(failures_dir / "xess-present-0.png");
  }
  if (valid) {
    std::vector<std::string> warnings;
    bool throw_now = true;
    Readback capture(queue.Get(), failures_dir, [&](const std::string& warning) { warnings.push_back(warning); },
        [&](const std::string& path, const uint8_t* pixels, uint32_t width, uint32_t height, size_t stride, bool bgra, std::string* error) {
          if (throw_now) throw std::runtime_error("writer exception");
          return mc::cinematic::director::WritePngFile(path, pixels, width, height, stride, bgra, error);
        });
    capture.Record(valid.Get()); wait_queue(); capture.Poll();
    check(capture.Written() == 0 && warnings.size() == 1 && warnings[0].find("exception") != std::string::npos,
          "PNG exception is logged and consumes no slot");
    throw_now = false; capture.Record(valid.Get()); wait_queue(); capture.Poll();
    check(capture.Written() == 1 && std::filesystem::exists(failures_dir / "xess-present-0.png"),
          "a PNG exception leaves its slot reusable");
    std::filesystem::remove(failures_dir / "xess-present-0.png");
  }
  valid.Reset();
  std::filesystem::remove(failures_dir / "xess-present-capture.arm");
  std::filesystem::remove(failures_dir);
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
