// Dump and replacement of the game's string tables.
//
// Every write to the game's memory happens on the game's own thread, inside the
// functions that load and look up strings:
//
//   sub_822185E8  loads every table of a language and then sizes the buffers of
//                 the texts with <D> tags. A text replaced while it loads is
//                 measured with its new length.
//   sub_825F23C0  loads one .strtbl into the table at mgr+4.
//   sub_82217CA0  makes the 132-byte buffer of a key the loaded table lacks.
//   sub_82218268  every lookup: the turn for work asked for from outside.
//
// A replacement of a table text points the entry (+8) at a new guest string; the
// game's own text is left as it is and nothing is freed, so a pointer the UI kept
// stays readable. Only the 132-byte buffers seen being made are written in
// place. The layouts and the rules are in string_table_rules.h.
#ifndef REXGLUE_HAS_XEO3_TARGET
#include "string_table.h"
#include "string_table_rules.h"
#include "settings/immortal.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/online/online_enabled.h"
#include "mc_engine/online/rate_my_ride/rmr_offline_words.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>
#include "settings/larecomp_settings.h"
#include "mc_engine/modloader/mod_session_setting.h"
#include "mc_engine/modloader/mod_session_active.h"
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/title_paths.h>

#include "mc_engine/core/string_dumper.h"

// The fork's SDK kept its own dumper in KernelState, fed by its kernel string exports as well; rexglue 0.11 has none (the
// stock SDK never did), so larecomp owns the store (string_dumper.h) and creates it on first use.

REX_EXTERN(__imp__rex_sub_82130528);  // guest operator new
REX_EXTERN(__imp__rex_sub_822185E8);
REX_EXTERN(__imp__rex_sub_825F23C0);
REX_EXTERN(__imp__rex_sub_82217CA0);
REX_EXTERN(__imp__rex_sub_82218268);

namespace {

namespace rules = mc::strings::rules;
using Dumper = mc::strings::StringDumper;

constexpr uint32_t kStringTableGlobal = 0x8286D7FC;
constexpr size_t kMaxTextRead = 4096;

constexpr uint32_t kPendingApply = 1;
constexpr uint32_t kPendingRestore = 2;
constexpr uint32_t kPendingDump = 4;

Dumper* ActiveDumper() {
    static std::once_flag once;
    static std::unique_ptr<Dumper>& dumper = larecomp::Leak<std::unique_ptr<Dumper>>();
    std::call_once(once, [] {
        if (auto* rt = REX_RUNTIME()) {
            dumper = std::make_unique<Dumper>(mc::strings::DefaultStringsDir(rt->GetTitlePaths().game_root.Get()));
        }
    });
    return dumper.get();
}

// A table entry pointed at a text of ours.
struct Swap {
    uint32_t map = 0;
    uint32_t entry = 0;
    uint32_t original = 0;  // the game's text pointer
    uint32_t mine = 0;
    size_t original_len = 0;
    size_t mine_len = 0;
};

// A 132-byte buffer sub_82217CA0 made.
struct Missing {
    uint32_t hash = 0;
    std::string original;
    std::string mine;  // empty while the game's text is in it
};

struct State {
    std::mutex mutex;
    std::unordered_map<uint32_t, Swap> swaps;                // by key hash
    std::unordered_map<uint32_t, Missing> missing;           // by buffer
    std::unordered_map<uint32_t, uint32_t> missing_by_hash;  // hash -> buffer
    std::unordered_set<std::string> reported;                // refusals and waits already logged
};

State& TheState() {
    static State& state = larecomp::Leak<State>();
    return state;
}

std::atomic<uint32_t> g_pending{0};
std::atomic<std::thread::id>& g_table_thread = larecomp::Leak<std::atomic<std::thread::id>>();
thread_local int t_in_set_language = 0;

bool DumpOn() { return larecomp::settings::string_dump_enabled.Get(); }
bool ReplaceOn() { return larecomp::settings::string_replace_enabled.Get() &&
    larecomp::mods::Enabled(larecomp::mods::Route::kStrings, larecomp::mods::WithoutMods()); }

std::string Context(uint32_t hash) {
    char text[24];
    std::snprintf(text, sizeof(text), "mcla:%08X", hash);
    return text;
}

// A NUL-terminated guest string, or false when it does not end within the bound.
bool ReadText(const uint8_t* base, uint32_t ea, std::string& out) {
    if (!ea) return false;
    const char* text = reinterpret_cast<const char*>(base + ea);
    const size_t len = strnlen(text, kMaxTextRead);
    if (len == kMaxTextRead) return false;
    out.assign(text, len);
    return true;
}

// Calls the guest's operator new. `ctx` is left as the call leaves it: every
// hook here puts the whole context back.
uint32_t GuestNew(PPCContext& ctx, uint8_t* base, size_t bytes) {
    ctx.r3.u64 = bytes;
    __imp__rex_sub_82130528(ctx, base);
    return ctx.r3.u32;
}

void ReportOnce(State& state, const std::string& context, const std::string& message) {
    if (state.reported.insert(context + message).second) MC_INFO("[string-table] {}: {}", context, message);
}

constexpr const char* kWaits =
    "waits for the next language change (the game sized a buffer for the current text)";

// The keys whose text is part of another or is built from others.
std::unordered_set<uint32_t> BuiltKeys(const uint8_t* base, uint32_t map) {
    std::unordered_set<uint32_t> built;
    std::string text;
    std::vector<std::string> names;
    rules::ForEachTableEntry(base, map, [&](uint32_t hash, uint32_t entry) {
        if (!entry || !ReadText(base, rules::ReadBE32(base, entry + 8), text)) return;
        if (text.find("<D>") == std::string::npos) return;
        built.insert(hash);
        rules::TagNames(text, names);
        for (const std::string& name : names) built.insert(rules::KeyHash(name));
    });
    return built;
}

// What the key's cache buffer, if it has one, has room for without being
// overrun when the game refreshes it from the table. A buffer of unknown origin
// is only known to hold the text that is in it.
size_t CacheRoom(const uint8_t* base, uint32_t mgr, uint32_t hash, const State& state) {
    const uint32_t buffer = rules::CacheValue(base, mgr, hash);
    if (!buffer) return SIZE_MAX;
    const auto found = state.missing.find(buffer);
    if (found != state.missing.end() && found->second.hash == hash) return rules::kMaxMissingKeyBytes;
    return strnlen(reinterpret_cast<const char*>(base + buffer), kMaxTextRead);
}

// Walks the loaded table, dumping and replacing. `full` is a walk made while
// SetLanguage loads, before it sizes any buffer.
void WalkTable(PPCContext& ctx, uint8_t* base, uint32_t mgr, Dumper& dumper, State& state, bool full,
               bool dump, bool replace) {
    const uint32_t map = rules::ReadBE32(base, mgr + 4);
    if (!map) return;
    const std::unordered_set<uint32_t> built =
        (replace && !full) ? BuiltKeys(base, map) : std::unordered_set<uint32_t>();
    uint32_t applied = 0, waiting = 0;

    // Collected first: replacing allocates guest memory, and the walk holds node
    // addresses.
    std::vector<std::pair<uint32_t, uint32_t>> nodes;
    rules::ForEachTableEntry(base, map, [&](uint32_t hash, uint32_t entry) { nodes.emplace_back(hash, entry); });

    std::string text;
    for (const auto& [hash, entry] : nodes) {
        if (!entry) continue;
        const uint32_t pointer = rules::ReadBE32(base, entry + 8);
        const auto ours = state.swaps.find(hash);
        if (ours != state.swaps.end() && ours->second.map == map && ours->second.entry == entry &&
            ours->second.mine == pointer) {
            continue;
        }
        if (!ReadText(base, pointer, text) || text.empty() || !rules::ValidUtf8(text)) continue;
        if (rules::HasSizeTag(text)) continue;
        const std::string context = Context(hash);
        if (dump) dumper.DumpString(context, text, pointer);
        if (!replace) continue;
        const std::string replacement = dumper.FindReplacement(context, text);
        if (replacement.empty() || replacement == text) continue;
        const rules::Verdict verdict = rules::CheckReplacement(text, replacement);
        if (verdict != rules::Verdict::kOk) {
            ReportOnce(state, context, std::string("replacement refused: ") + rules::Reason(verdict));
            continue;
        }
        // A cache buffer of a text with tags is made again, to size, by the load
        // that is running. Any other one stays and bounds the text.
        const bool tagged = text.find("<D>") != std::string::npos;
        const size_t room = (full && tagged) ? SIZE_MAX : CacheRoom(base, mgr, hash, state);
        const bool is_built = !full && built.count(hash) != 0;
        if (!rules::GrowthAllowedLive(is_built, text.size(), replacement.size(), room)) {
            ++waiting;
            ReportOnce(state, context, kWaits);
            continue;
        }
        const uint32_t mine = GuestNew(ctx, base, replacement.size() + 1);
        if (!mine) continue;
        std::memcpy(base + mine, replacement.c_str(), replacement.size() + 1);
        rules::WriteBE32(base, entry + 8, mine);
        state.swaps[hash] = Swap{map, entry, pointer, mine, text.size(), replacement.size()};
        larecomp::mods::NoteActiveSource("strings");
        ++applied;
    }
    if (applied + waiting) {
        MC_INFO("[string-table] {} replacement(s) applied, {} waiting for the next language change", applied,
                waiting);
    }
}

// Puts a replacement into a 132-byte buffer. `live` is a buffer that has been in
// use: a text built from it was sized with what it held.
void ReplaceMissing(uint8_t* base, uint32_t buffer, Missing& missing, Dumper& dumper, State& state,
                    bool built) {
    if (!missing.mine.empty()) return;
    const std::string context = Context(missing.hash);
    std::string replacement = dumper.FindReplacement(context, missing.original);
    if (replacement.empty() || replacement == missing.original) return;
    const rules::Verdict verdict = rules::CheckReplacement(missing.original, replacement);
    if (verdict != rules::Verdict::kOk || replacement.find("<D>") != std::string::npos) {
        ReportOnce(state, context,
                   std::string("replacement refused: ") +
                       (verdict != rules::Verdict::kOk ? rules::Reason(verdict) : "<D> parts do nothing here"));
        return;
    }
    const size_t len = rules::ClampUtf8Len(replacement, rules::kMaxMissingKeyBytes);
    if (len < replacement.size()) ReportOnce(state, context, "replacement cut to 131 bytes");
    replacement.resize(len);
    if (!rules::GrowthAllowedLive(built, missing.original.size(), len, rules::kMaxMissingKeyBytes)) {
        ReportOnce(state, context, kWaits);
        return;
    }
    std::memcpy(base + buffer, replacement.c_str(), len + 1);
    missing.mine = replacement;
    larecomp::mods::NoteActiveSource("strings");
}

void Restore(uint8_t* base, uint32_t mgr, State& state) {
    const uint32_t map = rules::ReadBE32(base, mgr + 4);
    const std::unordered_set<uint32_t> built = BuiltKeys(base, map);
    for (auto it = state.swaps.begin(); it != state.swaps.end();) {
        const Swap& swap = it->second;
        // A table the game has since thrown away needs nothing.
        if (swap.map != map || rules::TableEntry(base, map, it->first) != swap.entry ||
            rules::ReadBE32(base, swap.entry + 8) != swap.mine) {
            it = state.swaps.erase(it);
            continue;
        }
        const size_t room = CacheRoom(base, mgr, it->first, state);
        if (!rules::GrowthAllowedLive(built.count(it->first) != 0, swap.mine_len, swap.original_len, room)) {
            ReportOnce(state, Context(it->first), kWaits);
            ++it;
            continue;
        }
        rules::WriteBE32(base, swap.entry + 8, swap.original);
        it = state.swaps.erase(it);
    }
    for (auto& [buffer, missing] : state.missing) {
        if (missing.mine.empty()) continue;
        if (!rules::GrowthAllowedLive(built.count(missing.hash) != 0, missing.mine.size(), missing.original.size(),
                                      rules::kMaxMissingKeyBytes)) {
            ReportOnce(state, Context(missing.hash), kWaits);
            continue;
        }
        // Only while the buffer still holds ours.
        if (std::strncmp(reinterpret_cast<const char*>(base + buffer), missing.mine.c_str(),
                         rules::kMaxMissingKeyBytes + 1) == 0) {
            std::memcpy(base + buffer, missing.original.c_str(), missing.original.size() + 1);
        }
        missing.mine.clear();
    }
}

void RunPending(PPCContext& ctx, uint8_t* base) {
    const uint32_t work = g_pending.exchange(0);
    const uint32_t mgr = rules::ReadBE32(base, kStringTableGlobal);
    Dumper* dumper = ActiveDumper();
    if (!work || !mgr || !dumper) return;
    State& state = TheState();
    std::lock_guard lock(state.mutex);

    if (work & kPendingRestore) Restore(base, mgr, state);
    if ((work & kPendingApply) && ReplaceOn()) {
        WalkTable(ctx, base, mgr, *dumper, state, false, false, true);
        const std::unordered_set<uint32_t> built = BuiltKeys(base, rules::ReadBE32(base, mgr + 4));
        for (auto& [buffer, missing] : state.missing)
            ReplaceMissing(base, buffer, missing, *dumper, state, built.count(missing.hash) != 0);
    }
    if ((work & kPendingDump) && DumpOn()) {
        WalkTable(ctx, base, mgr, *dumper, state, false, true, false);
        for (const auto& [buffer, missing] : state.missing)
            dumper->DumpString(Context(missing.hash), missing.original, buffer);
    }
}

}  // namespace

// SetLanguage's loader: every table, then the buffers of the texts with tags.
extern "C" REX_FUNC(rex_sub_822185E8) {
    g_table_thread.store(std::this_thread::get_id());
    ++t_in_set_language;
    __imp__rex_sub_822185E8(ctx, base);
    --t_in_set_language;
}

// Loads one .strtbl into the table whose pointer is at r3.
extern "C" REX_FUNC(rex_sub_825F23C0) {
    const uint32_t holder = ctx.r3.u32;
    __imp__rex_sub_825F23C0(ctx, base);
    const uint32_t mgr = rules::ReadBE32(base, kStringTableGlobal);
    if (!mgr || holder != mgr + 4) return;
    const bool dump = DumpOn();
    const bool replace = ReplaceOn();
    if (!dump && !replace) return;
    Dumper* dumper = ActiveDumper();
    if (!dumper) return;
    const PPCContext saved = ctx;
    {
        State& state = TheState();
        std::lock_guard lock(state.mutex);
        WalkTable(ctx, base, mgr, *dumper, state, t_in_set_language > 0, dump, replace);
    }
    ctx = saved;
}

// A key the loaded table lacks: a fresh 132-byte buffer.
extern "C" REX_FUNC(rex_sub_82217CA0) {
    const uint32_t mgr = ctx.r3.u32;
    const uint32_t hash = ctx.r4.u32;
    const bool is_manager = mgr && mgr == rules::ReadBE32(base, kStringTableGlobal);
    const bool had = is_manager && rules::CacheValue(base, mgr, hash) != 0;
    __imp__rex_sub_82217CA0(ctx, base);
    const uint32_t buffer = ctx.r3.u32;
    // Only guest memory is read and written below, so r3 stays the buffer.
    if (!is_manager || had || !buffer) return;
    std::string text;
    if (!ReadText(base, buffer, text) || text.size() > rules::kMaxMissingKeyBytes) return;
    State& state = TheState();
    std::lock_guard lock(state.mutex);
    Missing& missing = state.missing[buffer];
    missing = Missing{hash, text, {}};
    state.missing_by_hash[hash] = buffer;
    const bool dump = DumpOn();
    const bool replace = ReplaceOn();
    if (!dump && !replace) return;
    Dumper* dumper = ActiveDumper();
    if (!dumper) return;
    if (dump) dumper->DumpString(Context(hash), text, buffer);
    // New: nothing has been sized with it yet.
    if (replace) ReplaceMissing(base, buffer, missing, *dumper, state, false);
}

// Every lookup of a string.
extern "C" REX_FUNC(rex_sub_82218268) {
    if (g_pending.load(std::memory_order_relaxed) != 0 &&
        std::this_thread::get_id() == g_table_thread.load()) {
        const PPCContext saved = ctx;
        RunPending(ctx, base);
        ctx = saved;
    }
    // Show the local-list explanation only when no server was queried.
    namespace words = rmr::offline_words;
    static const uint32_t no_records = rules::KeyHash(words::kGameKey);
    if (ctx.r4.u32 == no_records) {
        static const uint32_t own = rules::KeyHash(words::kKey);
        ctx.r4.u64 = words::LookupKey(no_records, no_records, own, words::g_ready, larecomp::OnlineEnabled(),
                                      larecomp::settings::rmr_server.Get());
    }
    __imp__rex_sub_82218268(ctx, base);
}

void InitStringTableTools() {
    MC_INFO("[string-table] MCLA bridge registered.");

    // Watches the two settings and writes the dump. It never touches the game's
    // memory: what has to change there is asked of the game's thread.
    std::thread([]() {
        bool was_replace = false;
        bool was_dump = false;
        while (true) {
            const bool dump = DumpOn();
            const bool replace = ReplaceOn();
            if (replace != was_replace) {
                if (replace) {
                    if (Dumper* dumper = ActiveDumper()) dumper->Rescan();
                    g_pending.fetch_or(kPendingApply);
                } else {
                    g_pending.fetch_or(kPendingRestore);
                }
            }
            if (dump && !was_dump) g_pending.fetch_or(kPendingDump);
            const bool flush = dump || was_dump;  // one more pass after dumping goes off
            was_replace = replace;
            was_dump = dump;
            if (flush) {
                if (Dumper* dumper = ActiveDumper()) dumper->FlushDump();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }).detach();
}
#else // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>

#endif // REXGLUE_HAS_XEO3_TARGET
