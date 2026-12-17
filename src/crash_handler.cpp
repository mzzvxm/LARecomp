#ifndef REXGLUE_HAS_XEO3_TARGET
// larecomp - ReXGlue Recompiled Project
//
// This file is yours to edit. 'rexglue migrate' will NOT overwrite it.

#include "crash_handler.h"
#include "crash_module_ring.h"
#include "crash_options.h"
#include "exit_fast.h"
#include "larecomp_log.h"
#include "larecomp_version.h"
#include "process_exit.h"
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
#include <tlhelp32.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "mc_engine/menus/debug_menu.h"
#include "settings/larecomp_settings.h"

#pragma comment(lib, "dbghelp.lib")

namespace {

std::mutex g_sym_mtx;  // dbghelp is single-threaded; serialize handler entry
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

// Resolve one host address to "module+off  symbol+off (file:line)" and log it.
// Recompiled guest functions appear in the PDB as rex_sub_82XXXXXX, so a symbol
// like that is a direct pointer to a GUEST address to open in the IDB.
void LogAddr(const char* label, DWORD64 a) {
    HANDLE proc = GetCurrentProcess();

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

    char symbuf[sizeof(SYMBOL_INFO) + 512] = {};
    auto* si = reinterpret_cast<SYMBOL_INFO*>(symbuf);
    si->SizeOfStruct = sizeof(SYMBOL_INFO);
    si->MaxNameLen = 512;
    DWORD64 sdisp = 0;
    const char* sym = nullptr;
    if (SymFromAddr(proc, a, &sdisp, si)) sym = si->Name;

    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof(line);
    DWORD ldisp = 0;
    bool haveline = SymGetLineFromAddr64(proc, a, &ldisp, &line) != FALSE;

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
    std::lock_guard<std::mutex> lock(g_sym_mtx);

    const auto* er = ep->ExceptionRecord;
    LARECOMP_CRASH_ERROR("!!! CRASH DETECTED !!!");
    LARECOMP_CRASH_ERROR("Build: {}", larecomp::kBuildId);
    LogTitleMemory();
    LARECOMP_CRASH_ERROR("Codigo: 0x{:08X} no endereco 0x{:016X}",
                         static_cast<unsigned>(er->ExceptionCode),
                         reinterpret_cast<std::uintptr_t>(er->ExceptionAddress));

    // Access violations carry the operation (read/write/exec) and target address.
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        const char* op = er->ExceptionInformation[0] == 0   ? "LEITURA"
                         : er->ExceptionInformation[0] == 1 ? "ESCRITA"
                         : er->ExceptionInformation[0] == 8 ? "EXEC(DEP)"
                                                            : "?";
        LARECOMP_CRASH_ERROR("Access violation: {} em 0x{:016X}", op,
                             static_cast<std::uintptr_t>(er->ExceptionInformation[1]));
        LogLoaderContext(*er);
    }

    // Faulting instruction pointer, resolved.
    LARECOMP_CRASH_ERROR("Faulting instruction:");
    LogAddr("PC", reinterpret_cast<DWORD64>(er->ExceptionAddress));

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
    for (int frame = 0; frame < 48; ++frame) {
        if (!StackWalk64(machine, proc, thr, &sf, &ctx, nullptr, SymFunctionTableAccess64,
                         SymGetModuleBase64, nullptr)) {
            break;
        }
        if (sf.AddrPC.Offset == 0) break;
        char lbl[8];
        std::snprintf(lbl, sizeof(lbl), "#%02d", frame);
        LogAddr(lbl, sf.AddrPC.Offset);
    }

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

// Stack trace for deaths that carry no EXCEPTION_POINTERS: std::terminate,
// abort(), a CRT invalid parameter, a pure virtual call. SetUnhandledException
// Filter never sees these - the process is gone before any exception is raised,
// which is what "it crashed and left no log" looks like.
void LogCurrentStack(const char* reason, const char* detail = nullptr) {
    std::lock_guard<std::mutex> lock(g_sym_mtx);
    LARECOMP_CRASH_ERROR("!!! ABORT DETECTED !!! ({})", reason);
    LARECOMP_CRASH_ERROR("Build: {}", larecomp::kBuildId);
    LogTitleMemory();
    if (detail && *detail) {
        LARECOMP_CRASH_ERROR("Detalhe: {}", detail);
    }
    LARECOMP_CRASH_ERROR("Stack trace:");
    void* frames[48] = {};
    const USHORT captured = RtlCaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < captured; ++i) {
        char lbl[8];
        std::snprintf(lbl, sizeof(lbl), "#%02d", int(i));
        LogAddr(lbl, reinterpret_cast<DWORD64>(frames[i]));
    }
    FlushLogs();
}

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
    LogCurrentStack("std::terminate", detail.c_str());
    // Exit without running the default terminate handler, which would abort
    // into Windows Error Reporting and can hang on a machine with no debugger.
    // Not std::_Exit: that still ends in ExitProcess, whose DLL detach destroys a
    // live graphics driver (process_exit.h), a second failure behind this one.
    larecomp::EndProcessNow(3);
}

void OnAbortSignal(int) {
    LogCurrentStack("abort()");
    larecomp::EndProcessNow(3);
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

// The copy of one stopped thread's stack that StackWalk64 reads from (it has no user pointer for its callback).
struct StackCopy {
    DWORD64 base = 0;
    SIZE_T size = 0;
    unsigned char* bytes = nullptr;
};
StackCopy* g_stack_copy = nullptr;  // only used under g_sym_mtx

BOOL WINAPI ReadFromCopy(HANDLE process, DWORD64 address, PVOID buffer, DWORD size, LPDWORD read) {
    const StackCopy* c = g_stack_copy;
    if (c && address >= c->base && address + size <= c->base + c->size) {
        std::memcpy(buffer, c->bytes + (address - c->base), size);
        if (read) *read = size;
        return TRUE;
    }
    SIZE_T got = 0;
    const BOOL ok = ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), buffer, size, &got);
    if (read) *read = static_cast<DWORD>(got);
    return ok;
}

std::string ThreadNameOf(HANDLE thread) {
    using GetThreadDescriptionFn = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    static const auto fn = reinterpret_cast<GetThreadDescriptionFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription")));
    if (!fn) return {};
    PWSTR wide = nullptr;
    if (FAILED(fn(thread, &wide)) || !wide) return {};
    char narrow[96] = {};
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, narrow, sizeof(narrow) - 1, nullptr, nullptr);
    LocalFree(wide);
    return narrow;
}

long long MsOf(const FILETIME& t) {
    ULARGE_INTEGER u;
    u.LowPart = t.dwLowDateTime;
    u.HighPart = t.dwHighDateTime;
    return static_cast<long long>(u.QuadPart / 10000ull);
}

}  // namespace

void LogAllThreadStacks(const char* reason) {
    std::unique_lock<std::mutex> lock(g_sym_mtx, std::try_to_lock);
    if (!lock.owns_lock()) return;  // a crash report is being written: it has the stacks it needs

    LARECOMP_CRASH_ERROR("[threads] {} (build {})", reason, larecomp::kBuildId);

    // Every buffer is made before the first thread is stopped.
    constexpr SIZE_T kCopyBytes = 64 * 1024;
    constexpr int kMaxFrames = 24;
    std::vector<DWORD> ids;
    ids.reserve(256);
    const DWORD self = GetCurrentThreadId();
    const DWORD pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{};
        te.dwSize = sizeof(te);
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) ids.push_back(te.th32ThreadID);
        CloseHandle(snap);
    }
    std::vector<unsigned char> bytes(kCopyBytes);
    HANDLE proc = GetCurrentProcess();

    for (const DWORD id : ids) {
        HANDLE thr = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
        if (!thr) continue;
        const std::string name = ThreadNameOf(thr);
        FILETIME created{}, exited{}, kernel{}, user{};
        GetThreadTimes(thr, &created, &exited, &kernel, &user);

        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        StackCopy copy;
        bool have = false;
        if (SuspendThread(thr) != static_cast<DWORD>(-1)) {
            // Nothing between here and ResumeThread may allocate or log: the stopped thread can hold the heap or the log lock.
            if (GetThreadContext(thr, &ctx)) {
                SIZE_T got = 0;
#if defined(_M_X64) || defined(__x86_64__)
                const DWORD64 sp = ctx.Rsp;
#else
                const DWORD64 sp = ctx.Esp;
#endif
                for (SIZE_T want = kCopyBytes; want >= 4096 && got == 0; want /= 4)
                    ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(sp), bytes.data(), want, &got);
                copy.base = sp;
                copy.size = got;
                copy.bytes = bytes.data();
                have = true;
            }
            ResumeThread(thr);
        }

        LARECOMP_CRASH_ERROR("[threads] t{} {} user {} ms, kernel {} ms{}", id, name.empty() ? "(no name)" : name.c_str(),
                             MsOf(user), MsOf(kernel), have ? "" : "  (could not be read)");
        if (have) {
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
            g_stack_copy = &copy;
            for (int frame = 0; frame < kMaxFrames; ++frame) {
                if (!StackWalk64(machine, proc, thr, &sf, &ctx, ReadFromCopy, SymFunctionTableAccess64, SymGetModuleBase64,
                                 nullptr))
                    break;
                if (sf.AddrPC.Offset == 0) break;
                char lbl[8];
                std::snprintf(lbl, sizeof(lbl), "#%02d", frame);
                LogAddr(lbl, sf.AddrPC.Offset);
            }
            g_stack_copy = nullptr;
        }
        CloseHandle(thr);
    }
    FlushLogs();
}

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

void RunCrashTest(const std::string& mode) {
    if (mode == "segv") {
        TestWriteNull();
    } else if (mode == "unloaded") {
        TestStartThreadInUnloadedModule();
    } else {
        LARECOMP_CRASH_ERROR("[crash-test] unknown mode '{}' (segv, unloaded)", mode);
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

    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);

    SetUnhandledExceptionFilter(&CrashHandler);

    // The paths above kill the process without ever raising an exception, so
    // without these the log just stops mid-line with no reason recorded.
    std::set_terminate(&OnTerminate);
    // CHECK (rexglue 0.11): rex::Init then calls std::signal(SIGABRT, AbortSignal) (src/base/crash_win.cpp,
    // InstallPlatform), which replaces this handler and does not call it (it keeps ours only to put it back at
    // uninstall). So an abort() writes the SDK's "SIGABRT (abort, ...)" report and the CRT ends the process
    // (status 3), not LogCurrentStack's "ABORT DETECTED" block with symbols. The unhandled-exception filter
    // is not affected: the SDK's filter calls ours (its g_previous_filter). If the symbols are missed, set
    // OnAbortSignal again in OnInit; decide from a run with an abort() (no test mode on Windows).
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

// Once the title's memory exists (OnTitleLaunch): the hidden crash test is armed here, so it runs with the game up.
void InstallCrashLoggerAfterRuntime() {
    static bool armed = false;
    if (armed) return;
    armed = true;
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
// SIGABRT: see InstallCrashLogger.)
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

#if !defined(_WIN32)
void LogAllThreadStacks(const char*) {}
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
