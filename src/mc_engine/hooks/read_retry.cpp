// A file read that failed once and then worked must not freeze the game (read_retry.h).

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <atomic>
#include <cstdint>
#include <string>

#include <rex/kernel/object/file_object.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/title_runtime.h>
#include <rex/filesystem/file.h>

#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/hooks/read_retry.h"

REX_EXTERN(__imp__rex_sub_821C4F98);  // read at the file's position, retried until it works
REX_EXTERN(__imp__rex_sub_821C5038);  // read at an offset, retried until it works
REX_EXTERN(__imp__rex_sub_821CCEA0);  // packfile open, shared by both entry points
REX_EXTERN(__imp__rex_sub_821CD298);  // packfile close

extern "C" REX_FUNC(rex_sub_821CCEA0) {
    larecomp::archive::ChangePackfileSlots([&] { __imp__rex_sub_821CCEA0(ctx, base); });
}

extern "C" REX_FUNC(rex_sub_821CD298) {
    larecomp::archive::ChangePackfileSlots([&] { __imp__rex_sub_821CD298(ctx, base); });
}

namespace {

// The path inside the game's own file system; "?" when the handle is not an open file any more.
std::string PathOf(uint32_t handle) {
    auto* runtime = REX_RUNTIME();
    if (!runtime) return "?";
    auto file = runtime->GetObjectTable().Get<rex::kernel::FileObject>(handle);
    if (!file || !file->file) return "?";
    return file->file->GetInfo().absolute_path;
}

void Tell(PPCContext& ctx, uint8_t* base, uint32_t handle, uint32_t bytes) {
    static std::atomic<int> told{0};
    if (told.fetch_add(1) >= 20) return;
    // The thread's last error, which the failed try left there (sub_82135D90 reads it the same way).
    const uint32_t thread = ReadGuestU32(base, ctx.r13.u32 + 256);
    const uint32_t error = thread ? ReadGuestU32(base, thread + 352) : 0;
    MC_WARN("[read] a read of {} bytes from '{}' failed (last error {}) and worked on another try; the game goes on", bytes,
            PathOf(handle), error);
}

}  // namespace

// r3 = the file device, r4 = handle, r5 = buffer, r6 = length.
extern "C" REX_FUNC(rex_sub_821C4F98) {
    const uint32_t handle = ctx.r4.u32;
    const uint32_t bytes = ctx.r6.u32;
    if (larecomp::readretry::ReadAndRelease(base[larecomp::readretry::kReadFailedFlag],
                                            [&] { __imp__rex_sub_821C4F98(ctx, base); })) {
        Tell(ctx, base, handle, bytes);
    }
}

// r3 = the file device, r4 = handle, r5 = offset, r6 = buffer, r7 = length.
extern "C" REX_FUNC(rex_sub_821C5038) {
    const uint32_t handle = ctx.r4.u32;
    const uint32_t bytes = ctx.r7.u32;
    if (larecomp::readretry::ReadAndRelease(base[larecomp::readretry::kReadFailedFlag],
                                            [&] { __imp__rex_sub_821C5038(ctx, base); })) {
        Tell(ctx, base, handle, bytes);
    }
}
#endif  // REXGLUE_HAS_XEO3_TARGET
