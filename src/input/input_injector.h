#pragma once

#include "protocol/messages.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <thread>
#include <variant>

namespace desklink {

using InjectCommand = std::variant<
    MouseMoveAbsMsg,
    MouseMoveRelMsg,
    MouseButtonMsg,
    MouseWheelMsg,
    KeyEventMsg,
    LockKeysStateMsg
>;

/**
 * Strictly ordered FIFO SendInput injection engine.
 * Eliminates race conditions / transposed keystrokes present in multi-socket implementations.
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

    std::atomic<bool> running_{false};
    std::mutex mutex_;
    std::condition_variable cv_;
    std::queue<InjectCommand> queue_;
    std::thread worker_;
};

} // namespace desklink
