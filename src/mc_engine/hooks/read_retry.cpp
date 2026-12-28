// A file read that failed once and then worked must not freeze the game (read_retry.h).

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <rex/kernel/object/file_object.h>
#include <rex/kernel/object/kernel_thread.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/title_paths.h>
#include <rex/filesystem/file.h>

#include "larecomp_guest.h"
#include "mc_engine/keyboard_native.h"
#include "settings/generated/settings_debug.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/hooks/read_retry.h"
#include "settings/generated/settings_debug.h"

REX_EXTERN(__imp__rex_sub_821C4F98);  // read at the file's position, retried until it works
REX_EXTERN(__imp__rex_sub_821C5038);  // read at an offset, retried until it works
REX_EXTERN(__imp__rex_sub_821CCEA0);  // packfile open, shared by both entry points
REX_EXTERN(__imp__rex_sub_821CD298);  // packfile close

REX_EXTERN(__imp__rex_sub_821BF9C8);
REX_EXTERN(__imp__rex_sub_821C00E8);
REX_EXTERN(rex_sub_821CA6A8);
REX_EXTERN(rex_sub_821BE610);

namespace {
std::atomic<unsigned> disc_retries{};
thread_local bool retrying;
thread_local bool inject_short_read;
struct AudioOpen {
    uint32_t manager, name, extension;
};
thread_local AudioOpen audio_open;
thread_local uint32_t audio_stream;

void FinishDiscRetry() {
    if (std::exchange(retrying, false)) disc_retries.fetch_sub(1, std::memory_order_relaxed);
}

void ReportHeader(const uint8_t* base, uint32_t stream, int got, uint32_t header) {
    const auto device = ReadGuestU32(base, stream);
    const auto handle = ReadGuestU32(base, stream + 4);
    if (!device || ReadGuestU32(base, ReadGuestU32(base, device) + 24) != 0x821CD348) return;
    static std::atomic_flag reported{};
    if (reported.test_and_set()) return;
    const auto slot = handle < 16 ? device + 40 + handle * 68 : 0;
    const auto entry = slot ? ReadGuestU32(base, slot) : 0;
    auto* thread = rex::kernel::KernelThread::GetCallingThread();
    MC_WARN("[xml] bad packed header requested=4 returned={} header={:#x} device={:#x} slot={} entry={:#x} "
            "offset={} size={} error={} guest={} other disc retry={}",
            got, header, device, handle, entry, slot ? ReadGuestU32(base, slot + 4) : 0,
            entry ? ReadGuestU32(base, entry + 4) : 0, base[larecomp::readretry::kReadFailedFlag],
            thread ? thread->GetThreadID() : 0, disc_retries.load(std::memory_order_relaxed) > unsigned(retrying));
}

}  // namespace

void MCLA_DiscRetry() {
    if (!std::exchange(retrying, true)) disc_retries.fetch_add(1, std::memory_order_relaxed);
}

void MCLA_DiscRetryOffset() { MCLA_DiscRetry(); }

void MCLA_XmlHeaderRead(PPCRegister& r3) {
    if (std::exchange(inject_short_read, false)) r3.s64 = 0;
}

// The classifier leaves the signed byte count in r3 on a short read.
// A registered binary format takes precedence over the XML text fallback.
extern "C" REX_FUNC(rex_sub_821BF9C8) {
    const uint32_t stream = ctx.r4.u32, format = ctx.r5.u32, buffer = ctx.r6.u32;
    __imp__rex_sub_821BF9C8(ctx, base);
    const auto kind = ReadGuestU32(base, format);
    if (kind == UINT32_MAX) {
        ReportHeader(base, stream, ctx.r3.s32, 0);
    } else if (kind == 1) {
        const auto word = ReadGuestU32(base, buffer);
        const auto c = word >> 24;
        if (c != '<' && c != ' ' && c != '\t' && c != '\r' && c != '\n' &&
            (word >> 8) != 0xEFBBBF && (word >> 16) != 0xFFFE && (word >> 16) != 0xFEFF)
            ReportHeader(base, stream, 4, word);
    }
}

// Keep the exact arguments for reopening relative to the current audio directory.
void MCLA_AudioScriptOpen(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) {
    audio_open = {r3.u32, r4.u32, r5.u32};
}

void MCLA_AudioVoiceOpen(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) {
    MCLA_AudioScriptOpen(r3, r4, r5);
}

// The optional list of missing assets follows the police voice and script loads.
void MCLA_PoliceAssetListOpen(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r23) {
    MCLA_AudioScriptOpen(r3, r4, r5);
    if (!larecomp::settings::mcla_test_audio_xml.Get()) return;
    const auto* base = larecomp::guest::Membase();
    MC_INFO("[audio] police voices={} script lines={}", ReadGuestU32(base, r23.u32 + 32) >> 16,
            ReadGuestU32(base, r23.u32 + 24) >> 16);
}

bool MCLA_PoliceAssetListResult(PPCRegister& r3, PPCRegister& r26) {
    r26.u64 = audio_stream;
    return !r3.u32;
}

extern "C" REX_FUNC(rex_sub_821C00E8) {
    if (ctx.lr != 0x821F3FEC && ctx.lr != 0x821F3AFC && ctx.lr != 0x826FF9D8) {
        __imp__rex_sub_821C00E8(ctx, base);
        return;
    }
    const auto caller = ctx.lr;
    const auto open = audio_open;
    const auto parser = ctx.r3.u32;
    uint32_t stream = ctx.r4.u32;
    const auto* name = reinterpret_cast<const char*>(base + open.name);
    const int mode = larecomp::settings::mcla_test_audio_xml.Get();
    const bool script = mode && std::string_view(name) == "PoliceScript";
    const bool voices = mode && std::string_view(name) == "PoliceVoices";
    auto parse = [&](uint32_t file) {
        static std::atomic_flag script_once{}, voices_once{};
        inject_short_read = (mode == 2 && script) ||
            (mode == 1 && ((script && !script_once.test_and_set()) || (voices && !voices_once.test_and_set())));
        if (inject_short_read) MC_WARN("[audio] simulating a short header read for {}.xml", name);
        ctx.r3.u64 = parser;
        ctx.r4.u64 = file;
        __imp__rex_sub_821C00E8(ctx, base);
        inject_short_read = false;
        return ctx.r3.u32;
    };
    auto close = [&](uint32_t file) {
        ctx.r3.u64 = file;
        rex_sub_821BE610(ctx, base);
    };
    uint32_t document = parse(stream);
    if (!document) {
        MC_WARN("[audio] no XML document for {}.xml, stream {:#x}, handle {:#x}, offset {}, buffer position {}/{}",
                name, stream, ReadGuestU32(base, stream + 4), ReadGuestU32(base, stream + 20),
                ReadGuestU32(base, stream + 24), ReadGuestU32(base, stream + 28));
        document = larecomp::readretry::RetryDocument(stream, close, [&](int attempt) {
            MC_WARN("[audio] reopening {}.xml, retry {} of 3", name, attempt);
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            ctx.r3.u64 = open.manager;
            ctx.r4.u64 = open.name;
            ctx.r5.u64 = open.extension;
            ctx.r6.u64 = 0;
            ctx.r7.u64 = 1;
            rex_sub_821CA6A8(ctx, base);
            return ctx.r3.u32;
        }, parse);
        if (document) {
            MC_WARN("[audio] loaded {}.xml after retry", name);
        } else {
            if (stream) close(stream);
            stream = 0;
            MC_WARN("[audio] cannot load {}.xml after three retries. Continuing without this file.{}", name,
                    std::string_view(name) == "PoliceScript" ? " Police radio is unavailable." : "");
        }
    }
    ctx.lr = caller;
    audio_stream = stream;
    ctx.r3.u64 = document;
}

// The script loader keeps streams for cleanup after its second pass. The
// voice loader closes each stream right away. Both already skip absent files.
bool MCLA_AudioXmlResult(PPCRegister& r3, PPCRegister& r31) {
    WriteGuestU32(larecomp::guest::Membase(), r31.u32, audio_stream);
    return !r3.u32;
}

bool MCLA_AudioVoiceResult(PPCRegister& r3, PPCRegister& r18) {
    r18.u64 = audio_stream;
    return !r3.u32;
}

void MCLA_AudioScriptParsed(const PPCRegister& r1) {
    if (!larecomp::settings::mcla_test_audio_xml.Get()) return;
    const auto* base = larecomp::guest::Membase();
    const auto owner = ReadGuestU32(base, r1.u32 + 900);
    MC_INFO("[audio] parsed {} script lines", ReadGuestU32(base, owner + 24) >> 16);
}

extern "C" REX_FUNC(rex_sub_821CCEA0) {
    larecomp::archive::ChangePackfileSlots([&] { __imp__rex_sub_821CCEA0(ctx, base); });
}

extern "C" REX_FUNC(rex_sub_821CD298) {
    larecomp::archive::ChangePackfileSlots([&] { __imp__rex_sub_821CD298(ctx, base); });
}

bool larecomp::archive::Direct() { return settings::mcla_direct_city_archive.Get(); }
bool larecomp::archive::Loaded() { return keyboard::GameEntered(); }

std::filesystem::path larecomp::archive::GameArchive() {
    auto* runtime = REX_RUNTIME();
    if (!runtime) return {};
    const auto root = runtime->GetTitlePaths().game_root.Get();
    if (root.empty()) return {};
    return root / "xarchive_cache.rpf";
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
                                            [&] { __imp__rex_sub_821C4F98(ctx, base); FinishDiscRetry(); })) {
        Tell(ctx, base, handle, bytes);
    }
}

// r3 = the file device, r4 = handle, r5 = offset, r6 = buffer, r7 = length.
extern "C" REX_FUNC(rex_sub_821C5038) {
    const uint32_t handle = ctx.r4.u32;
    const uint32_t bytes = ctx.r7.u32;
    if (larecomp::readretry::ReadAndRelease(base[larecomp::readretry::kReadFailedFlag],
                                            [&] { __imp__rex_sub_821C5038(ctx, base); FinishDiscRetry(); })) {
        Tell(ctx, base, handle, bytes);
    }
}
#endif  // REXGLUE_HAS_XEO3_TARGET
