#pragma once

#include <atomic>
#include <cstdint>
#include <thread>

namespace desklink {

/**
 * Visual feedback & clean cursor confinement:
 * - Animated glowing halo on focus transition
 * - 1x1 layered invisible capture window at primary center + ClipCursor + SetCursor(nullptr)
 */
class CursorOverlay {
public:
    CursorOverlay() = default;
    ~CursorOverlay();

    bool start();
    void stop();

    void show_halo(int32_t x, int32_t y);
    void begin_cursor_capture();
    void end_cursor_capture(int32_t restore_x, int32_t restore_y, bool restore_pos = true);
    // Synchronously places the real cursor (call AFTER the input hook stopped swallowing moves)
    void place_cursor(int32_t x, int32_t y);
    void park_cursor_offscreen();

private:
    void thread_proc();
    static intptr_t __stdcall capture_wnd_proc(void* hwnd, unsigned int msg, uintptr_t wparam, intptr_t lparam);

    std::atomic<bool> running_{false};
    std::atomic<bool> capture_active_{false};
    std::atomic<bool> ready_ok_{false};
    std::atomic<int32_t> restore_x_{0};
    std::atomic<int32_t> restore_y_{0};
    std::atomic<int32_t> park_x_{0};
    std::atomic<int32_t> park_y_{0};
    std::atomic<int> verify_ticks_{0};
    unsigned long thread_id_ = 0;
    void* halo_hwnd_ = nullptr;
    void* capture_hwnd_ = nullptr;
    void* ready_event_ = nullptr;
    std::thread worker_;
    static CursorOverlay* instance_;
};

} // namespace desklink
