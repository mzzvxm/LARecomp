#pragma once
// ===========================================================================
// MCLA GPU renderer -- the swap chain
// ===========================================================================
// The window's presentation surface: Plume swap chain, one framebuffer and one
// "render finished" semaphore per back buffer. A semaphore per image, not per
// frame slot, because a binary semaphore may not be re-signalled while a wait
// on it is outstanding, and re-acquiring the image is what proves the wait is
// done (reblue gpu/device.h render_semaphores, reeot BuildSwapFramebuffers).
//
// kFramesInFlight + 1 back buffers with maxFrameLatency = kFramesInFlight: a
// flip-model chain needs one image beyond the frames in flight so acquiring
// the next never waits on scan-out, and without a valid latency the D3D12
// present blocked inside vsync (reblue bd74ef0).
//
// Exactly one swap chain may exist on a window (DXGI flip model), which is why
// mcla_gpu mode never creates the SDK's D3D12Presenter.
//
// DLSS frame generation (dlss_frame_generation.h) needs the chain to be NVIDIA Streamline's own proxy
// chain: SetFactoryWrapper gives the chain's creation a wrapper of the DXGI factory to make it with
// (D3D12; Vulkan's chains are Streamline's when its frame generation plugin is loaded), and
// RecreateOn's `between` runs after the old chain is gone and before the new one is made, which is
// where the plugin is unloaded again when frame generation goes off.
//
// The format is B8G8R8A8_UNORM, or R10G10B10A2_UNORM in the HDR10 colour space when
// Options::output asks and the display accepts it (hdr.h). It is chosen in Initialize and changes only
// in Recreate (mcla_gpu_hdr is live, Renderer::SwitchHdr): what draws into the back buffer (the
// present pass, the overlay) keeps its pipelines for FormatFor(false) and FormatFor(true) and is
// told which set to use.
//
// The queue the chain is made on is the device's render queue, or the present queue of frame
// generation (frame_generation.h) while it runs: a present made on the render queue sits behind the
// frame that follows it, and the pacer thread presents on a queue of its own. RecreateOn moves the
// chain from one to the other.
//
// Threading: Initialize on the lifecycle thread before the render thread
// starts; everything else on the render thread (Recreate at a frame boundary, with the GPU idle),
// except that while frame generation runs the pacer thread calls Acquire, Present and the readers of
// the back buffers (texture, framebuffer, render_semaphore) and the render thread does not: the three
// calls that need the chain to themselves (Acquire, Present, SetHdrMetadata) hold a lock, and
// Rebuild, Recreate and RecreateOn are called with the pacer paused.
// ===========================================================================

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include <plume_render_interface.h>

#include "output_policy.h"
#include "present_rules.h"
#if defined(LARECOMP_GPU_HAS_METAL)
#include "metal_frame_log.h"
#endif

namespace mcla::gpu {

class Device;
class FrameRing;
class XessFrameInputs;
namespace latency { class XellReducer; struct FrameId; }
namespace backend {
struct PresentStatistics;
}

class SwapChain {
 public:
  struct Options {
    bool vsync = false;
    // DXGI frame-latency waitable object / VK_KHR_present_wait. Only honoured
    // when the device reports it. Note Plume's D3D12 present uses sync
    // interval 0 whenever present wait is on (plume_d3d12.cpp
    // D3D12SwapChain::present), so vsync then comes from the wait alone.
    bool present_wait = false;
    // Try an HDR10 swap chain first (hdr.h Wanted). When Plume cannot make one for this window
    // the SDR one is made, with a log line.
    PresentOutput output = PresentOutput::kSdr;
    bool test_d3d12_latency_one = false;
  };

  SwapChain();
  ~SwapChain();
  SwapChain(const SwapChain&) = delete;
  SwapChain& operator=(const SwapChain&) = delete;

  // The device-only capability check does not create a window or swap chain.
  static void ProbeXessHeadless(Device& device);

  bool Initialize(Device& device, plume::RenderWindow window, const Options& options);
  // The GPU must be idle with respect to the back buffers (FrameRing::WaitIdle).
  void Shutdown();

  // The back buffer's format for an SDR (false) or an HDR10 (true) chain.
  static constexpr plume::RenderFormat FormatFor(bool hdr10) {
    return hdr10 ? plume::RenderFormat::R10G10B10A2_UNORM : plume::RenderFormat::B8G8R8A8_UNORM;
  }

  enum class Recreated : uint8_t {
    kChanged,  // the chain is made in the format asked for
    kKept,     // the chain is made again in the format it had: the other one was refused
    kLost,     // no chain could be made; Recreate is asked again later (lost())
  };
  // Makes the chain again for `output` at the window's size,
  // with the requested vsync: the old chain is destroyed first (a window has one flip-model chain, and
  // on Vulkan one chain per surface), so the caller has waited the GPU idle (FrameRing::WaitIdle) and
  // holds latency::SwapChainChange. native() is another object afterwards. When the new format is
  // refused (the output does not present HDR10) the old one is made again: kKept, with the reason
  // logged; the other values are in the enum. Anything that drew into the old back buffers (the
  // framebuffers, the semaphores) is gone with it.
  Recreated Recreate(PresentOutput output, bool vsync);
  // The same on the queue `queue` (null: the device's render queue), which stays the chain's from
  // then on, with `vsync` as the presentation mode. The old chain is destroyed first, as above.
  Recreated RecreateOn(plume::RenderCommandQueue* queue, PresentOutput output, bool vsync,
                       const std::function<void()>& between = {});
  // Leaves the device, window and queue in place for recovery. Like Recreate,
  // requires idle back buffers and a latency swap-chain change scope.
  bool ReleaseNativeChain();
  // D3D12: the wrapper of the DXGI factory the next chains are made with (dlss::UpgradeFactory), or
  // null: Plume's own. Takes effect for the chains made from now on.
  void SetFactoryWrapper(bool (*wrap)(void** factory)) { factory_wrapper_ = wrap; }
  // The chain was made through the wrapper (D3D12): it is Streamline's own proxy chain.
  bool through_wrapper() const { return through_wrapper_; }
  bool using_xess_proxy() const { return xess_proxy_ != nullptr; }
  uint32_t XessConfiguredMultiplier() const;
  bool XessMultiplierNeedsChange(int requested) const;
  bool UpdateXessMultiplier(int requested);
  // Prepare the SDK and XeLL before replacing the current chain. True means
  // a replacement was attempted, including fallback to a plain chain.
  bool InstallXessProxy(bool vsync);
  void RecreateXessProxy(const std::function<std::shared_ptr<latency::XellReducer>()>& replace_xell);
  // The tag list is submitted before the corresponding present. An incomplete
  // frame invalidates the pending token and is presented without generation.
  void TagXessFrame(plume::RenderCommandList* list, const XessFrameInputs& inputs,
                    const latency::FrameId& id);
  bool BeforeXessPresent(const latency::FrameId& id, bool latency_ready);
  void AfterXessPresent();
  // Recreate found no chain to make: the renderer calls it again until one exists. Nothing is
  // presented meanwhile (empty() is true).
  bool lost() const { return device_ != nullptr && !swap_chain_; }

  // Compare the live window and present mode with the buffers, including backend failures.
  bool NeedsRebuild() const;
  bool recovery_requested() const { return recovery_requested_.load(std::memory_order_acquire); }
  // Resizes to the window. The caller has waited the GPU idle. Returns false
  // when the window has no area (minimised) or the backend refused; the chain
  // is then empty() until a later rebuild succeeds. If DXGI lost its native
  // buffers and cannot resize again, lost() sends the renderer to Recreate.
  bool Rebuild();
  bool empty() const;

  // Acquires the next back buffer, signalling `signal` when it is writable.
  // On failure the caller can rebuild and retry once. An unavailable image
  // leaves the chain intact. Only kAcquired signals the Vulkan semaphore.
  AcquireResult Acquire(plume::RenderCommandSemaphore* signal, uint32_t* image,
                        PresentPath path = PresentPath::kDefault);
  // Presents `image` once its render-finished semaphore is signalled. DXGI
  // nowait can drop the present when the compositor is busy.
  // Optionally record the time of the backend call after acquiring the chain.
  PresentResult Present(uint32_t image, PresentPath path = PresentPath::kDefault,
                        int64_t* present_at = nullptr
#if defined(LARECOMP_GPU_HAS_METAL)
                        , const metal_frame_log::Token& metal_log = {}, bool generated = false,
                        const metal_frame_log::CopyToken& metal_copy = {}
#endif
                        );

  void SetVsync(bool vsync);
  void RefreshPresentTopology();
  PresentTopology present_topology() const { return present_topology_; }
  uint64_t display_revision() const { return display_revision_; }
  bool present_wait_enabled() const { return present_wait_; }
  void WaitForPresentSlot();  // no-op unless present wait is active
  // HDR10 chains: what the display is told about the content (the peak). False otherwise, or when
  // the backend cannot pass it on.
  bool SetHdrMetadata(const plume::RenderHdrMetadata& metadata);

  // The presentation's own report on its presents (backend.h); false without a
  // chain or on a backend that has none.
  bool QueryPresentStatistics(backend::PresentStatistics& out) const;

  plume::RenderTexture* texture(uint32_t image) const;
  // Plume's chain, for the vendor's latency reducer to name (latency_vulkan.cpp).
  plume::RenderSwapChain* native() const { return swap_chain_.get(); }
  plume::RenderFramebuffer* framebuffer(uint32_t image) const {
    return framebuffers_[image].get();
  }
  plume::RenderCommandSemaphore* render_semaphore(uint32_t image) const {
    return render_semaphores_[image].get();
  }
  uint32_t image_count() const { return static_cast<uint32_t>(framebuffers_.size()); }
  uint32_t width() const;
  uint32_t height() const;
  plume::RenderFormat format() const { return format_; }
  // The window the chain presents to, for what is asked of the display it is on.
  plume::RenderWindow window() const { return window_; }
  // The active mode: the Vulkan chain changes its presentation mode at the next rebuild.
  bool vsync_enabled() const { return swap_chain_ && swap_chain_->isVsyncEnabled(); }
  PresentOutput output() const { return output_; }
  // Scene and UI content mode. The physical format is available through format().
  bool hdr() const { return UsesNativeHdr(output_); }
  bool sdr_transport() const { return output_ == PresentOutput::kSdrPaperWhite; }

 private:
  static constexpr plume::RenderFormat kSdrFormat = plume::RenderFormat::B8G8R8A8_UNORM;

  plume::RenderCommandQueue* Queue() const;
  // Makes swap_chain_ (HDR10 when requested and accepted, otherwise SDR), its per-image
  // objects and logs it; false (logged) when no chain could be made, with swap_chain_ empty.
  bool MakeChain(PresentOutput output);
  bool InitializeBackBuffers(uint32_t latency);
  bool BuildPerImageObjects();

  Device* device_ = nullptr;
  // The queue the chain is made on (null: the device's).
  plume::RenderCommandQueue* queue_ = nullptr;
  // Held by Acquire, Present and SetHdrMetadata: the chain wants one thread at a time in each.
  std::mutex use_mutex_;
  // Acquire and Present can fail on the pacer thread even when the window size stays the same.
  std::atomic<bool> recovery_requested_{false};
  plume::RenderWindow window_{};
  bool vsync_ = false;  // what the next chain starts with
  plume::RenderFormat format_ = kSdrFormat;
  PresentOutput output_ = PresentOutput::kSdr;
  struct XessProxy;
  std::unique_ptr<XessProxy> xess_proxy_;
  std::unique_ptr<plume::RenderSwapChain> swap_chain_;
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> framebuffers_;
  std::vector<std::unique_ptr<plume::RenderCommandSemaphore>> render_semaphores_;
  bool present_wait_ = false;
  bool test_d3d12_latency_one_ = false;
  PresentTopology present_topology_ = PresentTopology::kUnknown;
  uint64_t display_revision_ = 0;
#if defined(_WIN32)
  struct DisplayProbe;
  std::unique_ptr<DisplayProbe> display_probe_;
#endif
  bool (*factory_wrapper_)(void** factory) = nullptr;
  bool through_wrapper_ = false;
};

}  // namespace mcla::gpu
