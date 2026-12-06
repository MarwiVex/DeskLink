#pragma once

#include <atomic>
#include <cstdint>
#include <thread>

namespace desklink {

/**
 * Visual feedback overlay:
 * - Renders a subtle animated glowing halo around the cursor on focus transition
 * - Parks local cursor at screen corner when controlling a remote peer
 */
class CursorOverlay {
public:
    CursorOverlay() = default;
    ~CursorOverlay();

    bool start();
    void stop();

    void show_halo(int32_t x, int32_t y);
    void park_cursor_offscreen();

private:
    void thread_proc();

    std::atomic<bool> running_{false};
    unsigned long thread_id_ = 0;
    void* hwnd_ = nullptr;
    std::thread worker_;
};

} // namespace desklink
