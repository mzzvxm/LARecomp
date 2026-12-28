// Custom passthrough music waves do not contain XMA2 bitstreams, so RAGE's
// XMA2 frame-length walker (sub_82140670) must not parse their payloads when
// restarting a voice mid-chunk (such as after a special ability). Stock XMA2
// music and sound effects fall through to the original guest function.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/memory/mapped_ptr.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <cstdint>

#include "../../guest_words.h"
#include "../music/passthrough_seek.h"

REX_EXTERN(__imp__rex_sub_82140670);  // audXmaVoice: seek sample -> (bit offset, subframe)

extern "C" REX_FUNC(rex_sub_82140670) {
    const uint32_t voice_addr = ctx.r3.u32;
    const uint32_t target_sample = ctx.r4.u32;
    const uint32_t out_bit_addr = ctx.r5.u32;
    const uint32_t out_subframe_addr = ctx.r6.u32;

    if (voice_addr && out_bit_addr && out_subframe_addr) {
        const uint8_t* const voice = rex::memory::GuestPtr(base, voice_addr);
        const uint32_t info_addr = larecomp::be::Load32(voice + 20);
        if (info_addr) {
            const uint8_t* const info = rex::memory::GuestPtr(base, info_addr);
            const uint32_t data_addr = larecomp::be::Load32(info + 0);
            const uint32_t data_bytes = larecomp::be::Load32(info + 12);
            const uint32_t total_samples = larecomp::be::Load32(info + 16);
            const uint32_t first_sample_addr = larecomp::be::Load32(info + 32);
            const uint32_t packet_count = larecomp::be::Load32(info + 52);
            if (data_addr && first_sample_addr && packet_count &&
                data_bytes >= mc::music::kPassthroughPacketBytes) {
                uint32_t bit_offset = 0;
                int32_t subframe = -1;
                if (mc::music::TrySeekPassthroughWave(
                        rex::memory::GuestPtr(base, data_addr), data_bytes, total_samples,
                        rex::memory::GuestPtr(base, first_sample_addr), packet_count, target_sample,
                        bit_offset, subframe)) {
                    larecomp::be::Store32(rex::memory::GuestPtr(base, out_bit_addr), bit_offset);
                    larecomp::be::Store32(rex::memory::GuestPtr(base, out_subframe_addr),
                                          static_cast<uint32_t>(subframe));
                    return;
                }
            }
        }
    }

    __imp__rex_sub_82140670(ctx, base);
}
#endif  // REXGLUE_HAS_XEO3_TARGET
