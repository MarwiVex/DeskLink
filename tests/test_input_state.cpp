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

    // 1b. InputStateTracker edge cases: extended vs non-extended scancodes, vk_only, bounds
    tracker.record_key(0x11 /* VK_CONTROL */, 0x1D, false, false, true);
    tracker.record_key(0xA3 /* VK_RCONTROL */, 0x1D, true, false, true);
    tracker.record_key(0x5B /* VK_LWIN */, 0, false, true, true);
    tracker.record_key(0xAF /* VK_VOLUME_UP */, 0, false, false, true); // scan==0 => vk_only
    CHECK(tracker.held_keys().size() == 4);

    // Release only non-extended 0x1D; extended 0x1D must remain held
    tracker.record_key(0x11, 0x1D, false, false, false);
    CHECK(tracker.held_keys().size() == 3);
    bool found_ext_ctrl = false;
    for (const auto& hk : tracker.held_keys()) {
        if (!hk.vk_only && hk.scan_code == 0x1D && hk.extended) {
            found_ext_ctrl = true;
        }
    }
    CHECK(found_ext_ctrl);

    // Double press + single release clears cleanly; releasing unpressed key is safe
    tracker.record_key('Z', 0x2C, false, false, true);
    tracker.record_key('Z', 0x2C, false, false, true);
    tracker.record_key('Z', 0x2C, false, false, false);
    tracker.record_key('X', 0x2D, false, false, false); // never pressed
    CHECK(tracker.held_keys().size() == 3);

    // Out-of-bounds mouse buttons ignored safely
    tracker.record_mouse_button(0, true);
    tracker.record_mouse_button(6, true);
    tracker.record_mouse_button(255, true);
    CHECK(tracker.held_mouse_buttons().empty());
    tracker.clear();

    // 2. Hotkey formatter (keyboard + XButton1/XButton2)
    HotkeyBinding hb_kb{0x0002 | 0x0001, 'L'};
    CHECK(format_hotkey_label(hb_kb) == "Ctrl+Alt+L");

    HotkeyBinding hb_xb{0x0002, 0x05 /* VK_XBUTTON1 */};
    CHECK(format_hotkey_label(hb_xb) == "Ctrl+Mouse XButton1");

    // 2b. Independent L/R modifier + AltGr detection
    CHECK(InputHook::is_altgr_active(true, false, false, true));   // LCtrl + RAlt (AltGr)
    CHECK(!InputHook::is_altgr_active(true, false, true, false));  // LCtrl + LAlt
    CHECK(!InputHook::is_altgr_active(false, true, true, false));  // RCtrl + LAlt
    CHECK(!InputHook::is_altgr_active(false, true, false, true));  // RCtrl + RAlt
    CHECK(!InputHook::is_altgr_active(false, false, false, true)); // RAlt only
    CHECK(!InputHook::is_altgr_active(true, false, false, false)); // LCtrl only
    CHECK(!InputHook::is_altgr_active(false, false, false, false));
    CHECK(!InputHook::is_altgr_active(true, true, false, true));
    CHECK(!InputHook::is_altgr_active(true, false, true, true));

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
