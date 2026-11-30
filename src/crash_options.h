#pragma once
//
// A player can read the SDK's modal crash message. Windowless actions and processes started with
// LARECOMP_NO_CRASH_DIALOG=1 skip it so unattended runs can finish.
//
// The environment switch and action rules apply before the settings load, including during startup.

#include <cstdlib>
#include <string_view>

namespace larecomp::crash {

// The variable's name.
inline constexpr const char* kNoDialogEnv = "LARECOMP_NO_CRASH_DIALOG";

// The exit status of a process that ended itself after a crash with the box switched off (an access violation or another
// exception the unhandled-exception filter sees). 0xC4A50001 reads "CRASh 1" and is no Windows exception code, so a harness
// tells it from a crash that went on to Windows Error Reporting (the exception code itself, 0xC0000005 ...) and from the 3 that abort(),
// std::terminate and a failed CRT check end with (those paths write the report and end the process without a box either way).
inline constexpr unsigned kNoDialogExitCode = 0xC4A50001u;

template <typename HasOption>
constexpr bool HasWindowlessAction(HasOption has_option) {
    constexpr std::string_view actions[] = {
        "describe", "dump_settings_ui", "probe_machine", "build_shader_packs",
        "precache_pipelines", "build_city_pack", "build_city_hit", "check_city_hit",
    };
    for (const auto action : actions) {
        if (has_option(action)) return true;
    }
    return false;
}

inline bool EqualsNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

// The variable's value says yes: "1", "true", "yes" or "on" in any case. Unset, empty, "0", "false" and anything else say no (a
// stray value must never silence the box of a player's game).
inline bool NoDialogRequested(const char* value) {
    if (!value) return false;
    const std::string_view v(value);
    return v == "1" || EqualsNoCase(v, "true") || EqualsNoCase(v, "yes") || EqualsNoCase(v, "on");
}

inline bool NoDialogFromEnvironment() {
    return NoDialogRequested(std::getenv(kNoDialogEnv));
}

}  // namespace larecomp::crash
