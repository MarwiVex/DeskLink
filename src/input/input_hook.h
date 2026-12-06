#pragma once

#include "common/config.h"
#include "common/ring_buffer.h"
#include "protocol/messages.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

namespace desklink {

enum class CapturedEventKind : uint8_t {
    MouseMoveLL = 1,
    MouseRawDelta = 2,
    MouseButton = 3,
    MouseWheel = 4,
    Key = 5,
    TouchpadGesture = 6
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
    TouchpadGestureType gesture = TouchpadGestureType::ThreeFingerUp;
};

struct InputHookCallbacks {
    std::function<void(int32_t x, int32_t y, int32_t dx, int32_t dy, uint64_t ts_us)> on_mouse_move;
    std::function<void(int32_t dx, int32_t dy, uint64_t ts_us)> on_mouse_raw_delta;
    std::function<void(uint8_t button, bool down, int32_t x, int32_t y)> on_mouse_button;
    std::function<void(bool horizontal, int32_t delta)> on_mouse_wheel;
    std::function<void(uint16_t vk, uint16_t scan, bool down, bool extended)> on_key;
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
    bool is_remote_capture() const { return remote_capture_.load(std::memory_order_acquire); }

    void start_hotkey_capture(HotkeyCaptureCallback cb);
    void cancel_hotkey_capture();

    static bool classify_touchpad_swipe(int finger_count, float dx, float dy, TouchpadGestureType& out_gesture);

private:
    void hook_thread_proc();
    void dispatch_thread_proc();
    bool check_hotkey_match(uint16_t vk, bool down, bool& out_consume);
    uint32_t current_modifiers() const;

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
    std::atomic<int32_t> anchor_x_{0};
    std::atomic<int32_t> anchor_y_{0};

    std::atomic<bool> mod_ctrl_{false};
    std::atomic<bool> mod_alt_{false};
    std::atomic<bool> mod_shift_{false};
    std::atomic<bool> mod_win_{false};
    std::atomic<bool> ptt_active_{false};

    void* wake_event_ = nullptr;
    unsigned long hook_thread_id_ = 0;
    std::thread hook_thread_;
    std::thread dispatch_thread_;

    static InputHook* instance_;
};

} // namespace desklink
