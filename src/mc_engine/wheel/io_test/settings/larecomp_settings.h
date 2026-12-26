#pragma once
// Stands in for src/settings/larecomp_settings.h in wheel_io_test: the settings the wheel code reads, with their
// defaults, and the three functions it calls by name.
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

namespace wheel_io_test {
template <class T>
struct Setting {
    T value;
    mutable std::mutex mutex;
    T Get() const {
        std::lock_guard<std::mutex> l(mutex);
        return value;
    }
    void Set(const T& v) {
        std::lock_guard<std::mutex> l(mutex);
        value = v;
    }
};
}  // namespace wheel_io_test

namespace larecomp::settings {
#define WHEEL_IO_SETTING(type, name, ...) inline ::wheel_io_test::Setting<type> name{__VA_ARGS__};
WHEEL_IO_SETTING(bool, wheel_auto_setup, false)
WHEEL_IO_SETTING(double, wheel_cancel_game_deadzone, 0.0)
WHEEL_IO_SETTING(std::string, wheel_device, "auto")
WHEEL_IO_SETTING(int32_t, wheel_device_range, 900)
WHEEL_IO_SETTING(std::string, wheel_fake, "off")
WHEEL_IO_SETTING(bool, wheel_ffb, true)
WHEEL_IO_SETTING(bool, wheel_ffb_autocenter, false)
WHEEL_IO_SETTING(int32_t, wheel_ffb_boost, 100)
WHEEL_IO_SETTING(int32_t, wheel_ffb_centering, 40)
WHEEL_IO_SETTING(bool, wheel_ffb_panic, false)
WHEEL_IO_SETTING(bool, wheel_ffb_rearm, false)
WHEEL_IO_SETTING(bool, wheel_ffb_selftest, false)
WHEEL_IO_SETTING(std::string, wheel_ffb_sign, "auto")
WHEEL_IO_SETTING(std::string, wheel_ffb_spring, "auto")
WHEEL_IO_SETTING(bool, wheel_ffb_trace, false)
WHEEL_IO_SETTING(int32_t, wheel_ffb_watchdog_ms, 250)
WHEEL_IO_SETTING(int32_t, wheel_ffb_strength, 70)
WHEEL_IO_SETTING(int32_t, wheel_game_range, 900)
WHEEL_IO_SETTING(bool, wheel_learn, false)
WHEEL_IO_SETTING(std::string, wheel_mode, "auto")
WHEEL_IO_SETTING(bool, wheel_pedal_autorange, true)
WHEEL_IO_SETTING(bool, wheel_set_center, false)
WHEEL_IO_SETTING(std::string, wheel_setup_page, "")
WHEEL_IO_SETTING(double, wheel_steer_deadzone, 0.0)
WHEEL_IO_SETTING(double, wheel_steer_gamma, 1.0)
WHEEL_IO_SETTING(bool, wheel_trace, false)
WHEEL_IO_SETTING(std::string, wheel_virtual, "off")
#undef WHEEL_IO_SETTING
}  // namespace larecomp::settings

namespace larecomp::cvar {
std::string GetFlagByName(std::string_view name);
bool SetFlagByName(std::string_view name, std::string_view value);
void RegisterChangeCallback(std::string_view name, std::function<void(std::string_view, std::string_view)> callback);
}  // namespace larecomp::cvar
