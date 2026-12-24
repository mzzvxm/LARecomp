#include "../ui_events.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <utility>

static int checks = 0;
static int deliveries = 0;
static bool last_handled = false;
static bool last_capture_delivery = false;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

#include "../ui/shortcut_lookup_test.h"

static void observe(rex::InputEvent& e) { ++deliveries; last_handled = e.handled; last_capture_delivery = larecomp::uievents::IsCaptureDelivery(); }

int main() {
    shortcut_lookup_test::run();
    using Type = rex::InputEvent::Type;
    using namespace larecomp;
    CHECK(uievents::AddInputHandler(observe));
    rex::InputEvent e;
    e.type = Type::kKeyDown;
    e.key = rex::VirtualKey::kReturn;
    uievents::DispatchInput(e);
    CHECK(deliveries == 1 && !e.handled && !last_capture_delivery);
    keyboard_menu::capture_gate().begin();
    e.type = Type::kKeyUp;
    e.handled = false;
    uievents::DispatchInput(e);
    CHECK(deliveries == 1 && e.handled);
    e.type = Type::kKeyDown;
    e.key = rex::VirtualKey::kW;
    e.handled = false;
    uievents::DispatchInput(e);
    CHECK(deliveries == 1 && e.handled);
    CHECK(keyboard_menu::capture_gate().take() == int(rex::VirtualKey::kW));
    keyboard_menu::capture_gate().finish();
    e.type = Type::kKeyUp;
    e.handled = false;
    uievents::DispatchInput(e);
    CHECK(deliveries == 1 && e.handled);
    e.type = Type::kKeyDown;
    e.handled = false;
    uievents::DispatchInput(e);
    CHECK(deliveries == 2 && !e.handled);
    e.type = Type::kKeyUp;
    uievents::DispatchInput(e);
    keyboard_menu::capture_gate().begin();
    e.type = Type::kButtonDown;
    e.button = rex::MouseButton::kLeft;
    e.handled = false;
    uievents::DispatchInput(e);
    CHECK(e.handled && deliveries == 4 && last_handled && last_capture_delivery);
    CHECK(!uievents::IsCaptureDelivery());
    CHECK(keyboard_menu::capture_gate().take() == 1);
    uievents::DispatchFocus(false);
    CHECK(keyboard_menu::capture_gate().take() == -1);
    keyboard_menu::capture_gate().finish();
    for (const auto& [button, id] : {
             std::pair{rex::MouseButton::kRight, 2}, std::pair{rex::MouseButton::kMiddle, 4},
             std::pair{rex::MouseButton::kX1, 5}, std::pair{rex::MouseButton::kX2, 6}}) {
        keyboard_menu::capture_gate().begin();
        const int before = deliveries;
        e.type = Type::kButtonDown;
        e.button = button;
        e.handled = false;
        uievents::DispatchInput(e);
        CHECK(e.handled && deliveries == before);
        CHECK(keyboard_menu::capture_gate().take() == id);
        keyboard_menu::capture_gate().finish();
        e.type = Type::kButtonUp;
        e.handled = false;
        uievents::DispatchInput(e);
        CHECK(e.handled && deliveries == before);
        e.type = Type::kButtonDown;
        e.handled = false;
        uievents::DispatchInput(e);
        CHECK(!e.handled && deliveries == before + 1);
        e.type = Type::kButtonUp;
        uievents::DispatchInput(e);
    }
    for (const auto& [direction, id] : {std::pair{1.0f, 7}, std::pair{-1.0f, 10}}) {
        keyboard_menu::capture_gate().begin();
        const int before = deliveries;
        e.type = Type::kWheel;
        e.scroll_y = direction;
        e.handled = false;
        uievents::DispatchInput(e);
        CHECK(e.handled && deliveries == before);
        CHECK(keyboard_menu::capture_gate().take() == id);
        keyboard_menu::capture_gate().finish();
        CHECK(!keyboard_menu::capture_gate().active()); // wheel releases as a pulse
        e.handled = false;
        uievents::DispatchInput(e);
        CHECK(!e.handled && deliveries == before + 1);
    }
    // The input filter (input/steam_echo.cpp): what it takes reaches no capture and no listener, and is marked handled.
    uievents::SetInputFilter([](rex::InputEvent& ev) { return ev.type == Type::kKeyDown; });
    keyboard_menu::capture_gate().begin();
    const int before_filter = deliveries;
    e.type = Type::kKeyDown;
    e.key = rex::VirtualKey::kW;
    e.handled = false;
    uievents::DispatchInput(e);
    CHECK(e.handled && deliveries == before_filter);
    CHECK(keyboard_menu::capture_gate().take() == 0);
    keyboard_menu::capture_gate().finish();
    uievents::SetInputFilter(nullptr);
    e.handled = false;
    uievents::DispatchInput(e);
    CHECK(!e.handled && deliveries == before_filter + 1);
    std::printf("keyboard event capture: %d checks passed\n", checks);
}
