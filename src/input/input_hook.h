#pragma once

#include "common/config.h"
#include "common/ring_buffer.h"
#include "protocol/messages.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace desklink {

enum class CapturedEventKind : uint8_t {
    MouseMoveLL = 1,
    MouseRawDelta = 2,
    MouseButton = 3,
    MouseWheel = 4,
    Key = 5,
    TouchpadGesture = 6,
    HotkeyTrigger = 7,
    MicPtt = 8,
    HotkeyBindComplete = 9
};

enum class HotkeyActionKind : uint8_t {
    None = 0,
    CursorLock = 1,
    GamingMode = 2,
    LockAll = 3,
    PeerSwitch = 4
};

struct CapturedEvent {
    CapturedEventKind kind = CapturedEventKind::MouseMoveLL;
    uint64_t timestamp_us = 0;
    int32_t x = 0;
    int32_t y = 0;
    int32_t dx = 0;
    int32_t dy = 0;
    uint8_t button = 0;
    bool down = false;
    bool horizontal = false;
    int32_t wheel_delta = 0;
    uint16_t vk_code = 0;
    uint16_t scan_code = 0;
    bool extended = false;
    uint32_t unicode_char = 0;
    TouchpadGestureType gesture = TouchpadGestureType::ThreeFingerUp;
    HotkeyActionKind hotkey_action = HotkeyActionKind::None;
    int32_t peer_index = 0;
    bool bind_accepted = false;
    HotkeyBinding bind_result{};
};

struct InputHookCallbacks {
    std::function<void(int32_t x, int32_t y, int32_t dx, int32_t dy, uint64_t ts_us)> on_mouse_move;
    std::function<void(int32_t dx, int32_t dy, uint64_t ts_us)> on_mouse_raw_delta;
    std::function<void(uint8_t button, bool down, int32_t x, int32_t y)> on_mouse_button;
    std::function<void(bool horizontal, int32_t delta)> on_mouse_wheel;
    std::function<void(uint16_t vk, uint16_t scan, bool down, bool extended)> on_key;
    // Additive full KeyEventMsg callback (includes unicode_char for VK_PACKET).
    // When bound, on_key_msg is invoked instead of on_key.
    std::function<void(const KeyEventMsg&)> on_key_msg;
    std::function<void(TouchpadGestureType gesture)> on_touchpad_gesture;
    std::function<void(int peer_index)> on_peer_hotkey;
    std::function<void()> on_toggle_cursor_lock;
    std::function<void()> on_toggle_gaming_mode;
    std::function<void()> on_lock_all_hotkey;
    std::function<void(bool pressed)> on_mic_ptt;
};

using HotkeyCaptureCallback = std::function<void(bool accepted, HotkeyBinding binding)>;

/**
 * Ultra-low-latency Win32 input hook + Raw Input reader:
 * - Hook callbacks ONLY push to lock-free SPSC RingBuffer and return in <5 us
 * - Supports high-polling-rate mouse coalescing & unclamped Raw Input remote deltas
 * - Supports keyboard + XButton1/2 hotkeys and interactive UI hotkey binding
 * - Supports Precision Touchpad multi-finger gesture classification & smooth scroll
 */
class InputHook {
public:
    InputHook() = default;
    ~InputHook();

    bool start(const InputSettings& settings, InputHookCallbacks callbacks);
    void stop();

    void update_settings(const InputSettings& settings);
    void set_remote_capture(bool active, int32_t anchor_x, int32_t anchor_y);
    void end_remote_capture_at(int32_t restore_x, int32_t restore_y, int32_t park_x, int32_t park_y, bool restore_pos);
    bool is_remote_capture() const { return remote_capture_.load(std::memory_order_acquire); }

    void start_hotkey_capture(HotkeyCaptureCallback cb);
    void cancel_hotkey_capture();

    static bool classify_touchpad_swipe(int finger_count, float dx, float dy, TouchpadGestureType& out_gesture);
    static bool is_altgr_active(bool l_ctrl, bool r_ctrl, bool l_alt, bool r_alt);

private:
    void hook_thread_proc();
    void dispatch_thread_proc();
    bool check_hotkey_match(uint16_t vk, bool down, bool& out_consume);
    uint32_t current_modifiers() const;
    bool push_event(const CapturedEvent& ev, bool critical);
    void reset_modifier_and_local_state();

    static intptr_t __stdcall ll_mouse_proc(int code, uintptr_t wparam, intptr_t lparam);
    static intptr_t __stdcall ll_key_proc(int code, uintptr_t wparam, intptr_t lparam);
    static intptr_t __stdcall raw_wnd_proc(void* hwnd, unsigned int msg, uintptr_t wparam, intptr_t lparam);

    InputSettings settings_;
    std::mutex settings_mutex_;
    InputHookCallbacks callbacks_;

    std::mutex bind_mutex_;
    std::atomic<bool> binding_active_{false};
    HotkeyCaptureCallback bind_cb_;

    RingBuffer<CapturedEvent, 4096> queue_;
    std::atomic<bool> running_{false};
    std::atomic<bool> remote_capture_{false};
    std::atomic<bool> reset_ll_tracking_{false};
    std::atomic<bool> reset_raw_tracking_{false};
    std::atomic<bool> restore_guard_active_{false};
    std::atomic<uint64_t> restore_guard_until_us_{0};
    std::atomic<int32_t> restore_target_x_{0};
    std::atomic<int32_t> restore_target_y_{0};
    std::atomic<int32_t> restore_park_x_{0};
    std::atomic<int32_t> restore_park_y_{0};
    std::atomic<int> restore_good_events_{0};
    std::atomic<void*> raw_hwnd_{nullptr};

    std::atomic<bool> l_ctrl_{false};
    std::atomic<bool> r_ctrl_{false};
    std::atomic<bool> l_alt_{false};
    std::atomic<bool> r_alt_{false};
    std::atomic<bool> l_shift_{false};
    std::atomic<bool> r_shift_{false};
    std::atomic<bool> l_win_{false};
    std::atomic<bool> r_win_{false};
    std::atomic<bool> ptt_active_{false};

    std::array<std::atomic<bool>, 256> local_keys_down_{};
    std::array<std::atomic<bool>, 6> local_buttons_down_{};

    // Raw Input / HID state (accessed on hook_thread_proc)
    uint64_t hid_last_gesture_us_ = 0;
    float hid_dx_ = 0.0f;
    float hid_dy_ = 0.0f;
    int hid_fingers_ = 0;
    bool hid_has_prev_xy_ = false;
    int32_t hid_prev_x_ = 0;
    int32_t hid_prev_y_ = 0;
    void* hid_last_dev_ = nullptr;
    std::vector<uint8_t> hid_preparsed_;
    bool raw_abs_valid_ = false;
    int32_t raw_abs_last_x_ = 0;
    int32_t raw_abs_last_y_ = 0;

    void* wake_event_ = nullptr;
    void* ready_event_ = nullptr;
    std::atomic<bool> hooks_ready_ok_{false};
    unsigned long hook_thread_id_ = 0;
    std::thread hook_thread_;
    std::thread dispatch_thread_;

    static InputHook* instance_;
};

} // namespace desklink
