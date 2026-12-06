#include "common/win_utils.h"
#include "input/input_hook.h"
#include "input/input_injector.h"

#include <iostream>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;

    // 1. InputStateTracker exact held key & button tracking (anti-stuck)
    InputStateTracker tracker;
    tracker.record_key('W', 0x11, false, false, true);
    tracker.record_key('A', 0x1E, false, false, true);
    tracker.record_key(0x26 /* VK_UP */, 0x48, true, false, true);
    tracker.record_mouse_button(1, true);
    tracker.record_mouse_button(4 /* XButton1 */, true);

    CHECK(tracker.held_keys().size() == 3);
    CHECK(tracker.held_mouse_buttons().size() == 2);

    tracker.record_key('A', 0x1E, false, false, false);
    tracker.record_mouse_button(1, false);
    CHECK(tracker.held_keys().size() == 2);
    CHECK(tracker.held_mouse_buttons().size() == 1);
    CHECK(tracker.held_mouse_buttons()[0] == 4);

    tracker.clear();
    CHECK(tracker.held_keys().empty());
    CHECK(tracker.held_mouse_buttons().empty());

    // 2. Hotkey formatter (keyboard + XButton1/XButton2)
    HotkeyBinding hb_kb{0x0002 | 0x0001, 'L'};
    CHECK(format_hotkey_label(hb_kb) == "Ctrl+Alt+L");

    HotkeyBinding hb_xb{0x0002, 0x05 /* VK_XBUTTON1 */};
    CHECK(format_hotkey_label(hb_xb) == "Ctrl+Mouse XButton1");

    // 3. Precision Touchpad 3/4-finger swipe classification
    TouchpadGestureType g{};
    CHECK(InputHook::classify_touchpad_swipe(3, 0.0f, -60.0f, g) && g == TouchpadGestureType::ThreeFingerUp);
    CHECK(InputHook::classify_touchpad_swipe(3, 0.0f, 60.0f, g) && g == TouchpadGestureType::ThreeFingerDown);
    CHECK(InputHook::classify_touchpad_swipe(3, -70.0f, 5.0f, g) && g == TouchpadGestureType::ThreeFingerLeft);
    CHECK(InputHook::classify_touchpad_swipe(3, 70.0f, 5.0f, g) && g == TouchpadGestureType::ThreeFingerRight);
    CHECK(InputHook::classify_touchpad_swipe(4, 55.0f, 0.0f, g) && g == TouchpadGestureType::FourFingerSwitch);
    CHECK(!InputHook::classify_touchpad_swipe(3, 5.0f, 5.0f, g)); // Below threshold

    std::cout << "test_input_state PASSED\n";
    return 0;
}
