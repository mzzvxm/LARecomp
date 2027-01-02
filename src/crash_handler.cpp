#ifndef REXGLUE_HAS_XEO3_TARGET
// larecomp - ReXGlue Recompiled Project
//
// This file is yours to edit. 'rexglue migrate' will NOT overwrite it.

#include "crash_handler.h"
#include "crash_abort_chain.h"
#include "crash_bounded.h"
#include "crash_guest_stack.h"
#include "crash_module_ring.h"
#include "crash_options.h"
#include "crash_names.h"
#include "crash_symtab.h"
#include "dbghelp_lock.h"
#include "exit_fast.h"
#include "larecomp_log.h"
#include "larecomp_version.h"
#include "mc_engine/input/pad_motors_stop.h"
#include "hang_report_os.h"
#include "process_exit.h"
#include "rage_fatal_note.h"
#include "mc_engine/hooks/swf_string_pool_note.h"
#include "title_memory.h"

#include <atomic>
#include <filesystem>

namespace {
bool g_windowless = false;
}

bool CrashDialogSuppressed() {
    return g_windowless || larecomp::crash::NoDialogFromEnvironment();
}

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>

#include "context_unwind.h"  // after NOMINMAX and windows.h: it brings windows.h in itself

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <exception>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include <rex/ppc/context.h>  // the guest thread's registers (GetBoundThread), for the guest call chain in a report
#include <rex/ppc/recompiled_code.h>  // kPPCFuncMappings, for the crash test that checks the names of the translated code

#include "mc_engine/menus/debug_menu.h"
#include "settings/larecomp_settings.h"

#pragma comment(lib, "dbghelp.lib")

namespace {

larecomp::OwnedMutex& g_sym_mtx = larecomp::DbghelpMutex();  // dbghelp is single-threaded; serialize handler entry (the thread report's symbol lookups take it too)
std::atomic<bool> g_no_dialog{false};

// An action can fault before the SDK opens a log or the title installs its crash logger.
LONG WINAPI EarlyWindowlessCrashHandler(EXCEPTION_POINTERS* ep) {
    const auto& exception = *ep->ExceptionRecord;
    std::fprintf(stderr, "LARecomp startup crash: exception 0x%08X at %p\n",
                 static_cast<unsigned>(exception.ExceptionCode), exception.ExceptionAddress);
    if (exception.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && exception.NumberParameters >= 2) {
        std::fprintf(stderr, "Access violation at %p\n",
                     reinterpret_cast<void*>(exception.ExceptionInformation[1]));
    }
    std::fflush(stderr);
    larecomp::EndProcessNow(static_cast<int>(larecomp::crash::kNoDialogExitCode));
}

// Hands what the logger holds to every sink, so the file has the last lines. rexglue 0.11: the SDK's logger is the only
// registry (spdlog is private to the SDK), and rex::log::Flush() is its call for a crash handler.
void FlushLogs() { rex::log::Flush(); }

void LogTitleMemory() {
    char buffer[192];
    larecomp::crash::Text text(buffer, sizeof(buffer));
    larecomp::title_memory::AppendSample(text, larecomp::title_memory::latest.Load());
    LARECOMP_CRASH_ERROR("{}", std::string_view(text.data(), text.size()));
}

// The game's own fatal-error routine ends its thread on a trap; the line it logged when it was called is far above the crash
// block by now (the SDK's report comes between, and the box keeps other threads logging), so the block says it again.
void LogRageFatal() {
    char buffer[larecomp::rage_fatal::kLineBufferBytes];
    larecomp::crash::Text text(buffer, sizeof(buffer));
    if (!larecomp::rage_fatal::latest.Append(text)) return;
    LARECOMP_CRASH_ERROR("{}", std::string_view(text.data(), text.size()));
}

void LogUiTextPool() {
    char buffer[larecomp::swf_pool::kLineBytes];
    larecomp::crash::Text text(buffer, sizeof(buffer));
    if (!larecomp::swf_pool::latest.Append(text)) return;
    LARECOMP_CRASH_ERROR("{}", std::string_view(text.data(), text.size()));
}

// The modules the process loaded and unloaded since InstallCrashLogger, for a fault at an address no module covers (a thread
// that starts in a DLL that has gone: crash_module_ring.h). The loader calls OnDllNotification with its lock held.
larecomp::crash::ModuleRing g_modules;
LARGE_INTEGER g_clock_frequency{};

uint64_t NowMicros() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return g_clock_frequency.QuadPart ? static_cast<uint64_t>(now.QuadPart) * 1000000ull /
                                            static_cast<uint64_t>(g_clock_frequency.QuadPart)
                                      : 0;
}

struct LdrUnicodeString {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};
struct LdrNotificationData {  // LDR_DLL_NOTIFICATION_DATA; the loaded and the unloaded form have the same layout
    ULONG Flags;
    const LdrUnicodeString* FullDllName;
    const LdrUnicodeString* BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
};

void NTAPI OnDllNotification(ULONG reason, const LdrNotificationData* data, PVOID) {
    if ((reason != 1 && reason != 2) || !data) return;  // 1 loaded, 2 unloaded
    char name[larecomp::crash::ModuleEvent::kNameBytes] = {};
    if (data->BaseDllName && data->BaseDllName->Buffer) {
        larecomp::crash::NarrowName(data->BaseDllName->Buffer, data->BaseDllName->Length / sizeof(wchar_t), name,
                                    sizeof(name));
    }
    g_modules.Record(reason == 1 ? larecomp::crash::ModuleEvent::kLoaded : larecomp::crash::ModuleEvent::kUnloaded,
                     reinterpret_cast<uint64_t>(data->DllBase), data->SizeOfImage, name, NowMicros(),
                     GetCurrentThreadId());
}

using NtQueryInformationThreadFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
NtQueryInformationThreadFn g_query_thread = nullptr;  // looked up once, at install: the report asks for nothing at crash time

void StartModuleHistory() {
    using Register = LONG(NTAPI*)(ULONG, void(NTAPI*)(ULONG, const LdrNotificationData*, PVOID), PVOID, PVOID*);
    QueryPerformanceFrequency(&g_clock_frequency);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return;
    g_query_thread = reinterpret_cast<NtQueryInformationThreadFn>(GetProcAddress(ntdll, "NtQueryInformationThread"));
    const auto reg = reinterpret_cast<Register>(GetProcAddress(ntdll, "LdrRegisterDllNotification"));
    PVOID cookie = nullptr;
    if (reg) reg(0, &OnDllNotification, nullptr, &cookie);  // for the life of the process
}

// Where the crashing thread began (what CreateThread was given), by NtQueryInformationThread(ThreadQuerySetWin32StartAddress).
uint64_t CurrentThreadStartAddress() {
    PVOID start = nullptr;
    if (!g_query_thread || g_query_thread(GetCurrentThread(), 9, &start, sizeof(start), nullptr) < 0) return 0;
    return reinterpret_cast<uint64_t>(start);
}

// Whether an image is mapped at the address. VirtualQuery reads the memory manager's own records: it takes no loader lock, so
// it answers while another thread is in the middle of a load or an unload, which is when a report like this is written.
bool AddressInMappedImage(uint64_t address) {
    MEMORY_BASIC_INFORMATION info{};
    return VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == sizeof(info) &&
           info.State == MEM_COMMIT && info.Type == MEM_IMAGE;
}

// After an access violation: the thread's first address, and, for a faulting address (the instruction or, for an
// execute fault, the address it jumped to) at which no image is mapped, which module covered it last and the
// loader events around the end of it.
void LogLoaderContext(const EXCEPTION_RECORD& er) {
    const uint64_t now = NowMicros();
    const uint64_t start = CurrentThreadStartAddress();
    if (start) {
        LARECOMP_CRASH_ERROR("[loader] this thread began at 0x{:016X}{}", start,
                             AddressInMappedImage(start) ? "" : ", which is in no loaded module");
    }
    uint64_t targets[2] = {reinterpret_cast<uint64_t>(er.ExceptionAddress), 0};
    if (er.NumberParameters >= 2 && er.ExceptionInformation[0] == 8 && er.ExceptionInformation[1] != targets[0]) {
        targets[1] = er.ExceptionInformation[1];
    }
    bool uncovered = false;
    for (const uint64_t address : targets) {
        if (address == 0 || AddressInMappedImage(address)) continue;
        uncovered = true;
        char text[400];
        larecomp::crash::DescribeUncovered(g_modules, address, now, text, sizeof(text));
        LARECOMP_CRASH_ERROR("[loader] {}", text);
    }
    if (start && start != targets[0] && start != targets[1] && !AddressInMappedImage(start)) {
        uncovered = true;
        char text[400];
        larecomp::crash::DescribeUncovered(g_modules, start, now, text, sizeof(text));
        LARECOMP_CRASH_ERROR("[loader] thread start: {}", text);
    }
    if (!uncovered) return;
    // The last loader events, newest first: what was going away or arriving just before.
    const uint64_t count = g_modules.Count();
    const uint64_t oldest = count > larecomp::crash::ModuleRing::kSlots ? count - larecomp::crash::ModuleRing::kSlots : 0;
    int shown = 0;
    for (uint64_t index = count; index-- > oldest && shown < 16;) {
        larecomp::crash::ModuleEvent event;
        if (!g_modules.Read(index, &event)) continue;  // dropped, or being written by another thread
        char line[200];
        larecomp::crash::FormatModuleEvent(event, now, line, sizeof(line));
        LARECOMP_CRASH_ERROR("[loader]   {}", line);
        ++shown;
    }
}

// The names of larecomp.exe's own functions (crash_symtab.h). A MinGW build has no PDB and dbghelp does not read its DWARF, so
// without this a frame inside the executable has no name; the build writes larecomp.exe.sym beside the executable from the
// symbol table it is about to strip. The translated game code's functions are in it too, named rex_sub_82XXXXXX or sub_82XXXXXX
// after the guest address. A missing, damaged or other build's file is "no names": a frame in the executable then shows its offset
// and "<no symbol>" (crash_names.h: dbghelp would name it with the executable's only export). The native Windows build makes no
// names file: it has a PDB, and dbghelp names its frames.
larecomp::crash::symtab::Table g_names;
HANDLE g_names_file = INVALID_HANDLE_VALUE;
uint64_t g_exe_base = 0;
uint64_t g_exe_size = 0;
larecomp::crash::symtab::ImageId g_exe_id;
char g_names_state[200] = "names not looked for";

bool ReadNamesFile(void*, uint64_t offset, void* buffer, size_t size) {
    return larecomp::crash::names::ReadFileAt(g_names_file, offset, buffer, size);
}

const uint8_t* AtLoadedExe(void*, uint32_t rva, uint32_t size) {
    if (static_cast<uint64_t>(rva) + size > g_exe_size) return nullptr;
    return reinterpret_cast<const uint8_t*>(g_exe_base) + rva;
}

void Describe(larecomp::crash::names::State state, const char* id, unsigned count) {
    larecomp::crash::names::DescribeState(g_names_state, sizeof(g_names_state), state, id, count,
                                          larecomp::crash::names::kBuildMakesNamesFile);
}

// Opens larecomp.exe.sym and keeps the handle (the report reads it with nothing to allocate or open). Fills g_names_state.
void OpenOwnNames() {
    namespace symtab = larecomp::crash::symtab;
    g_exe_base = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    g_exe_size = 0xFFFFFFFFull;  // until the headers say
    uint32_t image_size = 0;
    if (!g_exe_base || !symtab::ImageIdOf(symtab::ImageView{&AtLoadedExe, nullptr}, &g_exe_id, &image_size)) {
        g_exe_size = 0;
        Describe(larecomp::crash::names::State::kHeadersUnreadable, nullptr, 0);
        return;
    }
    g_exe_size = image_size;
    char id[33];
    symtab::IdText(g_exe_id, id);
    if (!larecomp::crash::names::kBuildMakesNamesFile) {
        // The native Windows build: a PDB, read by dbghelp, names the frames, and no larecomp.exe.sym is made for it.
        Describe(larecomp::crash::names::State::kFromPdb, id, 0);
        return;
    }
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) {
        Describe(larecomp::crash::names::State::kPathUnreadable, id, 0);
        return;
    }
    path.resize(length);
    path += L".sym";
    g_names_file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_names_file == INVALID_HANDLE_VALUE) {
        Describe(larecomp::crash::names::State::kNoFile, id, 0);
        return;
    }
    LARGE_INTEGER bytes{};
    const bool sized = GetFileSizeEx(g_names_file, &bytes) != FALSE;
    const auto state = sized ? g_names.Open(symtab::Io{&ReadNamesFile, nullptr}, static_cast<uint64_t>(bytes.QuadPart), g_exe_id,
                                            image_size)
                             : symtab::Table::State::kNotATable;
    if (state == symtab::Table::State::kOpen) {
        Describe(larecomp::crash::names::State::kOpen, id, static_cast<unsigned>(g_names.count()));
        return;
    }
    CloseHandle(g_names_file);
    g_names_file = INVALID_HANDLE_VALUE;
    Describe(state == symtab::Table::State::kOtherBuild ? larecomp::crash::names::State::kOtherBuild
                                                        : larecomp::crash::names::State::kDamaged,
             id, 0);
}

// A name for an address in larecomp.exe (crash_names.h decides who names it): the function that covers it, and how far in the
// address is. `is_return`: the address is where a call returns to. Reads the file through its open handle; allocates nothing.
larecomp::crash::names::Answer NameOwnAddress(uint64_t address, bool is_return, char* name, size_t cap, uint64_t* displacement) {
    larecomp::crash::names::Own own;
    own.table = &g_names;
    own.io = larecomp::crash::symtab::Io{&ReadNamesFile, nullptr};
    own.image = larecomp::crash::names::OwnImage{g_exe_base, g_exe_size};
    return larecomp::crash::names::NameAddress(own, address, is_return, name, cap, displacement);
}

// The thread report's hook (hang_report_os.h) is the same decision.
larecomp::hangreport::NameAnswer HangReportName(uint64_t address, bool is_return, char* name, size_t cap, uint64_t* displacement) {
    switch (NameOwnAddress(address, is_return, name, cap, displacement)) {
        case larecomp::crash::names::Answer::kNamed: return larecomp::hangreport::NameAnswer::kNamed;
        case larecomp::crash::names::Answer::kNoName: return larecomp::hangreport::NameAnswer::kNoName;
        case larecomp::crash::names::Answer::kNotMine: break;
    }
    return larecomp::hangreport::NameAnswer::kNotMine;
}

// The line of a crash report that says whether the frames in larecomp.exe could be named, and which build the names are for.
void LogOwnNamesState() {
    const char* const state = g_names_state;
    LARECOMP_CRASH_ERROR("Names: {}", state);
}

// Resolve one host address to "module+off  symbol+off (file:line)" and log it. `is_return`: the address is where a call
// returns to, so the function is the one that holds the byte before it (a call that ends a function, as one to abort() does,
// returns to the next function). The offset printed is that of the address itself.
// A name in larecomp.exe comes from larecomp.exe.sym (NameOwnAddress; "<no symbol>" without one on a MinGW build); other modules are named by dbghelp.
// `names` false (dbghelp is not ours): the names file is asked all the same, as it needs no dbghelp; an address that needs dbghelp has the module and the
// offset only (ChooseFrameName).
void LogAddr(const char* label, DWORD64 a, bool names = true, bool is_return = false) {
    HANDLE proc = GetCurrentProcess();
    const DWORD64 at = larecomp::crash::names::LookupAddress(a, is_return);
    char own[larecomp::crash::symtab::kMaxNameBytes + 1];
    uint64_t own_disp = 0;
    const auto answer = NameOwnAddress(a, is_return, own, sizeof(own), &own_disp);
    const auto choice = larecomp::crash::names::ChooseFrameName(answer, names);

    char modname[64] = "?";
    DWORD64 modbase = 0;
    HMODULE mod = nullptr;
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(a), &mod) &&
        mod) {
        modbase = reinterpret_cast<DWORD64>(mod);
        char full[MAX_PATH];
        if (GetModuleFileNameA(mod, full, MAX_PATH)) {
            const char* b = std::strrchr(full, '\\');
            std::snprintf(modname, sizeof(modname), "%s", b ? b + 1 : full);
        }
    }

    // std::format (the SDK's log macros) takes a C string by pointer; an array argument is the one spelling left to doubt.
    const char* const mod_name = modname;

    if (choice == larecomp::crash::names::FrameName::kBusy) {
        LARECOMP_CRASH_ERROR("  {} 0x{:016X}  {}+0x{:X}  <no names: dbghelp is busy>", label, a, mod_name, a - modbase);
        return;
    }

    char symbuf[sizeof(SYMBOL_INFO) + 512] = {};
    auto* si = reinterpret_cast<SYMBOL_INFO*>(symbuf);
    si->SizeOfStruct = sizeof(SYMBOL_INFO);
    si->MaxNameLen = 512;
    DWORD64 sdisp = 0;
    const char* sym = nullptr;
    if (choice == larecomp::crash::names::FrameName::kOwnName) {
        sym = own;
        sdisp = own_disp;
    } else if (choice == larecomp::crash::names::FrameName::kFromDbghelp && SymFromAddr(proc, at, &sdisp, si)) {
        sym = si->Name;
        sdisp += a - at;
    }

    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof(line);
    DWORD ldisp = 0;
    bool haveline = choice == larecomp::crash::names::FrameName::kFromDbghelp && SymGetLineFromAddr64(proc, at, &ldisp, &line) != FALSE;

    if (sym && haveline) {
        LARECOMP_CRASH_ERROR("  {} 0x{:016X}  {}+0x{:X}  {}+0x{:X}  ({}:{})", label, a, mod_name,
                             a - modbase, sym, sdisp, line.FileName, line.LineNumber);
    } else if (sym) {
        LARECOMP_CRASH_ERROR("  {} 0x{:016X}  {}+0x{:X}  {}+0x{:X}", label, a, mod_name, a - modbase,
                             sym, sdisp);
    } else {
        LARECOMP_CRASH_ERROR("  {} 0x{:016X}  {}+0x{:X}  <no symbol>", label, a, mod_name,
                             a - modbase);
    }
}

}  // namespace

static LONG WINAPI CrashHandler(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    std::unique_lock<larecomp::OwnedMutex> lock(g_sym_mtx, std::defer_lock);
    const bool names = larecomp::LockWithin(lock, larecomp::kCrashReportWait);

    const auto* er = ep->ExceptionRecord;
    // A rumbling pad would run on through the report and after the process. Bounded: a driver call may not hold the report back.
    larecomp::crash::RunWithin(std::chrono::milliseconds(200), [] { larecomp::pad_motors::Now(); });
    LARECOMP_CRASH_ERROR("!!! CRASH DETECTED !!!");
    if (!names) LARECOMP_CRASH_ERROR("dbghelp is held by a symbol lookup that has not returned: frames dbghelp would name have addresses only");
    LARECOMP_CRASH_ERROR("Build: {}", larecomp::kBuildId);
    LogOwnNamesState();
    LogTitleMemory();
    LogRageFatal();
    LogUiTextPool();
    LARECOMP_CRASH_ERROR("Code: 0x{:08X} at address 0x{:016X}",
                         static_cast<unsigned>(er->ExceptionCode),
                         reinterpret_cast<std::uintptr_t>(er->ExceptionAddress));

    // Access violations carry the operation (read/write/exec) and target address.
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        const char* op = er->ExceptionInformation[0] == 0   ? "read"
                         : er->ExceptionInformation[0] == 1 ? "write"
                         : er->ExceptionInformation[0] == 8 ? "execute (DEP)"
                                                            : "?";
        LARECOMP_CRASH_ERROR("Access violation: {} at 0x{:016X}", op,
                             static_cast<std::uintptr_t>(er->ExceptionInformation[1]));
        LogLoaderContext(*er);
    }

    // Faulting instruction pointer, resolved.
    LARECOMP_CRASH_ERROR("Faulting instruction:");
    LogAddr("PC", reinterpret_cast<DWORD64>(er->ExceptionAddress), names);

    // Walk the call stack from the crash context (not the handler's own stack).
    LARECOMP_CRASH_ERROR("Stack trace:");
    CONTEXT ctx = *ep->ContextRecord;
    STACKFRAME64 sf{};
#if defined(_M_X64) || defined(__x86_64__)
    sf.AddrPC.Offset = ctx.Rip;
    sf.AddrFrame.Offset = ctx.Rbp;
    sf.AddrStack.Offset = ctx.Rsp;
    const DWORD machine = IMAGE_FILE_MACHINE_AMD64;
#else
    sf.AddrPC.Offset = ctx.Eip;
    sf.AddrFrame.Offset = ctx.Ebp;
    sf.AddrStack.Offset = ctx.Esp;
    const DWORD machine = IMAGE_FILE_MACHINE_I386;
#endif
    sf.AddrPC.Mode = AddrModeFlat;
    sf.AddrFrame.Mode = AddrModeFlat;
    sf.AddrStack.Mode = AddrModeFlat;

    HANDLE proc = GetCurrentProcess();
    HANDLE thr = GetCurrentThread();
    for (int frame = 0; names && frame < 48; ++frame) {
        if (!StackWalk64(machine, proc, thr, &sf, &ctx, nullptr, SymFunctionTableAccess64,
                         SymGetModuleBase64, nullptr)) {
            break;
        }
        if (sf.AddrPC.Offset == 0) break;
        char lbl[8];
        std::snprintf(lbl, sizeof(lbl), "#%02d", frame);
        LogAddr(lbl, sf.AddrPC.Offset, true, frame != 0);
    }
#if defined(_M_X64) || defined(__x86_64__)
    if (!names) {
        // Without dbghelp the stack is walked with the modules' own unwind tables (context_unwind.h), under the fault guard a walk through a bad stack needs.
        uint64_t frames[48];
        const int count = larecomp::UnwindContextGuarded(*ep->ContextRecord, frames, 48);
        for (int frame = 0; frame < count; ++frame) {
            char lbl[8];
            std::snprintf(lbl, sizeof(lbl), "#%02d", frame);
            LogAddr(lbl, frames[frame], false, frame != 0);
        }
    }
#endif

    FlushLogs();

    // When dialogs are suppressed, the SDK's reporter has written its report and skipped its box (LarecompApp::
    // GetCrashOptions) and has called this filter last, so nothing is left to write. End the process here with a status of its
    // own instead of going on to Windows Error Reporting (its box, its minutes-long dump), so a test run sees the end at once.
    if (g_no_dialog.load()) {
        larecomp::EndProcessNow(static_cast<int>(larecomp::crash::kNoDialogExitCode));
    }

    return EXCEPTION_CONTINUE_SEARCH;
}

namespace {

// The guest thread's own call chain (crash_guest_stack.h), for a report written on a guest thread: the host frames of such a report are
// translated functions of no use by name until the names file matches, and the guest's own addresses say which game function was running.
// The thread's last indirect call target is the bad pointer of "call to an invalid or unregistered function". Nothing is written on a thread
// that is not a guest thread.
bool ReadGuestWord(void* base, uint32_t address, uint32_t* value) {
    uint32_t raw = 0;
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), static_cast<const uint8_t*>(base) + address, &raw, sizeof(raw), &got) || got != sizeof(raw)) return false;
    *value = _byteswap_ulong(raw);
    return true;
}

struct GuestFunctionName {
    char text[larecomp::crash::kGuestNameBuffer];
};

GuestFunctionName NameGuestAddress(const PPCFuncMapping* first, const PPCFuncMapping* last, uint32_t address) {
    GuestFunctionName name{};
    const auto start_of = [](const PPCFuncMapping& m) { return static_cast<uint32_t>(m.address); };
    larecomp::crash::FormatGuestName(name.text, sizeof(name.text), first, last, start_of, address);
    return name;
}

void LogGuestChain(const rex::ppc::BoundThread& bound) {
    if (!bound.ctx || !bound.base) return;
    const PPCFuncMapping* const first = kPPCFuncMappings;
    const PPCFuncMapping* last = first;
    while (last->host) ++last;
    if (first == last) return;
    larecomp::crash::GuestCodeRange code{0xFFFFFFFFu, 0};
    for (const PPCFuncMapping* m = first; m != last; ++m) {
        const uint32_t a = static_cast<uint32_t>(m->address);
        if (a < code.begin) code.begin = a;
        if (a > code.end) code.end = a;
    }
    code.end += 0x40000;  // the last function's own length
    const PPCContext& ctx = *bound.ctx;
    const uint32_t lr = static_cast<uint32_t>(ctx.lr);
    LARECOMP_CRASH_ERROR("Guest thread: lr 0x{:08X}, last indirect call target 0x{:08X}, r1 0x{:08X}, r3 0x{:08X}, r4 0x{:08X}, r5 0x{:08X}", lr,
                         ctx.last_indirect_target, ctx.r1.u32, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
    LARECOMP_CRASH_ERROR("Guest link register: 0x{:08X}  {} (return address of the last bl or bctrl translated code made: the bad call's site, unless a host hook or "
                         "a tail jump through ctr made the call)",
                         lr, code.Holds(lr) ? NameGuestAddress(first, last, lr).text : "not an address in translated code");
    uint32_t chain[32];
    const size_t count = larecomp::crash::WalkGuestStack(&ReadGuestWord, bound.base, ctx.r1.u32, code, chain, 32);
    LARECOMP_CRASH_ERROR("Guest return addresses read from the stack, innermost first ({} found; a function entered through the register-save helper "
                         "writes none, so the list can stop early or hold an old one):", count);
    for (size_t i = 0; i < count; ++i) {
        const GuestFunctionName name = NameGuestAddress(first, last, chain[i]);
        LARECOMP_CRASH_ERROR("  s{:02d} 0x{:08X}  {}", static_cast<int>(i + 1), chain[i], name.text);
    }
}

// What a report reads from the thread that crashed: taken first, because the helper thread that writes the report (RunWithin below) has another
// stack and no guest thread of its own. One report is written per process.
struct ReportInput {
    char reason[48] = {};
    char detail[512] = {};
    DWORD thread_id = 0;
    void* frames[48] = {};
    USHORT frame_count = 0;
    rex::ppc::BoundThread bound{};
};
ReportInput g_report_input;

// The longest the report may take, then it is left behind and the runtime's report goes on; and the time for symbol lookups, then the frames still
// to come have an address and a module only (crash_bounded.h).
constexpr std::chrono::milliseconds kReportBound{5000};
constexpr std::chrono::milliseconds kSymbolBudget{2000};

// A write straight to the process's standard error handle: no logger lock, no C library lock, no allocation.
void WriteRaw(const char* text) {
    const HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    DWORD written = 0;
    if (out && out != INVALID_HANDLE_VALUE) WriteFile(out, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
}

// For a report that has no helper thread (an allocation or the thread failed): what can be written without a wait, the marker and the guest
// thread's registers, and to standard error, because the log's lock may be held.
void WriteReportInline(const ReportInput& in) {
    char line[200];
    std::snprintf(line, sizeof(line), "!!! ABORT DETECTED !!! (%s)\n", in.reason);
    WriteRaw(line);
    if (!in.bound.ctx) return;
    const PPCContext& ctx = *in.bound.ctx;
    std::snprintf(line, sizeof(line), "Guest thread: lr 0x%08X, last indirect call target 0x%08X, r1 0x%08X\n", static_cast<unsigned>(ctx.lr),
                  static_cast<unsigned>(ctx.last_indirect_target), static_cast<unsigned>(ctx.r1.u32));
    WriteRaw(line);
}

void WriteReport(const ReportInput& in) {
    // The marker first: the crash screen and the tests look for it, and the dbghelp lock below can take its whole wait.
    LARECOMP_CRASH_ERROR("!!! ABORT DETECTED !!! ({})", in.reason);
    std::unique_lock<larecomp::OwnedMutex> lock(g_sym_mtx, std::defer_lock);
    const bool names = larecomp::LockWithin(lock, larecomp::kCrashReportWait);
    if (!names) LARECOMP_CRASH_ERROR("dbghelp is held by a symbol lookup that has not returned: frames dbghelp would name have addresses only");
    LARECOMP_CRASH_ERROR("Build: {}", larecomp::kBuildId);
    LogOwnNamesState();
    LogTitleMemory();
    LogRageFatal();
    LogUiTextPool();
    LARECOMP_CRASH_ERROR("Thread: {} (this report is written by a helper thread: the [t...] tag is the helper's)", static_cast<unsigned>(in.thread_id));
    if (in.detail[0]) {
        LARECOMP_CRASH_ERROR("Detail: {}", static_cast<const char*>(in.detail));
    }
    // The guest lines need no symbol lookup: they come before the frames, which a lookup that never returns could hold back.
    LogGuestChain(in.bound);
    LARECOMP_CRASH_ERROR("Stack trace:");
    const larecomp::crash::TimeBudget symbols(kSymbolBudget);
    larecomp::crash::ForEachFrame(in.frame_count, symbols, [&](size_t i, bool lookups_allowed) {
        char lbl[8];
        std::snprintf(lbl, sizeof(lbl), "#%02d", int(i));
        LogAddr(lbl, reinterpret_cast<DWORD64>(in.frames[i]), names && lookups_allowed, true);
    });
    FlushLogs();
}

// Stack trace for deaths that carry no EXCEPTION_POINTERS: std::terminate,
// abort(), a CRT invalid parameter, a pure virtual call. SetUnhandledException
// Filter never sees these - the process is gone before any exception is raised,
// which is what "it crashed and left no log" looks like.
void LogCurrentStack(const char* reason, const char* detail = nullptr) {
    // One named report per process: an uncaught exception ends in abort(), which comes here again.
    static std::atomic<bool> written{false};
    const bool first = !written.exchange(true);
    if (first) larecomp::crash::RunWithin(std::chrono::milliseconds(200), [] { larecomp::pad_motors::Now(); });
    if (first) {
        std::snprintf(g_report_input.reason, sizeof(g_report_input.reason), "%s", reason);
        std::snprintf(g_report_input.detail, sizeof(g_report_input.detail), "%s", detail ? detail : "");
        g_report_input.thread_id = GetCurrentThreadId();
        g_report_input.frame_count = RtlCaptureStackBackTrace(0, 48, g_report_input.frames, nullptr);
        g_report_input.bound = rex::ppc::GetBoundThread();
    }
    // Whatever the report waits on (the log's lock, a symbol lookup), it is left behind after kReportBound: it may not hold back the runtime's.
    // The notes go to standard error, because the log may be what is stuck.
    const larecomp::crash::RunResult result = larecomp::crash::RunWithin(kReportBound, [first, reason] {
        if (first) {
            WriteReport(g_report_input);
        } else {
            LARECOMP_CRASH_ERROR("[crash] {} follows the report above; it is not written again", reason);
            FlushLogs();
        }
    });
    if (result == larecomp::crash::RunResult::kNotStarted && first) WriteReportInline(g_report_input);
    if (result == larecomp::crash::RunResult::kTimedOut) WriteRaw("LARecomp: the crash report did not finish in time; going on without it\n");
}

// The runtime's SIGABRT and terminate handlers, which replace ours when it starts, are kept here and run after our report (crash_abort_chain.h).
larecomp::crash::CrashChain g_crash_chain;

void OnTerminate() {
    std::string detail;
    // An uncaught C++ exception is the usual reason terminate runs; recover its
    // message by rethrowing inside the handler, which is legal here.
    if (std::current_exception()) {
        try {
            std::rethrow_exception(std::current_exception());
        } catch (const std::exception& e) {
            detail = std::string("uncaught std::exception: ") + e.what();
        } catch (...) {
            detail = "uncaught non-std exception";
        }
    }
    // Our report first, then the runtime's handler (it ends in a message box when a window exists, then abort(), which reaches OnAbortSignal),
    // then the end. Not the default terminate handler, which would abort into Windows Error Reporting and can hang with no debugger.
    // Not std::_Exit: that still ends in ExitProcess, whose DLL detach destroys a
    // live graphics driver (process_exit.h), a second failure behind this one.
    g_crash_chain.RunTerminate(larecomp::crash::ReportStep{[&detail] { LogCurrentStack("std::terminate", detail.c_str()); }},
                               larecomp::crash::EndStep{[] { larecomp::EndProcessNow(3); }});
}

void OnAbortSignal(int signal) {
    // Our report first, written and flushed: the runtime's handler ends in a message box when a window exists, and nothing after it runs until
    // the box is closed. Then the runtime's report (the guest thread's registers), then the end.
    g_crash_chain.RunAbort(signal, larecomp::crash::ReportStep{[] { LogCurrentStack("abort()"); }},
                           larecomp::crash::EndStep{[] { larecomp::EndProcessNow(3); }});
}

void OnInvalidParameter(const wchar_t* expression, const wchar_t* function, const wchar_t* file,
                        unsigned int line, uintptr_t) {
    char detail[512];
    std::snprintf(detail, sizeof(detail), "%ls in %ls (%ls:%u)",
                  expression ? expression : L"<no expression>", function ? function : L"<unknown>",
                  file ? file : L"<no file>", line);
    LogCurrentStack("CRT invalid parameter", detail);
    larecomp::EndProcessNow(3);
}

void OnPureCall() {
    LogCurrentStack("pure virtual call");
    larecomp::EndProcessNow(3);
}

}  // namespace

namespace {

// ---- the crash test (mcla_test_crash) -------------------------------------------------------------

// segv: a write to address 0x10 on a worker thread, a fault inside the game's own code (the report's control: the module
// lines say nothing is missing).
[[noreturn]] void TestWriteNull() {
    volatile int* p = reinterpret_cast<volatile int*>(0x10);
    *p = 1;
    std::abort();
}

// unloaded: a thread that starts at an address inside a DLL that has just been freed, as one does when a driver's helper
// leaves while a timer of its own is about to start a thread in it. A system DLL this process has not loaded is loaded and
// freed; the test goes on only if the module really left (nothing mapped at its entry point any more).
void TestStartThreadInUnloadedModule() {
    static const char* const kCandidates[] = {"msimg32.dll", "dpapi.dll", "slc.dll", "tzres.dll", "mfperfhelper.dll"};
    for (const char* name : kCandidates) {
        if (GetModuleHandleA(name)) {
            LARECOMP_CRASH_WARN("[crash-test] unloaded: {} is loaded in this process already; not used", name);
            continue;
        }
        const HMODULE module = LoadLibraryExA(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            LARECOMP_CRASH_WARN("[crash-test] unloaded: {} would not load (error {}); not used", name, GetLastError());
            continue;
        }
        auto* const base = reinterpret_cast<std::uint8_t*>(module);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        const std::uintptr_t entry_rva = nt->OptionalHeader.AddressOfEntryPoint;
        const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(base) + (entry_rva ? entry_rva : 0x1000);
        const std::uint32_t image_size = nt->OptionalHeader.SizeOfImage;
        FreeLibrary(module);
        MEMORY_BASIC_INFORMATION info{};
        const bool mapped = VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == sizeof(info) &&
                            info.State != MEM_FREE;
        if (GetModuleHandleA(name) || mapped) {
            LARECOMP_CRASH_ERROR("[crash-test] unloaded: {} did not leave the process after FreeLibrary (0x{:016X} is still "
                                 "mapped); the test is not run",
                                 name, address);
            return;
        }
        LARECOMP_CRASH_WARN("[crash-test] unloaded: {} (base 0x{:016X}, size 0x{:X}) was loaded and freed; starting a thread "
                            "at 0x{:016X}, where it was",
                            name, reinterpret_cast<std::uintptr_t>(base), image_size, address);
        FlushLogs();
        const HANDLE thread = CreateThread(nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(address), nullptr, 0, nullptr);
        if (!thread) {
            LARECOMP_CRASH_ERROR("[crash-test] unloaded: CreateThread failed (error {})", GetLastError());
            return;
        }
        // The new thread faults at once; the crash report ends the process. Wait for it.
        WaitForSingleObject(thread, 10000);
        LARECOMP_CRASH_ERROR("[crash-test] unloaded: the thread ended without a crash");
        return;
    }
    LARECOMP_CRASH_ERROR("[crash-test] unloaded: no candidate DLL could be loaded and freed");
}

// segv-held and invalid-held: another thread takes dbghelp's lock and never lets go, as a symbol lookup that never returns does, and then this thread crashes: segv-held with the
// exception filter's report, invalid-held with the abort report (the one the C library's invalid-parameter handler writes). Either report must wait for the lock for no more than its
// limit, say that it has no names, and write the addresses it can still read (the module and the offset of each frame). On the Microsoft runtime an uncaught exception on a worker
// thread is not a way to reach the abort report: its terminate handler belongs to the thread that set it, and the runtime's own report takes the abort. Whether the libc++ build
// behaves the same has not been looked at, so nothing here depends on it.
void HoldDbghelpForever(const std::string& mode) {
    static std::atomic<bool> holding{false};
    std::thread([]() {
        std::lock_guard<larecomp::OwnedMutex> hold(g_sym_mtx);
        holding.store(true);
        for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
    }).detach();
    for (int waited = 0; !holding.load() && waited < 5000; ++waited) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    LARECOMP_CRASH_WARN("[crash-test] {}: dbghelp's lock is {} by another thread", mode, holding.load() ? "held" : "NOT held (no thread took it in 5 s)");
}

// The log's end of the thread report the names test asks for: one error line each, under one tag.
class CrashTestReportLog final : public larecomp::hangreport::Sink {
 public:
  void Line(const char* text) override { LARECOMP_CRASH_ERROR("[threads] {}", text); }
};

// names: what larecomp.exe.sym says about the translated game code, then the stack of every thread (the guest's threads are
// inside translated functions), then the crash of segv. The translated code's functions are named after the guest address
// (rex_sub_82XXXXXX, or sub_82XXXXXX in the other partition), and kPPCFuncMappings holds every one with its host function: so
// each can be looked up in the name file and compared with the name it has to have.
void TestNames() {
    if (!larecomp::crash::names::kBuildMakesNamesFile) {
        LARECOMP_CRASH_WARN("[crash-test] names: this build makes no larecomp.exe.sym, its frames are named from the PDB by dbghelp: nothing to count");
    }
    std::uint64_t total = 0, same = 0, other = 0, none = 0;
    int shown = 0;
    for (const PPCFuncMapping* m = kPPCFuncMappings; m->host; ++m) {
        ++total;
        char name[larecomp::crash::symtab::kMaxNameBytes + 1];
        std::uint64_t displacement = 0;
        const auto host = reinterpret_cast<std::uint64_t>(m->host);
        if (NameOwnAddress(host, false, name, sizeof(name), &displacement) != larecomp::crash::names::Answer::kNamed) {
            ++none;
            continue;
        }
        char wanted[32], wanted_plain[32];
        std::snprintf(wanted, sizeof(wanted), "rex_sub_%08X", static_cast<unsigned>(m->address));
        std::snprintf(wanted_plain, sizeof(wanted_plain), "sub_%08X", static_cast<unsigned>(m->address));
        if (displacement == 0 && (std::strcmp(name, wanted) == 0 || std::strcmp(name, wanted_plain) == 0)) {
            ++same;
            continue;
        }
        ++other;
        if (shown++ < 5) {
            LARECOMP_CRASH_WARN("[crash-test] names: guest 0x{:08X} at host 0x{:016X} is named {}+0x{:X}", static_cast<unsigned>(m->address),
                                host, std::string_view(name), displacement);
        }
    }
    LARECOMP_CRASH_WARN("[crash-test] names: {} translated functions: {} named after their guest address at their start, {} named otherwise "
                        "(functions the linker folded into one, or a stub of another name), {} not named",
                        total, same, other, none);
    CrashTestReportLog sink;
    larecomp::hangreport::Options options;
    options.words.reason = "mcla_test_crash=names";
    larecomp::hangreport::RunInThisProcess(options, sink);
    TestWriteNull();
}

// abort-guest: set by the worker thread, taken by the guest thread's hook (CrashTestGuestAbortDue).
std::atomic<bool> g_guest_abort_wanted{false};

void RunCrashTest(const std::string& mode) {
    if (mode == "segv") {
        TestWriteNull();
    } else if (mode == "names") {
        TestNames();
    } else if (mode == "unloaded") {
        TestStartThreadInUnloadedModule();
    } else if (mode == "segv-held") {
        HoldDbghelpForever(mode);
        TestWriteNull();
    } else if (mode == "invalid-held") {
        HoldDbghelpForever(mode);
        const auto handler = _get_invalid_parameter_handler();
        if (handler) handler(L"mcla_test_crash=invalid-held", L"RunCrashTest", L"crash_handler.cpp", 0, 0);
        LARECOMP_CRASH_ERROR("[crash-test] invalid-held: the invalid-parameter handler returned or is not set");
    } else if (mode == "abort-guest") {
        // The main guest thread makes the bad call at its next frame (CrashTestGuestAbortDue): the report is written on a guest thread, with
        // the guest lines.
        LARECOMP_CRASH_WARN("[crash-test] abort-guest: the main guest thread calls an address no function holds at its next frame");
        g_guest_abort_wanted.store(true);
    } else if (mode == "abort") {
        // abort() on a worker thread, as the runtime's "call to an invalid or unregistered function" ends: the log must hold the runtime's
        // report and then "ABORT DETECTED" with the frames named, and the process must end at once with status 3.
        std::abort();
    } else {
        LARECOMP_CRASH_ERROR("[crash-test] unknown mode '{}' (segv, names, unloaded, segv-held, invalid-held, abort, abort-guest)", mode);
    }
}

// mcla_test_crash=MODE[:SECONDS], 5 seconds by default, behind the same gate as everything hidden.
void ArmCrashTest() {
    const std::string spec = larecomp::settings::mcla_test_crash.Get();
    if (spec.empty()) return;
    if (!larecomp::DebugMenuUnlocked()) {
        LARECOMP_CRASH_WARN("[crash-test] mcla_test_crash='{}' ignored: the debug menu is locked (--debug_menu)", spec);
        return;
    }
    std::string mode = spec;
    int seconds = 5;
    if (const auto colon = spec.find(':'); colon != std::string::npos) {
        mode = spec.substr(0, colon);
        seconds = std::atoi(spec.c_str() + colon + 1);
        if (seconds < 0) seconds = 0;
    }
    LARECOMP_CRASH_WARN("[crash-test] mcla_test_crash: '{}' in {} s on a worker thread; the game will die", mode, seconds);
    std::thread([mode, seconds]() {
        std::this_thread::sleep_for(std::chrono::seconds(seconds));
        RunCrashTest(mode);
    }).detach();
}

}  // namespace

void InstallCrashLogger() {
    static bool installed = false;
    if (installed) return;
    installed = true;
    g_no_dialog.store(CrashDialogSuppressed());

    StartModuleHistory();
    OpenOwnNames();
    larecomp::hangreport::SetNameLookup(&HangReportName);

    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);

    SetUnhandledExceptionFilter(&CrashHandler);

    // The paths above kill the process without ever raising an exception, so
    // without these the log just stops mid-line with no reason recorded.
    std::set_terminate(&OnTerminate);
    // rex::Init then calls std::signal(SIGABRT, AbortSignal) (SDK src/base/crash_win.cpp, InstallPlatform), which replaces this
    // handler and does not call it (it keeps ours only to put it back at uninstall). So TakeBackCrashHandlers (from GetCrashOptions) puts
    // OnAbortSignal on the signal again, and OnAbortSignal runs the SDK's handler after our report (crash_abort_chain.h). The unhandled-exception
    // filter is not affected: the SDK's filter calls ours (its g_previous_filter).
    std::signal(SIGABRT, &OnAbortSignal);
    // Keep abort() on the signal path instead of letting the CRT fast-fail
    // straight into Windows Error Reporting, and drop the modal abort message.
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _set_invalid_parameter_handler(&OnInvalidParameter);
    _set_purecall_handler(&OnPureCall);

    // Separates "the process crashed" from "the process exited on purpose":
    // EndProcessNow (the shutdown watchdog and the crash paths above) skips this,
    // a normal exit does not, and an unhandled exception reaches neither.
    // The fast exit (exit_fast.h: the process ends right after the orderly shutdown, without the C runtime's exit) calls the same note itself.
    larecomp::exitfast::SetNote(&NoteProcessExiting);
    std::atexit([]() { NoteProcessExiting(); });
}

void NoteProcessExiting() {
    static std::atomic<bool> noted{false};
    if (noted.exchange(true)) return;  // once, whichever of the two ways of ending the process gets here
    LARECOMP_CRASH_INFO("Process exiting normally (exit/return from main)");
    FlushLogs();
}

// The runtime puts its SIGABRT and terminate handlers over ours on the first line of rex::Init. Take them back, and run the runtime's after our
// report. Called again it changes nothing.
void TakeBackCrashHandlers() {
    g_crash_chain.TakeBack(&OnAbortSignal, &OnTerminate);
}

bool CrashTestGuestAbortDue() {
    return g_guest_abort_wanted.load(std::memory_order_relaxed) && g_guest_abort_wanted.exchange(false);
}

// Once the title's memory exists (OnTitleLaunch): the hidden crash test is armed here, so it runs with the game up.
void InstallCrashLoggerAfterRuntime() {
    static bool armed = false;
    if (armed) return;
    armed = true;
    const char* const state = g_names_state;
    LARECOMP_CRASH_INFO("[crash] names for this build: {}", state);
    ArmCrashTest();
}

#else

#if defined(__linux__)
// The Linux crash logger. The machinery (signal handlers on a signal stack, the async-signal-safe
// report, the ELF symbol lookup) is in crash_report_linux.h and crash_report_util.h, which need
// nothing of the game or the SDK; this file is the glue: where the log is, how the runtime's own
// fault handling is chained with, std::terminate, the exit marker and the crash test.
//
// How it chains with the runtime (rexglue 0.11). The runtime handles SIGSEGV and SIGILL itself (write
// watches on guest memory, MMIO): rex::platform::ExceptionHandler keeps a list of callbacks and calls them
// in the order they were installed until one returns true. A fault that no callback takes is forwarded (ForwardSignal, src/base/exception_handler_posix.cpp) to the action that was installed
// before the runtime's own, which here is our early FatalSignalHandler (crash_report_linux.h). With no such
// handler (SIG_DFL or SIG_IGN), or when the same fault comes back too often, the SDK writes its own report,
// restores the default action and re-raises. So the 0.10 trap is gone: there the handler never chained and
// never restored the default action, and a fault nothing took ran again and faulted again for ever.
//
// The SDK's own crash reporter (rex::Init, src/base/crash_posix.cpp) puts its handler only on a signal that
// still has the default action, and InstallCrashLogger() runs in the app constructor, before rex::Init:
// on Linux our handlers already hold SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGABRT, so the SDK's reporter
// leaves all five to us and a crash writes one report, ours. (On Windows it is the other way round for
// SIGABRT: see InstallCrashLogger.) SIGTRAP is ours too, and the SDK's reporter has no handler for it: without
// ours a trap would end the process with no report at all.
//
// InstallCrashLoggerAfterRuntime() therefore (1) registers OnUnconsumedFault AFTER the runtime's own
// callback (the SDK adds that one when TitleRuntime::Load makes the guest memory, so the call belongs in
// OnTitleLaunch, not OnInit: from OnInit the logger's callback came first and EVERY fault, a GPU write
// watch included, was reported as a crash and ended the process; the 2026-11-21 Linux boot check died
// that way on the first write to a watched guest page, and the guard in the function refuses an early
// call), so it is reached only for a fault that nothing consumed; it writes the report (with the
// operation and address the runtime's Exception carries), restores the default action and returns false,
// and the runtime then forwards the fault to our early handler, which finds the report written and ends
// the process with the normal status and core dump.
//
// And (2) puts a wrapper on SIGSEGV and SIGILL with SA_ONSTACK that calls the runtime's handler first (what
// makes the signal stack count) and takes SIGBUS and SIGFPE, which the SDK's seh_initialize had taken from
// the early handlers. A fault the runtime handles never reaches the report.

#include "settings/larecomp_settings.h"
#include <rex/platform/exception_handler.h>
#include <rex/ppc/seh.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>

#include "crash_report_linux.h"
#include "mc_engine/menus/debug_menu.h"
#include "spdlog_console.h"

extern uint8_t* g_guest_mem;  // main.cpp; set once the runtime's memory exists

namespace {

namespace lx = larecomp::crash::lx;

void FlushLogs() { rex::log::Flush(); }

// A signal handler must never take the log sink's lock (the crashing thread may hold it), so the
// flush runs on the reporter's helper thread, which the handler waits for at most 300 ms.
void FlushLogsOnHelperThread() {
    FlushLogs();
}

// The SDK's seh_initialize handlers for SIGBUS and SIGFPE belong to the code that asked for SEH
// protection (nothing in the game does today): leave a fault inside such a region to it.
bool SehRegionActive(int) {
    return rex::platform::GetSEHThreadState().top != nullptr;  // an open REX_SEH_TRY scope on this thread (POSIX)
}

// Registered after the runtime's own callbacks (see the top of the section): reached only when
// every one of them declined this fault.
bool OnUnconsumedFault(rex::platform::Exception* ex, void*) {
    lx::Fault f;
    switch (ex->GetCode()) {
        case rex::platform::Exception::Code::kAccessViolation:
            f.signo = SIGSEGV;
            f.has_addr = true;
            f.addr = ex->GetFaultAddress();
            switch (ex->GetAccessViolationOperation()) {
                case rex::platform::Exception::AccessViolationOperation::kRead:
                    f.op = 1;
                    break;
                case rex::platform::Exception::AccessViolationOperation::kWrite:
                    f.op = 2;
                    break;
                default:
                    break;
            }
            break;
        case rex::platform::Exception::Code::kIllegalInstruction:
            f.signo = SIGILL;
            break;
        default:
            return false;
    }
#if REX_ARCH_AMD64
    if (const rex::platform::HostThreadContext* c = ex->GetThreadContext()) {
        f.has_pc = true;
        f.pc = c->rip;
        f.has_regs = true;
        for (int i = 0; i < 16; ++i) f.gpr[i] = c->int_registers[i];
        f.rflags = c->eflags;
    }
#endif
    lx::ReportUnconsumed(f);
    return false;  // nobody took it: the instruction runs again and the default action ends the process
}

// Stack trace for the deaths that carry no signal of their own: std::terminate.
void OnTerminate() {
    char detail[512] = {};
    // An uncaught C++ exception is the usual reason terminate runs; recover its message by
    // rethrowing inside the handler, which is legal here.
    if (std::current_exception()) {
        try {
            std::rethrow_exception(std::current_exception());
        } catch (const std::exception& e) {
            std::snprintf(detail, sizeof(detail), "uncaught std::exception: %s", e.what());
        } catch (...) {
            std::snprintf(detail, sizeof(detail), "uncaught non-std exception");
        }
    }
    lx::ReportAbortLike("std::terminate", detail);
    // abort() raises SIGABRT; the report is written already, the handler (ours: the SDK's reporter leaves
    // SIGABRT to it, see the top of this section) only ends the process with the default action
    // (status 134, core dump).
    std::abort();
}

// ---- the crash test (mcla_test_crash) -------------------------------------------------------------

alignas(16) char g_test_altstack[128 * 1024];

[[gnu::noinline]] void TestWriteNull() {
    volatile int* p = reinterpret_cast<volatile int*>(0x10);
    *p = 1;
}

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winfinite-recursion"
#endif
[[gnu::noinline]] int TestRecurse(int depth) {
    volatile char pad[2048];
    pad[0] = static_cast<char>(depth);
    return TestRecurse(depth + 1) + pad[0];
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

[[gnu::noinline]] void TestDivide() {
    volatile int zero = 0;
    volatile int r = 7 / zero;
    (void)r;
}

void RunCrashTest(const std::string& mode) {
    if (mode == "segv") {
        TestWriteNull();
    } else if (mode == "guest") {
        if (!g_guest_mem) {
            LARECOMP_CRASH_ERROR("[crash-test] no guest memory yet");
            return;
        }
        volatile uint8_t* p = g_guest_mem + 0x0C;
        const uint8_t v = *p;
        LARECOMP_CRASH_ERROR("[crash-test] guest address 0xC was readable (value {}): protect_zero is off?",
                             static_cast<unsigned>(v));
    } else if (mode == "stack") {
        lx::EnableAltStack(g_test_altstack, sizeof(g_test_altstack));
        TestRecurse(0);
    } else if (mode == "abort") {
        std::abort();
    } else if (mode == "terminate") {
        throw std::runtime_error("mcla_test_crash=terminate");
    } else if (mode == "illegal") {
        __builtin_trap();
    } else if (mode == "fpe") {
        TestDivide();
    } else {
        LARECOMP_CRASH_ERROR("[crash-test] unknown mode '{}' (segv, guest, stack, abort, terminate, illegal, fpe)",
                             mode);
    }
}

void ArmCrashTest() {
    std::string spec = larecomp::settings::mcla_test_crash.Get();
    if (spec.empty()) return;
    // The same gate as everything hidden: the answer was fixed at start, nothing unlocks a running game.
    if (!larecomp::DebugMenuUnlocked()) {
        LARECOMP_CRASH_WARN("[crash-test] mcla_test_crash='{}' ignored: the debug menu is locked (--debug_menu)",
                            spec);
        return;
    }
    std::string mode = spec;
    int seconds = 5;
    if (const auto colon = spec.find(':'); colon != std::string::npos) {
        mode = spec.substr(0, colon);
        seconds = std::atoi(spec.c_str() + colon + 1);
        if (seconds < 0) seconds = 0;
    }
    LARECOMP_CRASH_WARN("[crash-test] mcla_test_crash: '{}' in {} s on a worker thread; the game will die", mode,
                        seconds);
    std::thread([mode, seconds]() {
        std::this_thread::sleep_for(std::chrono::seconds(seconds));
        RunCrashTest(mode);
    }).detach();
}

}  // namespace

void InstallCrashLogger() {
    static bool installed = false;
    if (installed) return;
    installed = true;

    // Where the log sink appends, as an absolute path: the report opens the file again by name. The SDK opens its file in
    // App::Init, after this runs, so only an absolute log.file_name (LARECOMP_LOG_FILE) names it for certain here;
    // otherwise the early reports go to stderr and NoteCrashLogFile() (OnInit) sets the path.
    std::string log_path;
    if (const std::filesystem::path named(rex::GetLogger().file_name.Get()); named.is_absolute()) {
        log_path = named.string();
    }
    lx::InstallEarly(log_path.c_str(), lx::LocalUtcOffsetSeconds(), &FlushLogsOnHelperThread, larecomp::kBuildId);
    lx::S().skip_signal = &SehRegionActive;

    // The paths that kill the process without a signal of their own reaching the handlers above.
    std::set_terminate(&OnTerminate);

    // Separates "the process crashed" from "the process exited on purpose": std::_Exit (used by
    // the shutdown paths) skips this, a normal exit does not, and a crash reaches neither.
    // The fast exit (exit_fast.h: the process ends right after the orderly shutdown, without the C runtime's exit) calls the same note itself.
    larecomp::exitfast::SetNote(&NoteProcessExiting);
    std::atexit([]() { NoteProcessExiting(); });
}

void NoteProcessExiting() {
    static std::atomic<bool> noted{false};
    if (noted.exchange(true)) return;  // once, whichever of the two ways of ending the process gets here
    LARECOMP_CRASH_INFO("Process exiting normally (exit/return from main)");
    FlushLogs();
}

// OnInit: the SDK has opened this run's log file by now, so LarecompLogFile() names it (the reports append to it by name). Kept apart
// from InstallCrashLoggerAfterRuntime() so that a crash while TitleRuntime::Load runs still reaches the file.
void NoteCrashLogFile() {
    const std::filesystem::path log_file = LarecompLogFile();
    if (!log_file.empty()) {
        std::snprintf(lx::S().log_path, sizeof(lx::S().log_path), "%s", log_file.string().c_str());
    }
}

void InstallCrashLoggerAfterRuntime() {
    static bool installed = false;
    if (installed) return;

    // The runtime's own callback (GuestAddressSpace::Initialize, which TitleRuntime::Load calls) has to be on
    // the ExceptionHandler list already: the list is called in the order installed and this callback ends the
    // process for every fault it is given. g_guest_mem is set by OnTitleLaunch once that memory exists.
    if (!g_guest_mem) {
        LARECOMP_CRASH_ERROR("[crash] the Linux crash logger's second half was asked for before the guest memory exists: "
                             "not installed (its callback would end the game at the first guest write watch)");
        return;
    }
    installed = true;

    // After the runtime's own callback: called in the order installed.
    rex::platform::ExceptionHandler::Install(&OnUnconsumedFault, nullptr);
    lx::InstallLate();
    NoteCrashLogFile();  // in case OnInit's call found no file yet
    LARECOMP_CRASH_INFO("Linux crash logger active (log {})", LarecompLogFile().string());

    ArmCrashTest();
}

#elif defined(__APPLE__)

#include "crash_report_macos.h"
#include "mc_engine/menus/debug_menu.h"
#include "os/executable_path_macos.h"
#include "settings/larecomp_settings.h"
#include "spdlog_console.h"

#include <rex/platform/exception_handler.h>
#include <chrono>
#include <ctime>
#include <cstdlib>
#include <thread>

namespace mac = larecomp::crash::mac;

namespace {
void FlushMacLogs() { rex::log::Flush(); }

void ArmCrashTest() {
    const std::string spec = larecomp::settings::mcla_test_crash.Get();
    if (spec.empty()) return;
    if (!larecomp::DebugMenuUnlocked()) {
        LARECOMP_CRASH_WARN("[crash-test] ignored: the debug menu is locked (--debug_menu)");
        return;
    }
    const auto colon = spec.find(':');
    const std::string mode = spec.substr(0, colon);
    if (mode != "segv") {
        LARECOMP_CRASH_ERROR("[crash-test] macOS supports segv only");
        return;
    }
    int seconds = colon == std::string::npos ? 5 : std::atoi(spec.c_str() + colon + 1);
    if (seconds < 0) seconds = 0;
    LARECOMP_CRASH_WARN("[crash-test] mcla_test_crash: '{}' in {} s on a worker thread; the game will die", mode, seconds);
    std::thread([seconds]() {
        std::this_thread::sleep_for(std::chrono::seconds(seconds));
        *reinterpret_cast<volatile int*>(0x10) = 1;
    }).detach();
}
}  // namespace

void InstallCrashLogger() {
    static bool installed = false;
    if (installed) return;
    installed = true;
    const time_t now = time(nullptr);
    tm local{};
    localtime_r(&now, &local);
    const std::string executable = larecomp::os::MacExecutablePath();
    if (!mac::Install(larecomp::kBuildId, executable.c_str(), static_cast<int>(local.tm_gmtoff),
                      CrashDialogSuppressed(), &rex::platform::ReportFatalSignal, &FlushMacLogs)) {
        LARECOMP_CRASH_ERROR("Could not install every macOS crash signal handler");
    }
    const std::filesystem::path named(rex::GetLogger().file_name.Get());
    if (named.is_absolute()) mac::SetLogFile(named.string().c_str());
    larecomp::exitfast::SetNote(&NoteProcessExiting);
    std::atexit([]() { NoteProcessExiting(); });
}

void NoteCrashLogFile() {
    const auto path = LarecompLogFile();
    if (!path.empty() && !mac::SetLogFile(path.string().c_str())) {
        LARECOMP_CRASH_WARN("Could not open the macOS crash log {}", path.string());
    }
}

void InstallCrashLoggerAfterRuntime() {
    NoteCrashLogFile();
    LARECOMP_CRASH_INFO("macOS crash logger active (log {})", LarecompLogFile().string());
    ArmCrashTest();
}

void NoteProcessExiting() {
    static std::atomic<bool> noted{false};
    if (noted.exchange(true)) return;
    LARECOMP_CRASH_INFO("Process exiting normally (exit/return from main)");
    rex::log::Flush();
}

#else  // another POSIX system: no crash logger

void InstallCrashLogger() {}
void NoteCrashLogFile() {}
void InstallCrashLoggerAfterRuntime() {}
void NoteProcessExiting() {}

#endif  // __linux__ / __APPLE__

#endif

void ConfigureWindowlessCrashPolicy(bool windowless) {
    g_windowless = windowless;
#if defined(_WIN32)
    if (windowless) {
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        SetUnhandledExceptionFilter(&EarlyWindowlessCrashHandler);
    }
#endif
}

#endif // REXGLUE_HAS_XEO3_TARGET
