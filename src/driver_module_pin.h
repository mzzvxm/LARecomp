#pragma once
//
// Keeps a graphics driver's helper DLL mapped once the process has loaded it.
//
// The AMD display driver loads amdihk64.dll when a Direct3D 12 device is made on an AMD adapter and unloads it when the
// last device on that adapter goes. The helper starts work on a timer that can outlive its unload: a thread it makes
// can begin after its code has been unmapped, and the thread then starts at an address no module covers (an execute
// fault with BaseThreadInitThunk as the only caller). The game makes and releases devices on every adapter it probes,
// so that unload happens on any PC that has an AMD adapter, whichever GPU draws. With the DLL pinned the code is always
// there, which is how the game runs on a PC where the AMD adapter is the one that draws.
//
// Cost: the image (a quarter of a megabyte) stays mapped after the AMD adapter has been probed. Nothing on a PC without it.
//
// How: the loader tells the process of every module it loads. The callback runs inside the loader lock, the same lock a
// DllMain runs in, where GetModuleHandleEx with the pin flag is the documented way to keep a module. It logs nothing and
// allocates nothing; Describe() reads what it noted, from an ordinary thread. The pure part (which names, the text) is
// checked by driver_module_pin_test.cpp.
//
// The hidden setting mcla_pin_driver_helper turns the pin off (SetEnabled), to compare or to rule it out. The notification
// still counts how often the helper was loaded and unloaded, so the log shows the difference either way.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace larecomp::driver_pin {

// The base names of the DLLs to keep, lower case. Add a name here only for a driver helper that a probe loads and unloads.
inline constexpr const wchar_t* kPinnedModules[] = {L"amdihk64.dll"};
inline constexpr size_t kPinnedCount = sizeof(kPinnedModules) / sizeof(kPinnedModules[0]);

// Which of them the loader's base name (UTF-16, `length` characters, not ended) is, or -1; the case is ignored.
inline int PinnedIndex(const wchar_t* name, size_t length) {
    for (size_t k = 0; k < kPinnedCount; ++k) {
        const wchar_t* pinned = kPinnedModules[k];
        size_t i = 0;
        for (; i < length && pinned[i]; ++i) {
            wchar_t c = name[i];
            if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
            if (c != pinned[i]) break;
        }
        if (i == length && !pinned[i]) return static_cast<int>(k);
    }
    return -1;
}

inline bool ShouldPin(const wchar_t* name, size_t length) { return PinnedIndex(name, length) >= 0; }

// The switch (mcla_pin_driver_helper): on until the app says otherwise. The loader's notification reads it.
namespace detail {
inline std::atomic<bool> g_enabled{true};
}  // namespace detail
inline void SetEnabled(bool on) { detail::g_enabled.store(on, std::memory_order_relaxed); }
inline bool Enabled() { return detail::g_enabled.load(std::memory_order_relaxed); }

// What a setting's text says about the switch: off for false, 0, off or no (any case); on for any other text and when
// nothing was given.
inline bool WantedByText(std::string_view text, bool given) {
    if (!given) return true;
    std::string lower;
    for (const char c : text) lower += (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    return !(lower == "false" || lower == "0" || lower == "off" || lower == "no");
}

// What the callback noted about one name, in words an atomic holds.
struct PinNote {
    std::atomic<uint64_t> base{0};     // where it was mapped when the loader last announced it
    std::atomic<uint64_t> size{0};
    std::atomic<uint32_t> loads{0};    // times the loader announced it as loaded
    std::atomic<uint32_t> unloads{0};  // times it announced it as unloaded
    std::atomic<uint32_t> pins{0};     // loads at which the pin was taken
};

// One line for the log, empty when the module was never loaded. `mapped_now` says whether it is still mapped at its base.
inline std::string DescribeNote(const char* name, uint64_t base, uint64_t size, uint32_t loads, uint32_t unloads,
                                uint32_t pins, bool mapped_now) {
    if (loads == 0) return {};
    char text[320];
    std::snprintf(text, sizeof(text),
                  "driver helper %s: loaded by the graphics driver %u time(s), unloaded %u; %s (base 0x%016llX, size 0x%llX); %s",
                  name, loads, unloads, pins ? "pinned" : "not pinned", static_cast<unsigned long long>(base),
                  static_cast<unsigned long long>(size),
                  mapped_now ? "still mapped" : (pins ? "NOT mapped any more" : "not mapped now"));
    return text;
}

}  // namespace larecomp::driver_pin

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace larecomp::driver_pin {

namespace detail {

struct UnicodeString {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};
struct NotificationData {  // LDR_DLL_NOTIFICATION_DATA, the loaded form
    ULONG Flags;
    const UnicodeString* FullDllName;
    const UnicodeString* BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
};

inline PinNote g_notes[kPinnedCount];

inline void NTAPI OnDllNotification(ULONG reason, const NotificationData* data, PVOID) {
    if ((reason != 1 && reason != 2) || !data || !data->BaseDllName || !data->BaseDllName->Buffer || !data->DllBase) return;
    const int index = PinnedIndex(data->BaseDllName->Buffer, data->BaseDllName->Length / sizeof(wchar_t));
    if (index < 0) return;
    PinNote& note = g_notes[index];
    if (reason == 2 /* unloaded */) {
        note.unloads.fetch_add(1, std::memory_order_release);
        return;
    }
    note.base.store(reinterpret_cast<uint64_t>(data->DllBase), std::memory_order_relaxed);
    note.size.store(data->SizeOfImage, std::memory_order_relaxed);
    note.loads.fetch_add(1, std::memory_order_release);
    if (!g_enabled.load(std::memory_order_relaxed)) return;
    HMODULE pinned = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           static_cast<LPCWSTR>(data->DllBase), &pinned)) {
        note.pins.fetch_add(1, std::memory_order_release);
    }
}

}  // namespace detail

// Once, early (the app constructor, with the crash logger). Nothing to undo: it holds for the life of the process.
inline void Install() {
    using Register = LONG(NTAPI*)(ULONG, void(NTAPI*)(ULONG, const detail::NotificationData*, PVOID), PVOID, PVOID*);
    static bool installed = false;
    if (installed) return;
    installed = true;
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto reg = ntdll ? reinterpret_cast<Register>(GetProcAddress(ntdll, "LdrRegisterDllNotification")) : nullptr;
    PVOID cookie = nullptr;
    if (reg) reg(0, &detail::OnDllNotification, nullptr, &cookie);
}

// The log line about the helpers, for an ordinary thread (never the loader's callback): that the switch is off, if it is,
// and for each helper the driver loaded, how often it was loaded and unloaded so far and whether it is mapped now.
inline std::string Describe() {
    std::string out;
    if (!Enabled()) out = "driver helper pin is off (mcla_pin_driver_helper)";
    for (size_t k = 0; k < kPinnedCount; ++k) {
        const PinNote& note = detail::g_notes[k];
        const uint32_t loads = note.loads.load(std::memory_order_acquire);
        const uint32_t unloads = note.unloads.load(std::memory_order_acquire);
        const uint32_t pins = note.pins.load(std::memory_order_acquire);
        char name[64];
        std::snprintf(name, sizeof(name), "%ls", kPinnedModules[k]);
        const uint64_t base = note.base.load(std::memory_order_relaxed);
        MEMORY_BASIC_INFORMATION info{};
        const bool mapped = loads != 0 && GetModuleHandleW(kPinnedModules[k]) != nullptr &&
                            VirtualQuery(reinterpret_cast<LPCVOID>(base), &info, sizeof(info)) == sizeof(info) &&
                            info.State == MEM_COMMIT && info.Type == MEM_IMAGE;
        const std::string line =
            DescribeNote(name, base, note.size.load(std::memory_order_relaxed), loads, unloads, pins, mapped);
        if (!line.empty()) out += (out.empty() ? "" : "; ") + line;
    }
    return out;
}

}  // namespace larecomp::driver_pin
#else
namespace larecomp::driver_pin {
inline void Install() {}
inline std::string Describe() { return Enabled() ? std::string() : std::string("driver helper pin is off (mcla_pin_driver_helper)"); }
}  // namespace larecomp::driver_pin
#endif
