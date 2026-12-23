#ifndef REXGLUE_HAS_XEO3_TARGET
// ===========================================================================
// MCLA graphics guest hooks — SINGLE OWNER
// ===========================================================================
// A rex_sub_* weak-symbol override can only be defined once per binary, and
// two subsystems need these interception points:
//
//   - the Milestone 0 passive probe (src/native_probe/, cvar mcla_gfx_probe)
//   - the Native Graphics Runtime  (src/native_gfx/,   cvar mcla_native_gfx)
//
// So every graphics hook body lives here and dispatches to both. Behavior
// with both cvars off is a byte-for-byte pass-through.
//
// Hooked functions (all confirmed by decompilation during Milestone 0):
//   sub_8241D620  D3DDevice_DrawIndexedVertices(dev, prim, baseVtx, startIdx, count)
//   sub_8241D230  D3DDevice_DrawVertices(dev, prim, startVertex, count)
//   sub_8241CD88  D3DDevice_BeginVertices(dev, prim, count, stride) — NOT a
//                 draw. It ALLOCATES a command-buffer region and returns its
//                 address in r3; the caller then writes the vertices into it.
//                 Reading the data here yields uninitialised memory.
//   sub_8241D220  D3DDevice_EndVertices(dev) — commits the write pointer
//                 (dev+48 = dev+13444). This is the moment the vertices exist
//                 and the draw becomes real, so it is the hook that matters.
//   sub_8217A470  rage::grcDevice::BeginTiledRendering
//   sub_8241BE78  D3DDevice_BeginTiling
//   sub_8217B430  rage::grcDevice::EndTiledRendering
//   sub_8241C308  D3DDevice_EndTiling (the resolve)
//   sub_8217B7B0  rage::grcDevice::EndFrame (frame boundary)
//   sub_82410C50  D3DDevice_CreateTexture — header + base pixels + mip pixels
//   sub_82421CA0  D3DResource_Lock — the one funnel every lock reaches
//   sub_82412990  D3DDevice_BlockUntilIdle — fence wait plus a raw spin on
//                 dev+11008 that only a real GPU ever clears
//   sub_82426468  D3DDevice_InitializeEngines — registers the guest's graphics
//                 interrupt handler (sub_82411478) and owns the flip queue
//   sub_82421F38  D3DResource_Unlock — the one funnel every unlock reaches;
//                 carries the guest's own dirty range
//   sub_82177CB0  grcTextureFactoryXenon::DestroyTexture(D3DTexture**) — the one
//                 funnel every texture teardown passes through
//   sub_82184458  grcTextureXenon::grcTextureXenon(datResource&) — the road every
//                 STREAMED texture takes; nothing is created, the embedded header
//                 is only fixed up
//   sub_82419E98  D3DDevice_Swap (only caller of VdSwap)
//   sub_82420BA8  D3DDevice_Resolve (EDRAM -> main memory; the only way a
//                 rendered image becomes samplable, so the only place a
//                 texture fetch address can be tied to a render target)
//   Plume renderer (mcla_gpu) only:
//   sub_824194C0  ClearF, the funnel every clear reaches
//   sub_82411CD0  GPU fence insertion (the EVENT_WRITE pair)
//   sub_82411E98  D3DDevice_BlockOnFence (timed)
//   sub_82425C18  the "GPU is hung" detector (reports instead of trapping)
//   sub_8260EFD0  the end of the post chain: the scene is composed when it
//                 returns, before anything copies it
//   sub_824302F0  D3DQuery::Issue's sample count event (begin or end of an occlusion
//                 query; the sun's glare), sub_8241E088 D3DQuery::GetData: the
//                 query's count is made by the host (src/gpu/occlusion.h)
// ===========================================================================

#include <chrono>
#include <cstdint>
#include <cstring>

#include "settings/larecomp_settings.h"
#include <rex/ppc/hook.h>
#include <rex/ppc/recompiled_code.h>

#include "../native_probe/mcla_gfx_probe.h"
#include <cstdio>

#include "guest/guest_constants.h"
#include "guest/guest_resources.h"
#include "guest/guest_fence.h"
#include "guest/render_state.h"
#include "guest/texture_ownership.h"
#include "guest/vblank_probe.h"
#include "guest/d3d_structs.h"
#include "nocp/nocp_app.h"
#include "guest/texture_registry.h"
#include "native_gfx.h"
#include "telemetry.h"
#if defined(LARECOMP_HAS_GPU)
#include "../gpu/gpu.h"
#include "../gpu/texture_names.h"
#endif
#include "mc_engine/core/draw_stats.h"
#include "mc_engine/hooks/car_damage_texture_hooks.h"
#include "mc_engine/hooks/freed_textures_hooks.h"
#include "mc_engine/hooks/guest_timing.h"
#include "../mc_engine/hooks/display_gamma.h"
#include "mc_engine/hooks/vinyl_trace.h"
#include "guest/resource_lock.h"
#include "guest/car_model_list.h"

// Defined in native_gfx.cpp at global scope, so the declaration goes here at
// global scope too. Read directly rather than through Active(), which latches
// its failure and would be the wrong thing to touch this early.

REX_EXTERN(__imp__D3DDevice_DrawIndexedVertices);
REX_EXTERN(__imp__D3DDevice_DrawVertices);
REX_EXTERN(__imp__D3DDevice_BeginVertices);
REX_EXTERN(__imp__D3DDevice_EndVertices);
REX_EXTERN(__imp__grcDevice_BeginTiledRendering);
REX_EXTERN(__imp__D3DDevice_BeginTiling);
REX_EXTERN(__imp__grcDevice_EndTiledRendering);
REX_EXTERN(__imp__D3DDevice_EndTiling);
REX_EXTERN(__imp__grcDevice_EndFrame);
REX_EXTERN(__imp__D3DDevice_Swap);
REX_EXTERN(__imp__D3DDevice_Resolve);
REX_EXTERN(__imp__grcTextureXenon_Init);
REX_EXTERN(__imp__grcTextureXenon_ResourceCtor);
REX_EXTERN(__imp__grcTextureFactoryXenon_DestroyTexture);
REX_EXTERN(__imp__D3DResource_Lock);
REX_EXTERN(__imp__D3DDevice_InitializeEngines);
REX_EXTERN(__imp__D3DDevice_BlockUntilIdle);
REX_EXTERN(__imp__rex_sub_82421F38);
REX_EXTERN(__imp__rex_sub_824195E8);
#if defined(LARECOMP_HAS_GPU)
REX_EXTERN(__imp__rex_sub_824194C0);
REX_EXTERN(__imp__rex_sub_82411CD0);
REX_EXTERN(__imp__rex_sub_82425C18);
REX_EXTERN(__imp__D3DDevice_BlockOnFence);
REX_EXTERN(__imp__rex_sub_8260EFD0);
REX_EXTERN(__imp__rex_sub_824302F0);
REX_EXTERN(__imp__rex_sub_8241E088);
#endif
REX_EXTERN(__imp__D3DDevice_CreateTexture);
REX_EXTERN(__imp__grcTextureXenon_dtor);

// D3DDevice_Clear(dev, Count, pRects, Flags, Color, Z, Stencil, ...) --
// sub_824195E8, the single funnel every guest clear reaches. grcDevice::Clear
// (sub_82178370) is the only caller and it builds Flags itself: 0xF for the
// four colour targets, 0x10 depth, 0x20 stencil, with Colour a D3DCOLOR in r7.
// Z rides in fp1, so its GPR slot (r8) is reserved and carries nothing.
//
// Observed BEFORE the original: in no-CP mode the original writes a clear into
// a command stream nothing consumes, so there is no ordering to preserve here.
// The bound surfaces are read here too: the clear is consumed by the next draw,
// and only they can tell whether that draw is on the surface being cleared.
extern "C" REX_FUNC(rex_sub_824195E8) {
  mcla::native_gfx::nocp::NoteHook("rex_sub_824195E8");
  if (larecomp::settings::mcla_native_gfx.Get()) {
    const mcla::native_gfx::BoundSurfaces bound =
        mcla::native_gfx::ReadBoundSurfaces(base, ctx.r3.u32);
    mcla::native_gfx::NoteGuestClear(ctx.r6.u32, ctx.r7.u32, static_cast<float>(ctx.f1.f64),
                                     ctx.r9.u32, bound.color0, bound.depth);
  }
  __imp__rex_sub_824195E8(ctx, base);
}

#if defined(LARECOMP_HAS_GPU)
// ClearF -- sub_824194C0(dev, Flags, pRect, pColor, Z, Stencil): r3 device, r4
// flags (0xF colour targets, 0x10 depth, 0x20 stencil), r5 rectangle or 0 for
// the whole surface, r6 four floats, f1 Z, r8 stencil. The funnel EVERY clear
// reaches: D3DDevice_Clear above calls it once per rectangle, while
// D3DDevice_BeginTiling and the predicated Z pass (sub_8241C7C0) call it
// directly, so the Clear hook never sees those.
//
// For the Plume renderer (mcla_gpu) only. Bracketed: before the original, the
// device state it reads -- the whole-surface rectangle depends on the surface
// cache its own flush updates; after it, the registers it flushed.
extern "C" REX_FUNC(rex_sub_824194C0) {
  mcla::native_gfx::nocp::NoteHook("rex_sub_824194C0");
  const uint32_t dev = ctx.r3.u32;
  const uint32_t flags = ctx.r4.u32;
  const uint32_t rect = ctx.r5.u32;
  const uint32_t color = ctx.r6.u32;
  const float z = static_cast<float>(ctx.f1.f64);
  const uint32_t stencil = ctx.r8.u32;
  const uint32_t caller = static_cast<uint32_t>(ctx.lr);
  const mcla::gpu::GuestCallToken gpu_token =
      mcla::gpu::BeforeGuestEvent(base, dev, mcla::gpu::GuestEvent::kClear, 0);
  __imp__rex_sub_824194C0(ctx, base);
  mcla::gpu::AfterGuestClear(gpu_token, base, dev, caller, flags, rect, color, z, stencil);
}
#endif

// --- texture identity ------------------------------------------------------

// grcTextureXenon::Init(this, const char* name, image, flags)
//
// The funnel both texture creation roads pass through -- the placed one, which
// binds a header over memory a streamed resource already owns, and the
// allocated one, which goes to D3DDevice_CreateTexture. Observed AFTER the
// original: the D3DTexture at this+28 does not exist until it returns.
//
// This is the site resource ownership will take over. For now it only reads.
extern "C" REX_FUNC(grcTextureXenon_Init) {
  mcla::native_gfx::nocp::NoteHook("grcTextureXenon_Init");
  const uint32_t grc_texture = ctx.r3.u32;
  const uint32_t name = ctx.r4.u32;
  __imp__grcTextureXenon_Init(ctx, base);
  // Ownership first: it can move the D3DTexture into the runtime's own
  // guest-visible heap, and the registry has to record the address the game
  // will actually be using from here on.
  mcla::native_gfx::AdoptInitTexture(base, grc_texture);
  mcla::native_gfx::NoteTextureCreated(base, grc_texture, name);
#if defined(LARECOMP_HAS_GPU)
  // The name the NATIVE renderer's texture dumps carry, whichever renderer runs.
  mcla::gpu::texture_names::NoteInit(base, grc_texture, name);
#endif
}

// grcTextureXenon::grcTextureXenon(datResource&) -- sub_82184458.
//
// The road every STREAMED texture takes. Nothing is created here: the object
// arrives inside the resource block and the constructor only re-points it at
// where the block actually landed. It writes the vtable, adds the resource
// base to grc+24 (name) and grc+28 (the D3DTexture), then patches the two page
// fields inside the fetch constant itself -- D3DTexture+32 (base) and +48
// (mip) -- through the same fixup table that reports "Invalid fixup, address
// is neither virtual nor physical" when a page is neither.
//
// Observed AFTER the original, because before it the pointers are still file
// offsets. This is the hook that was missing while the registry sat frozen at
// the 111 textures Init builds during boot.
extern "C" REX_FUNC(grcTextureXenon_ResourceCtor) {
  mcla::native_gfx::nocp::NoteHook("grcTextureXenon_ResourceCtor");
  const uint32_t grc_texture = ctx.r3.u32;
  __imp__grcTextureXenon_ResourceCtor(ctx, base);
  mc::car_damage::TextureConstructed(grc_texture);
  // No Active() gate here, deliberately. Active() lazily initializes the whole
  // runtime and LATCHES failure, and a streamed texture can be deserialized
  // long before the graphics system is up -- one early call would disable
  // native_gfx for the rest of the session. The registry gates itself on its
  // own cvar, exactly as the Init hook above does.
  mcla::native_gfx::NoteTextureFromResource(base, grc_texture);
#if defined(LARECOMP_HAS_GPU)
  // Still inside the resource's fixup: r13's datResource names the dictionary.
  mcla::gpu::texture_names::NoteResource(base, grc_texture, ctx.r13.u32);
#endif
}

// grcTextureFactoryXenon::DestroyTexture(D3DTexture** ppTexture) -- sub_82177CB0.
//
// Takes the ADDRESS of the field holding the pointer, not the pointer: it
// reads *ppTexture, frees it (D3DResource_Release when Common & 0x100000, the
// raw allocator otherwise) and writes 0 back. Every teardown route ends here,
// which makes it the one place that can guarantee the guest allocator is only
// ever handed blocks it produced.
//
// Observed BEFORE the original: afterwards the slot is zero and the block is
// gone.
extern "C" REX_FUNC(grcTextureFactoryXenon_DestroyTexture) {
  mcla::native_gfx::nocp::NoteHook("grcTextureFactoryXenon_DestroyTexture");
  mcla::native_gfx::ReleaseOwnedTextureSlot(base, ctx.r3.u32);
  __imp__grcTextureFactoryXenon_DestroyTexture(ctx, base);
}

// grcTextureXenon::~grcTextureXenon(this, deleting). Observed BEFORE the
// original, which is the last moment this+28 still points at the D3DTexture.
extern "C" REX_FUNC(grcTextureXenon_dtor) {
  mcla::native_gfx::nocp::NoteHook("grcTextureXenon_dtor");
  mcla::native_gfx::NoteTextureDestroyed(base, ctx.r3.u32);
#if defined(LARECOMP_HAS_GPU)
  mcla::gpu::texture_names::NoteDestroyed(base, ctx.r3.u32);
#endif
  // Hand the header back BEFORE the original runs: DestroyTexture frees the
  // block through the guest allocator that produced it, and that allocator
  // knows nothing about the runtime's heap.
  mcla::native_gfx::ReleaseOwnedTexture(base, ctx.r3.u32);
  // Clears the car damage objects that point here, after any draw of them ends.
  mc::car_damage::TextureDestroying(base, ctx.r3.u32);
  // Empties the effect slots that still hold it, so none releases it afterwards.
  mc::freed_textures::TextureDestroying(base, ctx.r3.u32);
  __imp__grcTextureXenon_dtor(ctx, base);
}

// --- vblank / flip ---------------------------------------------------------

// D3DDevice_InitializeEngines(device) -- sub_82426468. Registers the guest's
// graphics interrupt handler:
//
//   VdInitializeEngines(0x1B540000, sub_82425D78, 0, ...)
//   VdSetGraphicsInterruptCallback(sub_82411478, device)
//
// so the callback is a constant and the device is r3. Both are what a runtime
// with no command processor has to drive itself: with config.graphics =
// nullptr the SDK's Vd export drops the registration on the floor and no
// vblank is ever delivered.
//
// Observed AFTER the original, read-only.
extern "C" REX_FUNC(D3DDevice_InitializeEngines) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_InitializeEngines");
  const uint32_t device = ctx.r3.u32;
  __imp__D3DDevice_InitializeEngines(ctx, base);
  mcla::native_gfx::NoteGraphicsEnginesInitialized(base, device);
}

// D3DDevice_BlockUntilIdle -- sub_82412990. Waits for everything submitted to
// finish:
//
//   BlockOnFence(dev, dev[10908], 4, 0, 0);   // the issued fence
//   while ( dev[11008] ) ;                    // then a raw spin, no sleep
//
// The fence half is satisfied by the vblank thread retiring fences. The spin
// is not: dev+11008 is cleared by the GPU side, and in this mode there is no
// GPU side. Measured: the title released from the fence, ran a little further
// (ring kicks 4 -> 8, 63 fences issued) and then stopped dead with the fence
// pair fully caught up -- which is exactly this spin.
//
// With no command processor, "block until the GPU is idle" is trivially true:
// nothing was ever handed to a GPU. So the whole call goes away. This is the
// same answer reblue reached (REX_STUB(D3DDevice_BlockUntilIdle)).
//
// Except under the Plume renderer (mcla_gpu), which does execute the guest's
// work on its render thread and owns the retired fence: there
// idle is real, and the wait is the original's own -- BlockOnFence on the
// issued fence, which kicks, inserts a fence the capture records, and waits
// until the render thread executes it. Left out are only the WAIT_UNTIL packet
// (for a command processor that does not exist) and the dev+11008 spin.
#if defined(LARECOMP_HAS_GPU)
// D3DDevice_BlockOnFence(dev, fence, ...) -- sub_82411E98, the wait every
// resource lock, destroy, the swap and BlockUntilIdle go through. Under the
// Plume renderer it is the guest waiting for the render thread, so a call whose
// fence is pending at entry is timed (gpu.h NoteGuestFenceWait). Pass-through
// otherwise.
extern "C" REX_FUNC(D3DDevice_BlockOnFence) {
  if (!mcla::gpu::RetiresGuestFences()) {
    __imp__D3DDevice_BlockOnFence(ctx, base);
    return;
  }
  const mcla::native_gfx::GuestFenceState fence =
      mcla::native_gfx::ReadFenceState(base, ctx.r3.u32);
  if (!fence.valid || mcla::native_gfx::IsFenceRetired(fence, ctx.r4.u32)) {
    __imp__D3DDevice_BlockOnFence(ctx, base);
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  __imp__D3DDevice_BlockOnFence(ctx, base);
  mcla::gpu::NoteGuestFenceWait(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now() - start)
                                             .count()));
}
#endif

extern "C" REX_FUNC(D3DDevice_BlockUntilIdle) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_BlockUntilIdle");
#if defined(LARECOMP_HAS_GPU)
  if (mcla::gpu::RetiresGuestFences()) {
    // BlockOnFence(dev, dev[10908], 4, 0, 0), as sub_82412990 calls it.
    const mcla::native_gfx::GuestFenceState fence =
        mcla::native_gfx::ReadFenceState(base, ctx.r3.u32);
    if (fence.valid) {
      ctx.r4.u64 = fence.issued;
      ctx.r5.u64 = 4;
      ctx.r6.u64 = 0;
      ctx.r7.u64 = 0;
      D3DDevice_BlockOnFence(ctx, base);
    }
    return;
  }
#endif
  if (mcla::native_gfx::nocp::WantNoCommandProcessor()) {
    return;
  }
  __imp__D3DDevice_BlockUntilIdle(ctx, base);
}

#if defined(LARECOMP_HAS_GPU)
// GPU fence insertion -- sub_82411CD0(dev, cmdbuf): writes the EVENT_WRITE pair
// (the retired fence = dev[10908] before the increment, and the ring
// consumption) into the command buffer, advances dev[10908] by 2 and returns
// the new write pointer. Called by Submit (sub_82412588) and by the end of
// tiled rendering (sub_8242FEF8); the only place a fence is inserted at run
// time. For the Plume renderer: the value is read before the
// original and handed over after it, where the capture decides whether it is
// on. Pass-through otherwise.
extern "C" REX_FUNC(rex_sub_82411CD0) {
  mcla::native_gfx::nocp::NoteHook("rex_sub_82411CD0");
  if (!mcla::gpu::Enabled()) {
    __imp__rex_sub_82411CD0(ctx, base);
    return;
  }
  const uint32_t dev = ctx.r3.u32;
  const mcla::native_gfx::GuestFenceState before = mcla::native_gfx::ReadFenceState(base, dev);
  __imp__rex_sub_82411CD0(ctx, base);
  if (before.valid) {
    mcla::gpu::OnGuestFenceInserted(dev, before.issued);
  } else if (mcla::gpu::RetiresGuestFences()) {
    REXLOG_ERROR("[gpu] fence inserted on device {:#010x} whose fence pair is unreadable; it "
                 "cannot be retired and a guest wait on it will not end",
                 dev);
  }
}

// The end of the post chain -- sub_8260EFD0(postfx), called only by the post
// object's bucket-28 draw sub_82307618 (vtable 0x820429A0 +8):
// after the tone map into the UI target and the halos, before that draw's
// last step, the copy of the UI target into a texture (the factory's +0x10
// with r4 = 1) when mgr+375 is set -- the pause, the photo mode and the garage
// draw their UI on that copy in another target. When this returns, the
// scene's image is composed and nothing has read it yet; what the frame draws
// next is screen-space. For the Plume renderer: a composite record after the
// original. Pass-through otherwise.
extern "C" REX_FUNC(rex_sub_8260EFD0) {
  mcla::native_gfx::nocp::NoteHook("rex_sub_8260EFD0");
  __imp__rex_sub_8260EFD0(ctx, base);
  if (mcla::gpu::Enabled()) {
    mcla::gpu::OnGuestSceneComposited(0x10000000u);  // bucket 28's bit
  }
}

// The guest's "GPU is hung" detector -- sub_82425C18(dev), called only from the
// fence spin (sub_82412F98) after ~5000 ticks without the retired value
// moving. It prints and __traps outside the crash-dump mode; returning 0 makes
// the spin reset its clock and keep waiting. Under the Plume renderer the
// render thread is the GPU and can legitimately be busy that long (the first
// time it creates a scene's pipelines), so it reports and keeps waiting.
extern "C" REX_FUNC(rex_sub_82425C18) {
  mcla::native_gfx::nocp::NoteHook("rex_sub_82425C18");
  if (mcla::gpu::Enabled()) {
    mcla::gpu::OnGuestGpuHangCheck(base, ctx.r3.u32);
    ctx.r3.u64 = 0;
    return;
  }
  __imp__rex_sub_82425C18(ctx, base);
}

// The sample count event of an occlusion query -- sub_824302F0(device, query,
// is_begin), called only by D3DQuery::Issue (sub_8241DE08) for a query of type 9,
// and the only function that emits an EVENT_WRITE_ZPD. With no command processor
// nothing runs that packet, so no count was ever written to the query's record and the
// game's read of it (the sun's glare: how many samples of the sun pass the depth test)
// said "not finished" for ever. Before the original, which reads nothing this writes:
// for the Plume renderer the hook zeroes the begin snapshots, or stores the sentinel in
// the end snapshot, and queues the begin or end record that makes the host count the draws
// between them. Pass-through otherwise.
extern "C" REX_FUNC(rex_sub_824302F0) {
  mcla::native_gfx::nocp::NoteHook("rex_sub_824302F0");
  if (mcla::gpu::Enabled()) {
    mcla::gpu::OnGuestOcclusionEvent(base, ctx.r4.u32, ctx.r5.u32 != 0);
  }
  __imp__rex_sub_824302F0(ctx, base);
}

// D3DQuery::GetData(query, data, size) -- sub_8241E088, for the game's read of the sun's
// query. Before the original: a count the host has delivered for this very use of the
// query is written to its record, where the original finds it (it reads the records, and
// says "not finished" while the end snapshot holds the sentinel). Guest thread, so no
// other thread writes the guest's memory; see src/gpu/occlusion.h.
extern "C" REX_FUNC(rex_sub_8241E088) {
  mcla::native_gfx::nocp::NoteHook("rex_sub_8241E088");
  if (mcla::gpu::Enabled()) {
    mcla::gpu::OnGuestQueryGetData(base, ctx.r3.u32);
  }
  __imp__rex_sub_8241E088(ctx, base);
}
#endif

// --- texture memory --------------------------------------------------------

// These three run on the game's own threads at whatever rate it locks
// textures, so they are gated on the cvar rather than on Active(): Active()
// lazily initializes the whole runtime and LATCHES failure, and a texture lock
// can happen long before the graphics system exists.

// D3DDevice_CreateTexture(w, h, depth, levels, usage, format, pool, type)
// -- sub_82410C50. THREE guest allocations: the 52-byte header, the base pixel
// chain and, when there is one, the mip chain; the last two are written into
// the fetch constant as pages at +32 and +48. Returns the header in r3, or 0,
// which the caller turns into E_OUTOFMEMORY.
//
// Observed AFTER the original: before it there is no object to look at.
extern "C" REX_FUNC(D3DDevice_CreateTexture) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_CreateTexture");
  __imp__D3DDevice_CreateTexture(ctx, base);
  if (larecomp::settings::mcla_native_gfx.Get()) {
    mcla::native_gfx::NoteD3DTextureCreated(base, ctx.r3.u32);
  }
}

static bool TraceIsTextureResource(const uint8_t* base, uint32_t resource) {
  if (resource < 0x1000u) return false;
  const uint8_t* header =
      rex::memory::GuestPtr(const_cast<uint8_t*>(base), resource);
  if (!header) return false;
  uint32_t raw = 0;
  std::memcpy(&raw, header, sizeof(raw));
  return (__builtin_bswap32(raw) & 0xFu) == mcla::native_gfx::kBaseTypeTexture;
}

// D3DResource_Lock -- sub_82421CA0, the funnel on the way in. Same three entry
// points as the unlock side and nothing else: D3DTexture_LockRectBody
// (sub_82410440), D3DVertexBuffer_Lock (sub_82422320) and D3DIndexBuffer_Lock
// (sub_82422430). r3 is the resource.
//
// Observation only for now. This is where the guest blocks on the resource
// fence, through sub_82411E98, which is the machinery an ownership step has to
// take over before it can serve a lock itself.
extern "C" REX_FUNC(D3DResource_Lock) {
  mcla::native_gfx::nocp::NoteHook("D3DResource_Lock");
  if (larecomp::settings::mcla_native_gfx.Get()) {
    mcla::native_gfx::NoteResourceLocked(base, ctx.r3.u32, ctx.r6.u32, ctx.r9.u32,
                                         ctx.r10.u32);
    // TEMP DIAG (LOCKADDR): which guest addresses the CPU actually locks. The
    // native runtime keeps a resolve on the GPU and bridges it by address; it
    // never writes the pixels back into guest memory, the way the emulated path
    // does through SharedMemory::RangeWrittenByGpu. That difference only bites
    // if the guest READS the resolved surface, so this says whether it does.
    if (larecomp::settings::mcla_native_gfx_diag.Get()) {
      const uint32_t res = ctx.r3.u32;
      if (res >= 0x1000u) {
        uint32_t raw;
        std::memcpy(&raw, rex::memory::GuestPtr(const_cast<uint8_t*>(base), res + 0x20), 4);
        const uint32_t addr = __builtin_bswap32(raw) & ~0xFFFu;
        // Only the surfaces the GPU produced. Logging every lock filled the
        // budget with ordinary texture streaming in the 0xE5..0xE7 window and
        // never reached the question, which is whether the CPU touches a
        // RESOLVE DESTINATION -- the UI panel at 0x06C5D000 and the minimap
        // art around 0x0FA20000, in the low half of the 0xE0000000 window.
        const uint32_t low = addr & 0x1FFFFFFFu;
        const bool interesting = (low >= 0x02000000u && low < 0x08000000u) ||
                                 (low >= 0x0F800000u && low < 0x10000000u);
        static uint32_t seen[128];
        static uint32_t seen_n = 0;
        bool fresh = addr != 0 && interesting;
        for (uint32_t i = 0; i < seen_n && fresh; ++i) {
          if (seen[i] == addr) fresh = false;
        }
        if (fresh && seen_n < 128u) {
          seen[seen_n++] = addr;
          if (FILE* f = std::fopen("native_gfx_diag.txt", "ab")) {
            std::fprintf(f, "LOCKADDR res=0x%08X data=0x%08X\n", res, addr);
            std::fflush(f);
            std::fclose(f);
          }
        }
      }
    }
  }
  // The Plume renderer: a lock of a resolve destination.
  if (mcla::gpu::Enabled()) {
    mcla::gpu::OnGuestLock(ctx.r3.u32, ctx.r6.u32, ctx.r9.u32, ctx.r10.u32);
  }
  if (larecomp::vinyl_trace::Enabled() && TraceIsTextureResource(base, ctx.r3.u32)) {
    larecomp::vinyl_trace::Key key;
    if (larecomp::vinyl_trace::ParseResourceKey(ctx.r3.u32, key) &&
        larecomp::vinyl_trace::Matches(key.base_page, key.mip_page, key.width, key.height,
                                       key.format, key.mip_max_level)) {
      REXLOG_INFO(
          "[vinyl-gpu] t={} tex-lock res={:#010x} key={}x{} fmt{} base{:08x} mip{:08x} "
          "L0-{} r6={:#010x} r9={:#010x} r10={:#010x}",
          larecomp::vinyl_trace::NowMs(), ctx.r3.u32, key.width, key.height, key.format,
          key.base_page << 12, key.mip_page << 12, key.mip_max_level, ctx.r6.u32, ctx.r9.u32,
          ctx.r10.u32);
    }
  }
  // TEMP DIAG: level 0 of a locked mipped k_8_8_8_8 texture, in either renderer.
  mcla::native_gfx::DumpLockedMippedTextureForDiag(base, ctx.r3.u32, ctx.r6.u32);
  __imp__D3DResource_Lock(ctx, base);
}

// D3DResource_Unlock(resource, base_address, mip_address) -- sub_82421F38.
//
// THE funnel. Xref says exactly three thunks reach it and nothing else in the
// binary unlocks anything:
//   sub_8240F220  texture       r4 = tex+0x20 & ~0xFFF, r5 = tex+0x30 & ~0xFFF
//   sub_82422370  vertex buffer r4 = vb+0x18 & ~3,      r5 = 0
//   0x82422478    index buffer  (the chunk right after D3DIndexBuffer_Lock)
// All three tail-call, so r3/r4/r5 arrive here unchanged.
//
// Hooked here rather than at the texture thunk for two reasons. It sees every
// resource type, which is the open question -- the vertex and index buffer
// locks are virtual methods (grcVertexBufferD3D vtable off_820106BC, slots 1
// and 2), so no static analysis reaches their callers. And hooking both the
// thunk and the funnel would count textures twice.
//
// Observed BEFORE the original, and it has to be: the original resets the two
// flush words and decrements the lock count this reads.
extern "C" REX_FUNC(rex_sub_82421F38) {
  mcla::native_gfx::nocp::NoteHook("rex_sub_82421F38");
  if (larecomp::settings::mcla_native_gfx.Get()) {
    mcla::native_gfx::NoteResourceUnlocked(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
  }
  if (larecomp::vinyl_trace::Enabled() && TraceIsTextureResource(base, ctx.r3.u32)) {
    larecomp::vinyl_trace::Key key;
    if (larecomp::vinyl_trace::ParseResourceKey(ctx.r3.u32, key) &&
        larecomp::vinyl_trace::Matches(key.base_page, key.mip_page, key.width, key.height,
                                       key.format, key.mip_max_level)) {
      const mcla::native_gfx::ResourceUnlock unlock =
          mcla::native_gfx::ReadResourceUnlock(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
      REXLOG_INFO(
          "[vinyl-gpu] t={} tex-unlock key={}x{} fmt{} type={} last={} base={:#010x}+{} "
          "mip={:#010x}+{}",
          larecomp::vinyl_trace::NowMs(), key.width, key.height, key.format, unlock.type,
          unlock.last, unlock.base_range.address, unlock.base_range.size,
          unlock.mip_range.address, unlock.mip_range.size);
    }
  }
  __imp__rex_sub_82421F38(ctx, base);
}

// --- draws -----------------------------------------------------------------

// D3DDevice_DrawIndexedVertices(dev, primType, baseVertexIndex, startIndex, indexCount)
extern "C" REX_FUNC(D3DDevice_DrawIndexedVertices) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_DrawIndexedVertices");
  const uint32_t dev = ctx.r3.u32;
  const uint32_t prim = ctx.r4.u32;
  const uint32_t count = ctx.r7.u32;
  const uint32_t base_vertex = ctx.r5.u32;
  const uint32_t start_index = ctx.r6.u32;
  // The ALU constant dirty masks MUST be sampled before the original draw:
  // it flushes them and writes zero back (sub_8241D620 / sub_824238E0).
  const mcla::native_gfx::ConstantDirtyMasks dirty =
      mcla::native_gfx::Active() ? mcla::native_gfx::ReadConstantDirtyMasks(base, dev)
                                 : mcla::native_gfx::ConstantDirtyMasks{};
#if defined(LARECOMP_HAS_GPU)
  // Same reason: the Plume renderer's capture samples the masks here and the
  // device state after the original.
  const mcla::gpu::GuestCallToken gpu_token = mcla::gpu::BeforeGuestDraw(base, dev);
#endif
  __imp__D3DDevice_DrawIndexedVertices(ctx, base);
#if defined(LARECOMP_HAS_GPU)
  mcla::gpu::AfterGuestDrawIndexed(gpu_token, base, dev, prim, int32_t(base_vertex), start_index,
                                   count);
#endif
  mcla::draw_stats::RecordDraw(count);
  if (mcla::gfx_probe::Enabled()) {
    const mc::guest_timing::Scope timing(mc::guest_timing::Section::kCensus);
    mcla::gfx_probe::RecordDraw(base, dev, prim, count, /*indexed=*/1, /*is_up=*/false);
  }
  if (mcla::native_gfx::Active()) {
    // Read-only, self-throttled, stops after a handful of lines. Proves the
    // fence offsets before the resource handover is built on them.
    mcla::native_gfx::ProbeFenceState(base, dev);
    mcla::native_gfx::NoteGuestDraw(0);
    mcla::native_gfx::TelemetryRecordDraw(base, dev, prim, count, /*indexed=*/true);
    mcla::native_gfx::TelemetryRecordGeometry(base, dev, prim, count, start_index,
                                              int32_t(base_vertex), /*indexed=*/true, dirty.vs,
                                              dirty.ps);
    mcla::native_gfx::TryFirstDraw(base, dev, prim, count, start_index, int32_t(base_vertex),
                                   /*indexed=*/true);
  }
}

// D3DDevice_DrawVertices(dev, primType, startVertex, vertexCount)
extern "C" REX_FUNC(D3DDevice_DrawVertices) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_DrawVertices");
  const uint32_t dev = ctx.r3.u32;
  const uint32_t prim = ctx.r4.u32;
  const uint32_t count = ctx.r6.u32;
  const uint32_t start_vertex = ctx.r5.u32;
  const mcla::native_gfx::ConstantDirtyMasks dirty =
      mcla::native_gfx::Active() ? mcla::native_gfx::ReadConstantDirtyMasks(base, dev)
                                 : mcla::native_gfx::ConstantDirtyMasks{};
#if defined(LARECOMP_HAS_GPU)
  const mcla::gpu::GuestCallToken gpu_token = mcla::gpu::BeforeGuestDraw(base, dev);
#endif
  __imp__D3DDevice_DrawVertices(ctx, base);
#if defined(LARECOMP_HAS_GPU)
  mcla::gpu::AfterGuestDrawVertices(gpu_token, base, dev, prim, start_vertex, count);
#endif
  mcla::draw_stats::RecordDraw(count);
  if (mcla::gfx_probe::Enabled()) {
    const mc::guest_timing::Scope timing(mc::guest_timing::Section::kCensus);
    mcla::gfx_probe::RecordDraw(base, dev, prim, count, /*indexed=*/0, /*is_up=*/false);
  }
  if (mcla::native_gfx::Active()) {
    mcla::native_gfx::NoteGuestDraw(1);
    mcla::native_gfx::TelemetryRecordDraw(base, dev, prim, count, /*indexed=*/false);
    mcla::native_gfx::TelemetryRecordGeometry(base, dev, prim, count, start_vertex,
                                              /*base_vertex=*/0, /*indexed=*/false, dirty.vs,
                                              dirty.ps);
    // Non-indexed draws reach the renderer too. Leaving this out was not a
    // filter but an omission: CaptureDraw's `!indexed` rejection never fired
    // because these draws were never offered to it in the first place.
    mcla::native_gfx::TryFirstDraw(base, dev, prim, count, start_vertex, /*base_vertex=*/0,
                                   /*indexed=*/false);
  }
}

// D3DDevice_BeginVertices(dev, primType, vertexCount, stride) -> void* buffer
//
// Allocates a region of the command buffer and returns its guest address in
// r3. The vertices do NOT exist yet: the caller fills the region afterwards and
// then calls EndVertices. So this hook only records the shape of the pending
// draw; the data is read at EndVertices.
extern "C" REX_FUNC(D3DDevice_BeginVertices) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_BeginVertices");
  const uint32_t dev = ctx.r3.u32;
  const uint32_t prim = ctx.r4.u32;
  const uint32_t count = ctx.r5.u32;
  const uint32_t stride = ctx.r6.u32;
#if defined(LARECOMP_HAS_GPU)
  // The original flushes (and zeroes) the constant dirty masks like a draw.
  const mcla::gpu::GuestCallToken gpu_token = mcla::gpu::BeforeGuestDraw(base, dev);
#endif
  __imp__D3DDevice_BeginVertices(ctx, base);
  const uint32_t buffer = ctx.r3.u32;  // return value: where the caller writes
#if defined(LARECOMP_HAS_GPU)
  mcla::gpu::AfterGuestBeginVertices(gpu_token, base, dev, prim, count, stride, buffer);
#endif
  mcla::draw_stats::RecordDraw(count);
  if (mcla::gfx_probe::Enabled()) {
    const mc::guest_timing::Scope timing(mc::guest_timing::Section::kCensus);
    mcla::gfx_probe::RecordDraw(base, dev, prim, count, /*indexed=*/0, /*is_up=*/true);
  }
  if (mcla::native_gfx::Active()) {
    mcla::native_gfx::NoteGuestDraw(2);
    mcla::native_gfx::NoteBeginVertices(dev, prim, count, stride, buffer);
  }
}

// D3DDevice_EndVertices(dev). The vertices written since BeginVertices are now
// complete, so this is where an inline-geometry draw can actually be issued.
extern "C" REX_FUNC(D3DDevice_EndVertices) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_EndVertices");
  const uint32_t dev = ctx.r3.u32;
  __imp__D3DDevice_EndVertices(ctx, base);
#if defined(LARECOMP_HAS_GPU)
  mcla::gpu::AfterGuestEndVertices(base, dev);
#endif
  if (mcla::native_gfx::Active()) {
    mcla::native_gfx::NoteEndVertices(base, dev);
  }
}

// --- tiling ----------------------------------------------------------------

// rage::grcDevice::BeginTiledRendering(rt, ds, clearParams, fmtSel, flags, overlap)
extern "C" REX_FUNC(grcDevice_BeginTiledRendering) {
  mcla::native_gfx::nocp::NoteHook("grcDevice_BeginTiledRendering");
  const uint32_t fmt_sel = ctx.r6.u32;
  if (mcla::gfx_probe::Enabled()) {
    mcla::gfx_probe::OpenBracket(/*caller_marker=*/0xA470u, fmt_sel);
  }
  __imp__grcDevice_BeginTiledRendering(ctx, base);
}

// D3DDevice_BeginTiling(dev, flags, tileCount, rects, clearColor, clearZ)
extern "C" REX_FUNC(D3DDevice_BeginTiling) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_BeginTiling");
  const uint32_t tiles = ctx.r5.u32;
  if (mcla::gfx_probe::Enabled()) {
    mcla::gfx_probe::SetBracketTiles(tiles);
  }
#if defined(LARECOMP_HAS_GPU)
  // sub_8241BE78: r4 flags, r5 tile count, r6 rectangles, r7 clear colour, f1
  // clear Z, r9 clear stencil.
  const uint32_t gpu_dev = ctx.r3.u32;
  const uint32_t gpu_flags = ctx.r4.u32;
  const uint32_t gpu_rects = ctx.r6.u32;
  const uint32_t gpu_color = ctx.r7.u32;
  const float gpu_z = static_cast<float>(ctx.f1.f64);
  const uint32_t gpu_stencil = ctx.r9.u32;
  const uint32_t gpu_caller = static_cast<uint32_t>(ctx.lr);
  const mcla::gpu::GuestCallToken gpu_token =
      mcla::gpu::BeforeGuestEvent(base, gpu_dev, mcla::gpu::GuestEvent::kTilingBegin, 0);
#endif
  __imp__D3DDevice_BeginTiling(ctx, base);
#if defined(LARECOMP_HAS_GPU)
  mcla::gpu::AfterGuestBeginTiling(gpu_token, base, gpu_dev, gpu_caller, gpu_flags, tiles,
                                   gpu_rects, gpu_color, gpu_z, gpu_stencil);
#endif
}

// rage::grcDevice::EndTiledRendering — per-tile predication loop, then
// D3DDevice_EndTiling, then tiling off (dword_827D42A4 = -1).
extern "C" REX_FUNC(grcDevice_EndTiledRendering) {
  mcla::native_gfx::nocp::NoteHook("grcDevice_EndTiledRendering");
  __imp__grcDevice_EndTiledRendering(ctx, base);
  if (mcla::gfx_probe::Enabled()) {
    mcla::gfx_probe::CloseBracket();
  }
}

// D3DDevice_EndTiling — the resolve of the tiled surfaces into the destination.
//
// This is the SECOND resolve path, and until now only the probe watched it: the
// native render-target bridge never saw a tiled resolve at all, so anything the
// guest produced this way was never registered as GPU-produced. A later fetch
// of such an address therefore fell through to decoding guest memory. Measured
// consequence: the composite's screen-sized k_8_8_8_8 input at 0x06ACD000 read
// 1280x720 of zeros (nothing writes it -- the emulated side suppresses the
// producing pass at pitch 1280, and we registered nothing), which is garbage in
// the lighting term.
//
// The destination encoding is the same as D3DDevice_Resolve's: r6 is a D3D
// texture object carrying the fetch constant at +28, which is exactly what
// NotifyResolve already decodes (including the RB_COPY_DEST_BASE page fixup).
// source_rect/dest_point are absent here -- a tiled resolve covers the whole
// surface -- and NotifyResolve reads 0 as "full source extent at origin".
extern "C" REX_FUNC(D3DDevice_EndTiling) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_EndTiling");
  const uint32_t dev = ctx.r3.u32;
  const uint32_t flags = ctx.r4.u32;
  const uint32_t dest_texture = ctx.r6.u32;
  if (mcla::gfx_probe::Enabled()) {
    mcla::gfx_probe::NoteEndTiling(flags, ctx.r5.u32, dest_texture);
  }
#if defined(LARECOMP_HAS_GPU)
  // sub_8241C308: r5 rectangles or 0, r7 clear colour, f1 clear Z, r9 clear
  // stencil, r10 pParameters. Its per-tile resolves reach the Resolve hook
  // below through the D3DDevice_Resolve symbol, nested in this
  // bracket.
  const uint32_t gpu_rects = ctx.r5.u32;
  const uint32_t gpu_color = ctx.r7.u32;
  const float gpu_z = static_cast<float>(ctx.f1.f64);
  const uint32_t gpu_stencil = ctx.r9.u32;
  const uint32_t gpu_params = ctx.r10.u32;
  const uint32_t gpu_caller = static_cast<uint32_t>(ctx.lr);
  const mcla::gpu::GuestCallToken gpu_token =
      mcla::gpu::BeforeGuestEvent(base, dev, mcla::gpu::GuestEvent::kTilingEnd, 0);
#endif
  __imp__D3DDevice_EndTiling(ctx, base);
#if defined(LARECOMP_HAS_GPU)
  mcla::gpu::AfterGuestEndTiling(gpu_token, base, dev, gpu_caller, flags, gpu_rects, dest_texture,
                                 gpu_color, gpu_z, gpu_stencil, gpu_params);
#endif
  // Notified AFTER the original, so the source surface is complete. The address
  // guard keeps a non-pointer argument from faulting the game's own draw thread:
  // NotifyResolve dereferences the destination without a readability check.
  if (dest_texture >= 0x1000u && dest_texture < 0x40000000u && mcla::native_gfx::Active()) {
    mcla::native_gfx::NotifyResolve(base, dev, flags, dest_texture, /*source_rect=*/0,
                                    /*dest_point=*/0, /*clear_color_ptr=*/0);
  }
}

// A car swap unlinks the vehicle first. Several updates later the last
// user can release its model while the render thread is visiting that
// model's now-empty item list. Protect the outer traversal from the load
// of client+8 through the last read of model+12, including callbacks.
static mcla::native_gfx::CarModelList carModelList;

REX_EXTERN(__imp__rex_sub_822E69B0);
extern "C" REX_FUNC(rex_sub_822E69B0) {
  auto guard = carModelList.ForClient(base + ctx.r3.u32);
  __imp__rex_sub_822E69B0(ctx, base);
}

// Prepending a model also changes client+8.
REX_EXTERN(__imp__rex_sub_822E6AD0);
extern "C" REX_FUNC(rex_sub_822E6AD0) {
  auto guard = carModelList.ForClient(base + ctx.r3.u32);
  __imp__rex_sub_822E6AD0(ctx, base);
}

// Take the lock before the destructor changes the vtable and unlinks
// the model. Waiting at the allocator would leave both writes racing.
REX_EXTERN(__imp__rex_sub_82361138);
extern "C" REX_FUNC(rex_sub_82361138) {
  auto guard = carModelList.ForDestruction();
  __imp__rex_sub_82361138(ctx, base);
}

// --- frame boundary --------------------------------------------------------

// The guest's world phase loop. The render submit interval starts at its first
// call and ends before EndFrame. The phase cursor is local to each invocation.
REX_EXTERN(__imp__rex_sub_822E6408);
extern "C" REX_FUNC(rex_sub_822E6408) {
  mc::guest_timing::BeginSubmit();
  __imp__rex_sub_822E6408(ctx, base);
  mc::guest_timing::EndPhases();
}

REX_EXTERN(__imp__rex_sub_82227428);
extern "C" REX_FUNC(rex_sub_82227428) {
  const mc::guest_timing::Scope timing(mc::guest_timing::Section::kHud);
  __imp__rex_sub_82227428(ctx, base);
}

// rage::grcDevice::EndFrame.
extern "C" REX_FUNC(grcDevice_EndFrame) {
  mc::guest_timing::MarkEndFrame();
  mcla::native_gfx::nocp::NoteHook("grcDevice_EndFrame");
  mcla::native_gfx::nocp::NoteFrameEnd();
  const bool probe_was_enabled = mcla::gfx_probe::Enabled();
  __imp__grcDevice_EndFrame(ctx, base);
#if defined(LARECOMP_HAS_GPU)
  // Keeps the game off its command-buffer cache in the Plume mode, as
  // NotifyFrameBoundary does for the legacy runtime below.
  mcla::gpu::OnGuestFrameEnd(base);
#endif
  if (probe_was_enabled) {
    const mc::guest_timing::Scope timing(mc::guest_timing::Section::kCensus);
    mcla::gfx_probe::OnFrameEnd();
    if (!mcla::gfx_probe::Enabled()) {
      mcla::gfx_probe::WriteReport();
    }
  }
  // TEMP DIAG (remove after): the minimap circular mask lives at 0x074AA000 and
  // reads back as 100% 0xFF on the native path, which makes `1 - mask` zero and
  // the REV_SUBTRACT punch a no-op -- the square minimap. The emulated path
  // clips it correctly with the SAME guest code, so something writes that
  // memory there and not here. This probe sits OUTSIDE the Active() gate on
  // purpose: grcDevice_EndFrame runs on both paths, so the same build can
  // answer "is it white on emulated too" with only a cvar flip.
  //
  // It is not a resolve: NoteFrameCaptureResolve logs every destination and
  // 0x074AA000 never appears among them.
  {
    static uint32_t tick = 0;
    if (larecomp::settings::mcla_native_gfx_diag.Get() && (tick++ % 600u) == 0u) {
      // Two candidates, because the first conclusion was drawn from the wrong
      // one. 0x074AA000 (32x32) reads 100% 0xFF on BOTH paths, yet the emulated
      // path clips the circle correctly -- so that texture is a white
      // placeholder, not the mask. 0x02D64000 (256x256 DXT1) is the other
      // texture seen in fetch slot 0 of a REV_SUBTRACT draw, and is the size a
      // mask for a 220x220 target would actually be.
      constexpr uint32_t kAddrs[2] = {0x074AA000u, 0x02D64000u};
      constexpr uint32_t kProbe = 4096u;
      for (uint32_t ai = 0; ai < 2; ++ai) {
      const uint32_t kMaskAddr = kAddrs[ai];
      const uint8_t* g = mcla::native_gfx::IsPhysicalRangeReadable(kMaskAddr, kProbe)
                             ? mcla::native_gfx::TranslatePhysicalGuest(kMaskAddr)
                             : nullptr;
      if (FILE* f = std::fopen("native_gfx_diag.txt", "ab")) {
        if (!g) {
          std::fprintf(f, "MASKPROBE 0x%08X nao legivel (native=%d)\n", kMaskAddr,
                       mcla::native_gfx::Active() ? 1 : 0);
        } else {
          uint32_t ones = 0, zeros = 0, other = 0;
          for (uint32_t k = 0; k < kProbe; ++k) {
            if (g[k] == 0xFFu) ++ones; else if (g[k] == 0x00u) ++zeros; else ++other;
          }
          uint32_t head[4];
          for (uint32_t k = 0; k < 4; ++k) std::memcpy(&head[k], g + k * 4, 4);
          std::fprintf(f, "MASKPROBE 0x%08X native=%d | 0xFF=%.1f%% 0x00=%.1f%% outros=%.1f%% | head %08X %08X %08X %08X\n",
                       kMaskAddr, mcla::native_gfx::Active() ? 1 : 0,
                       100.0 * ones / kProbe, 100.0 * zeros / kProbe, 100.0 * other / kProbe,
                       head[0], head[1], head[2], head[3]);
        }
        std::fflush(f);
        std::fclose(f);
      }
      }
    }
  }
  if (mcla::native_gfx::Active()) {
    mcla::native_gfx::TelemetryOnFrameEnd();
    mcla::native_gfx::DumpTextureRegistry();
    // A frame boundary is the only point from which the WHOLE frame can be
    // observed. Starting a capture at the first main-scene draw misses every
    // pass that runs earlier -- notably the shadow map, whose 640x640 cascades
    // are what fill the atlas every material shader samples.
    mcla::native_gfx::NotifyFrameBoundary();
  }
}

// --- swap ------------------------------------------------------------------

// D3DDevice_Swap.
//
// CONTINUOUS MODE PASSES THROUGH, ALWAYS. The packet this call writes is what
// makes the command processor end its frame, and ending the frame is the only
// thing that recycles its per-frame pools: EndSubmission(is_swap) calls
// EndFrame on the texture cache and primitive processor and ClearCache on the
// view, sampler, constant-buffer, render-target and shared-memory pools.
// Swallowing the call kept that frame open forever -- host private memory grew
// about a gigabyte per thousand frames until allocation failed ("no free
// bindless view descriptors", "Failed to create a D3D12 upload buffer") and
// the device was removed a couple of minutes into gameplay.
//
// Which leaves the command processor presenting its own image over the native
// one. Taking presentation away from it needed an edit to the SDK, and that
// edit was reverted: a runtime that requires the command processor to be
// changed is not a native runtime, it is a tuned emulator. The replacement is
// to not have a command processor at all -- see src/native_gfx/nocp/.
//
// The smoke-test stage (mcla_native_gfx_present without continuous) still
// suppresses: it presents a triangle and has no command processor frame to
// care about.
extern "C" REX_FUNC(D3DDevice_Swap) {
  struct FinishTiming {
    ~FinishTiming() { mc::guest_timing::EndSubmit(); }
  } finish_timing;
#if defined(LARECOMP_HAS_GPU)
  // The original consumes these arguments and overwrites r3 with its result.
  const uint32_t gpu_device = ctx.r3.u32;
  const uint32_t gpu_front_buffer = ctx.r4.u32;
#endif
  mcla::native_gfx::nocp::NoteHook("D3DDevice_Swap");
  mcla::native_gfx::nocp::NoteSwapCall();
  mcla::native_gfx::NoteSwapHook();
  // display_gamma: a changed option gives the device its ramp again before this Swap reads it.
  DisplayGammaOnSwap(ctx, base);
  if (mcla::native_gfx::PresentTakeover()) {
    if (mcla::native_gfx::PresentFrame()) {
      ctx.r3.u64 = 0;  // fence value the caller would have received
      return;
    }
    // Native present failed mid-run: fall through to the normal path.
  }
  // Not taken over: the Xenia command processor owns the frame, including the
  // guest-output refresh. Nothing native happens here -- Presenter's guest
  // output is single-producer, so a second refresh from this thread would race
  // the one the command processor does inside IssueSwap.
  __imp__D3DDevice_Swap(ctx, base);
#if defined(LARECOMP_HAS_GPU)
  // The Plume renderer (mcla_gpu) presents here, after the original has
  // advanced the guest's own swap bookkeeping, exactly where the legacy
  // no-command-processor path leaves the guest. A no-op outside mcla_gpu.
  mcla::gpu::OnGuestSwap(base, gpu_device, gpu_front_buffer);
#endif
}

// --- resolve ---------------------------------------------------------------

// D3DDevice_Resolve(dev, flags, pSourceRect, pDestTexture, pDestPoint,
//                   DestLevel, DestSliceOrFace, pClearColor, ClearZ, ...)
//
// flags & 7 == 4 selects the depth buffer as the source; 0..3 select colour
// render targets. pDestTexture is a D3D texture object whose dwords at
// +28/+32/+36 are the fetch constant a later draw will sample, which is why
// the destination can be decoded with the ordinary texture path.
//
// The resolve is notified AFTER the original runs, so the guest has already
// programmed RB_COPY_DEST_BASE and the source surface is complete.
extern "C" REX_FUNC(D3DDevice_Resolve) {
  mcla::native_gfx::nocp::NoteHook("D3DDevice_Resolve");
  const uint32_t dev = ctx.r3.u32;
  const uint32_t flags = ctx.r4.u32;
  const uint32_t source_rect = ctx.r5.u32;   // a3: x0, y0, x1, y1
  const uint32_t dest_texture = ctx.r6.u32;  // a4
  const uint32_t dest_point = ctx.r7.u32;    // a5: x, y
  // a8: pClearColor. On the console a resolve can CLEAR the surface it just
  // copied out of, which is how the guest separates one impostor bake from the
  // next: it renders a species, resolves it to that species' atlas, and the
  // resolve wipes the tile for the following one. Ignoring it made every bake
  // accumulate on top of the last -- measured, one 256x256 target took 1 clear
  // and then 29 draws -- so each atlas ended up holding the union of several
  // trees and every distant tree rendered as one solid bush.
  const uint32_t clear_color_ptr = ctx.r10.u32;
  const uint32_t dest_level = ctx.r8.u32;  // a6: DestLevel
#if defined(LARECOMP_HAS_GPU)
  // r9 DestSliceOrFace, f1 ClearZ; ClearStencil and pParameters are on the
  // caller's stack, read through r1 before the original.
  const uint32_t gpu_slice = ctx.r9.u32;
  const float gpu_z = static_cast<float>(ctx.f1.f64);
  const uint32_t gpu_caller = static_cast<uint32_t>(ctx.lr);
  const mcla::gpu::GuestCallToken gpu_token = mcla::gpu::BeforeGuestEvent(
      base, dev, mcla::gpu::GuestEvent::kResolve, ctx.r1.u32);
#endif
  __imp__D3DDevice_Resolve(ctx, base);
#if defined(LARECOMP_HAS_GPU)
  mcla::gpu::AfterGuestResolve(gpu_token, base, dev, gpu_caller, flags, source_rect, dest_texture,
                               dest_point, dest_level, gpu_slice, clear_color_ptr, gpu_z);
#endif
  if (mcla::native_gfx::Active()) {
    mcla::native_gfx::NotifyResolve(base, dev, flags, dest_texture, source_rect, dest_point,
                                    clear_color_ptr, dest_level);
  }
}

#endif // REXGLUE_HAS_XEO3_TARGET
