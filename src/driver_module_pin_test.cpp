// A check that needs no game and no driver: which modules the loader's notification pins (driver_module_pin.h).
// Build: cmake --build <build dir> --target larecomp_driver_module_pin_test, then run it; exit 0 = passed.
//
// On Windows the pin itself is tried on any PC: a copy of a small system DLL is made under the pinned name (amdihk64.dll) in a
// temporary folder and another under a name that is not pinned, and a child process of this program loads and frees them. The
// pinned name must stay mapped, the other must go, and with the switch off the pinned name must go too. The child is a process of
// its own so that the folder can be deleted afterwards (a mapped image cannot be). Given the path of a real amdihk64.dll as the
// argument, the program also does the same with that file, as an extra.

#include <cstdio>
#include <cstring>
#include <string>
#if defined(_WIN32)
#include <cwchar>
#endif

#include "driver_module_pin.h"

#if defined(_WIN32)
#include <windows.h>
#endif

using larecomp::driver_pin::DescribeNote;
using larecomp::driver_pin::PinnedIndex;
using larecomp::driver_pin::ShouldPin;
using larecomp::driver_pin::WantedByText;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

void TestNamesAndText() {
    CHECK(ShouldPin(L"amdihk64.dll", 12));
    CHECK(ShouldPin(L"AMDIHK64.DLL", 12));
    CHECK(ShouldPin(L"AmdIhk64.dll", 12));
    CHECK(ShouldPin(L"amdihk64.dllXX", 12));      // counted, not ended
    CHECK(!ShouldPin(L"amdihk64.dll", 11));       // a prefix
    CHECK(!ShouldPin(L"amdihk64.dl", 11));
    CHECK(!ShouldPin(L"amdihk64.dllx", 13));      // longer
    CHECK(!ShouldPin(L"amdihk32.dll", 12));       // the 32-bit one is another process
    CHECK(!ShouldPin(L"amdxc64.dll", 11));        // the driver itself unloads as before
    CHECK(!ShouldPin(L"", 0));
    CHECK(!ShouldPin(L"x", 0));
    CHECK(PinnedIndex(L"amdihk64.dll", 12) == 0);
    CHECK(PinnedIndex(L"nvwgf2umx.dll", 13) == -1);
    // The log line: nothing when the helper was never loaded, else the counts and whether the module is still there.
    CHECK(DescribeNote("amdihk64.dll", 0, 0, 0, 0, 0, true).empty());
    const std::string line = DescribeNote("amdihk64.dll", 0x7FFE6FDE0000ull, 0x3C000, 1, 0, 1, true);
    CHECK(line == "driver helper amdihk64.dll: loaded by the graphics driver 1 time(s), unloaded 0; pinned "
                  "(base 0x00007FFE6FDE0000, size 0x3C000); still mapped");
    CHECK(DescribeNote("amdihk64.dll", 1, 2, 3, 0, 3, false).find("NOT mapped any more") != std::string::npos);
    const std::string unpinned = DescribeNote("amdihk64.dll", 1, 2, 3, 3, 0, false);
    CHECK(unpinned.find("loaded by the graphics driver 3 time(s), unloaded 3; not pinned") != std::string::npos);
    CHECK(unpinned.find("not mapped now") != std::string::npos && unpinned.find("NOT") == std::string::npos);
    // The switch's text: off only for the usual spellings of no, on when absent.
    CHECK(WantedByText("", false));
    CHECK(WantedByText("true", true));
    CHECK(WantedByText("1", true));
    CHECK(WantedByText("anything else", true));
    CHECK(!WantedByText("false", true));
    CHECK(!WantedByText("False", true));
    CHECK(!WantedByText("0", true));
    CHECK(!WantedByText("OFF", true));
    CHECK(!WantedByText("no", true));
    CHECK(larecomp::driver_pin::Enabled());  // on until told otherwise
    larecomp::driver_pin::SetEnabled(false);
    CHECK(!larecomp::driver_pin::Enabled());
    CHECK(larecomp::driver_pin::Describe().find("pin is off") != std::string::npos);
    larecomp::driver_pin::SetEnabled(true);
    CHECK(larecomp::driver_pin::Describe().find("pin is off") == std::string::npos);
}

#if defined(_WIN32)

std::wstring SystemFile(const wchar_t* name) {
    wchar_t dir[MAX_PATH];
    const UINT length = GetSystemDirectoryW(dir, MAX_PATH);
    return std::wstring(dir, length) + L"\\" + name;
}

bool Mapped(const wchar_t* name) { return GetModuleHandleW(name) != nullptr; }

// In the child: the notification is installed once, the pinned name is loaded and freed with the switch off (it must go), then
// with it on (it must stay), and a name that is not pinned goes in both cases.
int ChildChecks(const std::wstring& folder) {
    larecomp::driver_pin::Install();
    larecomp::driver_pin::Install();  // twice is the same as once
    const std::wstring pinned_file = folder + L"\\amdihk64.dll";
    const std::wstring other_file = folder + L"\\notpinned.dll";

    larecomp::driver_pin::SetEnabled(false);
    HMODULE off = LoadLibraryW(pinned_file.c_str());
    CHECK(off != nullptr);
    if (off) {
        FreeLibrary(off);
        CHECK(!Mapped(L"amdihk64.dll"));  // the switch is off: the helper leaves as the driver wants
        const std::string line = larecomp::driver_pin::Describe();
        CHECK(line.find("pin is off") != std::string::npos);
        CHECK(line.find("loaded by the graphics driver 1 time(s), unloaded 1; not pinned") != std::string::npos);
    }

    larecomp::driver_pin::SetEnabled(true);
    HMODULE on = LoadLibraryW(pinned_file.c_str());
    CHECK(on != nullptr);
    if (on) {
        FreeLibrary(on);
        CHECK(Mapped(L"amdihk64.dll"));  // pinned: it stays
        const std::string line = larecomp::driver_pin::Describe();
        std::printf("%s\n", line.c_str());
        CHECK(line.find("loaded by the graphics driver 2 time(s), unloaded 1; pinned") != std::string::npos);
        CHECK(line.find("still mapped") != std::string::npos && line.find("pin is off") == std::string::npos);
        // Loading it again takes the mapping that is there: no second notification, nothing unloads.
        HMODULE again = LoadLibraryW(pinned_file.c_str());
        CHECK(again != nullptr && again == on);
        if (again) FreeLibrary(again);
        CHECK(Mapped(L"amdihk64.dll"));
    }

    HMODULE other = LoadLibraryW(other_file.c_str());
    CHECK(other != nullptr);
    if (other) {
        FreeLibrary(other);
        CHECK(!Mapped(L"notpinned.dll"));
    }
    std::printf("child: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

// In the parent: the folder, the two copies, the child, the clean-up. Returns the child's exit code, or -1 when it could not run.
int RunChild(const wchar_t* self) {
    wchar_t temp[MAX_PATH];
    const DWORD temp_length = GetTempPathW(MAX_PATH, temp);
    wchar_t folder[MAX_PATH * 2];
    std::swprintf(folder, sizeof(folder) / sizeof(folder[0]), L"%.*ls" L"larecomp_pin_test_%lu_%llu", static_cast<int>(temp_length), temp,
                  static_cast<unsigned long>(GetCurrentProcessId()), static_cast<unsigned long long>(GetTickCount64()));
    CHECK(CreateDirectoryW(folder, nullptr) != 0);
    const std::wstring pinned_file = std::wstring(folder) + L"\\amdihk64.dll";
    const std::wstring other_file = std::wstring(folder) + L"\\notpinned.dll";
    const bool copied = CopyFileW(SystemFile(L"msimg32.dll").c_str(), pinned_file.c_str(), FALSE) &&
                        CopyFileW(SystemFile(L"tzres.dll").c_str(), other_file.c_str(), FALSE);
    CHECK(copied);
    int code = -1;
    if (copied) {
        std::wstring command = L"\"" + std::wstring(self) + L"\" --child \"" + folder + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
            WaitForSingleObject(process.hProcess, 60000);
            DWORD exit_code = 1;
            GetExitCodeProcess(process.hProcess, &exit_code);
            code = static_cast<int>(exit_code);
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
    }
    DeleteFileW(pinned_file.c_str());
    DeleteFileW(other_file.c_str());
    RemoveDirectoryW(folder);
    return code;
}

// The extra: a real driver helper, if one was named on the command line, loaded and freed in this process.
void RealHelperCheck(const char* path) {
    larecomp::driver_pin::Install();
    const HMODULE helper = LoadLibraryA(path);
    CHECK(helper != nullptr);
    if (!helper) return;
    FreeLibrary(helper);
    const bool still = GetModuleHandleA("amdihk64.dll") != nullptr;
    std::printf("amdihk64.dll after FreeLibrary: %s\n", still ? "still mapped (pinned)" : "unmapped");
    CHECK(still);
    const std::string described = larecomp::driver_pin::Describe();
    std::printf("%s\n", described.c_str());
    CHECK(described.find("pinned") != std::string::npos && described.find("still mapped") != std::string::npos);
}

#endif

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    if (argc > 2 && std::strcmp(argv[1], "--child") == 0) {
        // The folder is the quoted rest of the command line RunChild made (the narrow argv would lose a non-ASCII user name).
        const std::wstring command = GetCommandLineW();
        const size_t at = command.find(L"--child \"");
        if (at == std::wstring::npos || command.size() < at + 11) return 2;
        return ChildChecks(command.substr(at + 9, command.size() - (at + 9) - 1));
    }
#endif
    TestNamesAndText();
#if defined(_WIN32)
    wchar_t self[MAX_PATH * 2];
    const DWORD self_length = GetModuleFileNameW(nullptr, self, static_cast<DWORD>(sizeof(self) / sizeof(self[0])));
    CHECK(self_length > 0 && self_length < sizeof(self) / sizeof(self[0]));
    const int child = RunChild(self);
    std::printf("pin check in a child process: exit %d\n", child);
    CHECK(child == 0);
    if (argc > 1) RealHelperCheck(argv[1]);
#else
    (void)argc;
    (void)argv;
#endif
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
