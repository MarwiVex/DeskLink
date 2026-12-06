#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <sas.h>

#include "input/input_injector.h"
#include "common/types.h"

#include <algorithm>
#include <cmath>

namespace desklink {

InputInjector::~InputInjector() {
    stop();
}

bool InputInjector::start() {
    stop();
    running_ = true;
    worker_ = std::thread(&InputInjector::worker_loop, this);
    return true;
}

void InputInjector::stop() {
    running_ = false;
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    while (!queue_.empty()) queue_.pop();
}

void InputInjector::enqueue(InjectCommand cmd) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Cap pending queue defensively; never drop keys/buttons, only stale move coalescing if huge
        if (queue_.size() > 4096) {
            if (std::holds_alternative<MouseMoveAbsMsg>(cmd) || std::holds_alternative<MouseMoveRelMsg>(cmd)) {
                return;
            }
        }
        queue_.push(std::move(cmd));
    }
    cv_.notify_one();
}

void InputInjector::release_all_keys() {
    const WORD mods[] = {VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LSHIFT, VK_RSHIFT, VK_LWIN, VK_RWIN};
    std::vector<INPUT> inputs;
    for (WORD vk : mods) {
        if (GetAsyncKeyState(vk) & 0x8000) {
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.wVk = vk;
            in.ki.dwFlags = KEYEVENTF_KEYUP;
            in.ki.dwExtraInfo = kInjectedInputTag;
            inputs.push_back(in);
        }
    }
    if (!inputs.empty()) {
        SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    }
}

LockKeysStateMsg InputInjector::read_local_lock_keys() {
    LockKeysStateMsg s;
    s.caps_lock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    s.num_lock = (GetKeyState(VK_NUMLOCK) & 1) != 0;
    s.scroll_lock = (GetKeyState(VK_SCROLL) & 1) != 0;
    return s;
}

bool InputInjector::trigger_sas() {
    SendSAS(FALSE);
    return true;
}

void InputInjector::worker_loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (running_) {
        std::queue<InjectCommand> local_q;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [&]() { return !running_ || !queue_.empty(); });
            if (!running_ && queue_.empty()) break;
            std::swap(local_q, queue_);
        }
        while (!local_q.empty()) {
            apply_command(local_q.front());
            local_q.pop();
        }
    }
}

void InputInjector::sync_lock_keys(const LockKeysStateMsg& locks) {
    auto toggle_if_needed = [](WORD vk, bool desired) {
        const bool cur = (GetKeyState(vk) & 1) != 0;
        if (cur != desired) {
            INPUT in[2]{};
            in[0].type = INPUT_KEYBOARD;
            in[0].ki.wVk = vk;
            in[0].ki.dwExtraInfo = kInjectedInputTag;
            in[1].type = INPUT_KEYBOARD;
            in[1].ki.wVk = vk;
            in[1].ki.dwFlags = KEYEVENTF_KEYUP;
            in[1].ki.dwExtraInfo = kInjectedInputTag;
            SendInput(2, in, sizeof(INPUT));
        }
    };
    toggle_if_needed(VK_CAPITAL, locks.caps_lock);
    toggle_if_needed(VK_NUMLOCK, locks.num_lock);
    toggle_if_needed(VK_SCROLL, locks.scroll_lock);
}

void InputInjector::apply_command(const InjectCommand& cmd) {
    std::visit([&](const auto& msg) {
        using T = std::decay_t<decltype(msg)>;
        if constexpr (std::is_same_v<T, MouseMoveAbsMsg>) {
            const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
            const int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

            const double nx = std::clamp(static_cast<double>(msg.norm_x), 0.0, 1.0);
            const double ny = std::clamp(static_cast<double>(msg.norm_y), 0.0, 1.0);

            // Or use exact target_x/target_y if within bounds, mapped to 0..65535 virtual desktop
            const int px = (msg.target_x != 0 || msg.target_y != 0)
                ? std::clamp(msg.target_x, vx, vx + vw - 1)
                : (vx + static_cast<int>(nx * static_cast<double>(vw - 1)));
            const int py = (msg.target_x != 0 || msg.target_y != 0)
                ? std::clamp(msg.target_y, vy, vy + vh - 1)
                : (vy + static_cast<int>(ny * static_cast<double>(vh - 1)));

            const LONG abs_x = static_cast<LONG>(std::llround(
                (static_cast<double>(px - vx) * 65535.0) / std::max(1, vw - 1)));
            const LONG abs_y = static_cast<LONG>(std::llround(
                (static_cast<double>(py - vy) * 65535.0) / std::max(1, vh - 1)));

            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dx = abs_x;
            in.mi.dy = abs_y;
            in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
            in.mi.dwExtraInfo = kInjectedInputTag;
            SendInput(1, &in, sizeof(INPUT));
        } else if constexpr (std::is_same_v<T, MouseMoveRelMsg>) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dx = msg.dx;
            in.mi.dy = msg.dy;
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
            in.mi.dwExtraInfo = kInjectedInputTag;
            SendInput(1, &in, sizeof(INPUT));
        } else if constexpr (std::is_same_v<T, MouseButtonMsg>) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dwExtraInfo = kInjectedInputTag;
            switch (msg.button) {
            case 1: in.mi.dwFlags = msg.down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
            case 2: in.mi.dwFlags = msg.down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
            case 3: in.mi.dwFlags = msg.down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
            case 4:
                in.mi.dwFlags = msg.down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
                in.mi.mouseData = XBUTTON1;
                break;
            case 5:
                in.mi.dwFlags = msg.down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
                in.mi.mouseData = XBUTTON2;
                break;
            default: return;
            }
            SendInput(1, &in, sizeof(INPUT));
        } else if constexpr (std::is_same_v<T, MouseWheelMsg>) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dwFlags = msg.horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
            in.mi.mouseData = static_cast<DWORD>(msg.delta);
            in.mi.dwExtraInfo = kInjectedInputTag;
            SendInput(1, &in, sizeof(INPUT));
        } else if constexpr (std::is_same_v<T, KeyEventMsg>) {
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.dwExtraInfo = kInjectedInputTag;
            const bool is_media_or_vk_only = (msg.scan_code == 0) ||
                (msg.vk_code >= VK_BROWSER_BACK && msg.vk_code <= VK_LAUNCH_APP2) ||
                msg.vk_code == VK_LWIN || msg.vk_code == VK_RWIN;
            if (is_media_or_vk_only) {
                in.ki.wVk = msg.vk_code;
                in.ki.dwFlags = (msg.down ? 0 : KEYEVENTF_KEYUP) | (msg.extended ? KEYEVENTF_EXTENDEDKEY : 0);
            } else {
                in.ki.wScan = msg.scan_code;
                in.ki.dwFlags = KEYEVENTF_SCANCODE |
                                (msg.down ? 0 : KEYEVENTF_KEYUP) |
                                (msg.extended ? KEYEVENTF_EXTENDEDKEY : 0);
            }
            SendInput(1, &in, sizeof(INPUT));
        } else if constexpr (std::is_same_v<T, LockKeysStateMsg>) {
            sync_lock_keys(msg);
        }
    }, cmd);
}

} // namespace desklink
