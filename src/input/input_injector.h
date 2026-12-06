#pragma once

#include "protocol/messages.h"

#include <atomic>
#include <bitset>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <thread>
#include <variant>
#include <vector>

namespace desklink {

/**
 * Exact per-session state tracker for pressed scancodes, VK-only keys, and mouse buttons.
 * Guarantees zero stuck keys/buttons if connection drops or focus leaves mid-press.
 */
class InputStateTracker {
public:
    struct HeldKey {
        uint16_t vk_code = 0;
        uint16_t scan_code = 0;
        bool extended = false;
        bool vk_only = false;
    };

    void record_key(uint16_t vk, uint16_t scan, bool extended, bool vk_only, bool down);
    void record_mouse_button(uint8_t button, bool down);

    std::vector<HeldKey> held_keys() const;
    std::vector<uint8_t> held_mouse_buttons() const;
    void clear();

private:
    std::bitset<512> pressed_scans_;
    std::bitset<256> pressed_vks_;
    std::bitset<6> pressed_buttons_;
};

using InjectCommand = std::variant<
    MouseMoveAbsMsg,
    MouseMoveRelMsg,
    MouseButtonMsg,
    MouseWheelMsg,
    KeyEventMsg,
    LockKeysStateMsg,
    TouchpadGestureMsg
>;

/**
 * Strictly ordered FIFO SendInput injection engine with:
 * - Anti-stuck bitset release of ALL pressed keys & mouse buttons
 * - Transparent delegation to SessionAgent IPC pipe when DeskLinkService is active
 * - Precision Touchpad gesture synthesis
 */
class InputInjector {
public:
    InputInjector() = default;
    ~InputInjector();

    bool start();
    void stop();

    void enqueue(InjectCommand cmd);
    void release_all_keys();

    static LockKeysStateMsg read_local_lock_keys();
    static bool trigger_sas();

private:
    void worker_loop();
    void apply_command(const InjectCommand& cmd);
    void sync_lock_keys(const LockKeysStateMsg& locks);
    void send_gesture(TouchpadGestureType gesture);

    InputStateTracker tracker_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> release_gen_{0};
    std::mutex mutex_;
    std::condition_variable cv_;
    std::queue<InjectCommand> queue_;
    std::thread worker_;
};

} // namespace desklink
