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
#include "service/session_agent.h"
#include "service/win_service.h"

#include <algorithm>
#include <cmath>

namespace desklink {

// ---- InputStateTracker ----

void InputStateTracker::record_key(uint16_t vk, uint16_t scan, bool extended, bool vk_only, bool down) {
    if (vk_only || scan == 0) {
        if (vk < pressed_vks_.size()) {
            pressed_vks_.set(vk, down);
        }
    } else {
        const size_t idx = (static_cast<size_t>(scan) & 0xFF) | (extended ? 256u : 0u);
        pressed_scans_.set(idx, down);
    }
}

void InputStateTracker::record_mouse_button(uint8_t button, bool down) {
    if (button >= 1 && button < pressed_buttons_.size()) {
        pressed_buttons_.set(button, down);
    }
}

std::vector<InputStateTracker::HeldKey> InputStateTracker::held_keys() const {
    std::vector<HeldKey> out;
    for (size_t i = 0; i < pressed_scans_.size(); ++i) {
        if (pressed_scans_.test(i)) {
            HeldKey hk;
            hk.scan_code = static_cast<uint16_t>(i & 0xFF);
            hk.extended = (i >= 256);
            hk.vk_only = false;
            out.push_back(hk);
        }
    }
    for (size_t vk = 0; vk < pressed_vks_.size(); ++vk) {
        if (pressed_vks_.test(vk)) {
            HeldKey hk;
            hk.vk_code = static_cast<uint16_t>(vk);
            hk.vk_only = true;
            out.push_back(hk);
        }
    }
    return out;
}

std::vector<uint8_t> InputStateTracker::held_mouse_buttons() const {
    std::vector<uint8_t> out;
    for (uint8_t b = 1; b < pressed_buttons_.size(); ++b) {
        if (pressed_buttons_.test(b)) out.push_back(b);
    }
    return out;
}

void InputStateTracker::clear() {
    pressed_scans_.reset();
    pressed_vks_.reset();
    pressed_buttons_.reset();
}

// ---- Helpers ----

namespace {
void dispatch_inputs(const INPUT* inputs, UINT count) {
    if (!inputs || count == 0) return;
    if (SessionAgent::try_send_inputs(inputs, count)) {
        return;
    }
    SendInput(count, const_cast<LPINPUT>(inputs), sizeof(INPUT));
}
} // namespace

// ---- InputInjector ----

InputInjector::~InputInjector() {
    stop();
}

bool InputInjector::start() {
    stop();
    tracker_.clear();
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
    std::vector<INPUT> inputs;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        release_gen_.fetch_add(1, std::memory_order_release);
        while (!queue_.empty()) {
            queue_.pop();
        }

        for (const auto& hk : tracker_.held_keys()) {
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.dwExtraInfo = kInjectedInputTag;
            if (hk.vk_only) {
                in.ki.wVk = hk.vk_code;
                in.ki.dwFlags = KEYEVENTF_KEYUP | (hk.extended ? KEYEVENTF_EXTENDEDKEY : 0);
            } else {
                in.ki.wScan = hk.scan_code;
                in.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP | (hk.extended ? KEYEVENTF_EXTENDEDKEY : 0);
            }
            inputs.push_back(in);
        }

        for (uint8_t btn : tracker_.held_mouse_buttons()) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dwExtraInfo = kInjectedInputTag;
            switch (btn) {
            case 1: in.mi.dwFlags = MOUSEEVENTF_LEFTUP; break;
            case 2: in.mi.dwFlags = MOUSEEVENTF_RIGHTUP; break;
            case 3: in.mi.dwFlags = MOUSEEVENTF_MIDDLEUP; break;
            case 4: in.mi.dwFlags = MOUSEEVENTF_XUP; in.mi.mouseData = XBUTTON1; break;
            case 5: in.mi.dwFlags = MOUSEEVENTF_XUP; in.mi.mouseData = XBUTTON2; break;
            default: continue;
            }
            inputs.push_back(in);
        }
        tracker_.clear();
    }

    // Fallback check for physical modifier states
    const WORD mods[] = {VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LSHIFT, VK_RSHIFT, VK_LWIN, VK_RWIN};
    for (WORD vk : mods) {
        if (GetAsyncKeyState(vk) & 0x8000) {
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.wVk = vk;
            const bool is_ext = (vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_LWIN || vk == VK_RWIN);
            in.ki.dwFlags = KEYEVENTF_KEYUP | (is_ext ? KEYEVENTF_EXTENDEDKEY : 0);
            in.ki.dwExtraInfo = kInjectedInputTag;
            inputs.push_back(in);
        }
    }

    if (!inputs.empty()) {
        dispatch_inputs(inputs.data(), static_cast<UINT>(inputs.size()));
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
    return WinService::trigger_sas_via_service();
}

void InputInjector::worker_loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (running_) {
        std::queue<InjectCommand> local_q;
        uint64_t batch_gen = 0;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [&]() { return !running_ || !queue_.empty(); });
            if (!running_ && queue_.empty()) break;
            batch_gen = release_gen_.load(std::memory_order_acquire);
            std::swap(local_q, queue_);
        }
        while (!local_q.empty()) {
            if (!running_ || release_gen_.load(std::memory_order_acquire) != batch_gen) {
                break;
            }
            InjectCommand cmd = std::move(local_q.front());
            local_q.pop();

            // Coalesce back-to-back mouse move packets queued during a burst without reordering
            // across clicks, wheel, or key events.
            if (std::holds_alternative<MouseMoveAbsMsg>(cmd)) {
                while (!local_q.empty() && std::holds_alternative<MouseMoveAbsMsg>(local_q.front())) {
                    cmd = std::move(local_q.front());
                    local_q.pop();
                }
            } else if (auto* rel = std::get_if<MouseMoveRelMsg>(&cmd)) {
                while (!local_q.empty() && std::holds_alternative<MouseMoveRelMsg>(local_q.front())) {
                    const auto& nxt = std::get<MouseMoveRelMsg>(local_q.front());
                    rel->dx += nxt.dx;
                    rel->dy += nxt.dy;
                    rel->seq = nxt.seq;
                    rel->timestamp_us = nxt.timestamp_us;
                    local_q.pop();
                }
            }

            apply_command(cmd);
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
            dispatch_inputs(in, 2);
        }
    };
    toggle_if_needed(VK_CAPITAL, locks.caps_lock);
    toggle_if_needed(VK_NUMLOCK, locks.num_lock);
    toggle_if_needed(VK_SCROLL, locks.scroll_lock);
}

void InputInjector::send_gesture(TouchpadGestureType gesture) {
    auto send_combo = [](std::initializer_list<WORD> vks) {
        std::vector<INPUT> seq;
        for (WORD vk : vks) {
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.wVk = vk;
            in.ki.dwExtraInfo = kInjectedInputTag;
            seq.push_back(in);
        }
        for (auto it = vks.end(); it != vks.begin();) {
            --it;
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.wVk = *it;
            in.ki.dwFlags = KEYEVENTF_KEYUP;
            in.ki.dwExtraInfo = kInjectedInputTag;
            seq.push_back(in);
        }
        dispatch_inputs(seq.data(), static_cast<UINT>(seq.size()));
    };

    switch (gesture) {
    case TouchpadGestureType::ThreeFingerUp:    send_combo({VK_LWIN, VK_TAB}); break;
    case TouchpadGestureType::ThreeFingerDown:  send_combo({VK_LWIN, 'D'}); break;
    case TouchpadGestureType::ThreeFingerLeft:  send_combo({VK_LWIN, VK_LCONTROL, VK_LEFT}); break;
    case TouchpadGestureType::ThreeFingerRight: send_combo({VK_LWIN, VK_LCONTROL, VK_RIGHT}); break;
    case TouchpadGestureType::FourFingerSwitch: send_combo({VK_LMENU, VK_TAB}); break;
    }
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

            const int px = msg.has_pixel_coords
                ? std::clamp(msg.target_x, vx, vx + vw - 1)
                : (vx + static_cast<int>(nx * static_cast<double>(vw - 1)));
            const int py = msg.has_pixel_coords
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
            dispatch_inputs(&in, 1);
        } else if constexpr (std::is_same_v<T, MouseMoveRelMsg>) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dx = msg.dx;
            in.mi.dy = msg.dy;
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
            in.mi.dwExtraInfo = kInjectedInputTag;
            dispatch_inputs(&in, 1);
        } else if constexpr (std::is_same_v<T, MouseButtonMsg>) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                tracker_.record_mouse_button(msg.button, msg.down);
            }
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
            dispatch_inputs(&in, 1);
        } else if constexpr (std::is_same_v<T, MouseWheelMsg>) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dwFlags = msg.horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
            in.mi.mouseData = static_cast<DWORD>(msg.delta);
            in.mi.dwExtraInfo = kInjectedInputTag;
            dispatch_inputs(&in, 1);
        } else if constexpr (std::is_same_v<T, KeyEventMsg>) {
            if (msg.unicode_char != 0 || msg.vk_code == VK_PACKET) {
                const WORD uc = static_cast<WORD>(msg.unicode_char != 0 ? msg.unicode_char : msg.scan_code);
                if (uc != 0) {
                    INPUT in{};
                    in.type = INPUT_KEYBOARD;
                    in.ki.wVk = 0;
                    in.ki.wScan = uc;
                    in.ki.dwFlags = KEYEVENTF_UNICODE | (msg.down ? 0 : KEYEVENTF_KEYUP);
                    in.ki.dwExtraInfo = kInjectedInputTag;
                    dispatch_inputs(&in, 1);
                }
                return;
            }
            const bool is_media_or_vk_only = (msg.scan_code == 0) ||
                (msg.vk_code >= VK_BROWSER_BACK && msg.vk_code <= VK_LAUNCH_APP2) ||
                msg.vk_code == VK_LWIN || msg.vk_code == VK_RWIN;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                tracker_.record_key(msg.vk_code, msg.scan_code, msg.extended, is_media_or_vk_only, msg.down);
            }
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.dwExtraInfo = kInjectedInputTag;
            if (is_media_or_vk_only) {
                in.ki.wVk = msg.vk_code;
                in.ki.dwFlags = (msg.down ? 0 : KEYEVENTF_KEYUP) | (msg.extended ? KEYEVENTF_EXTENDEDKEY : 0);
            } else {
                in.ki.wScan = msg.scan_code;
                in.ki.dwFlags = KEYEVENTF_SCANCODE |
                                (msg.down ? 0 : KEYEVENTF_KEYUP) |
                                (msg.extended ? KEYEVENTF_EXTENDEDKEY : 0);
            }
            dispatch_inputs(&in, 1);
        } else if constexpr (std::is_same_v<T, LockKeysStateMsg>) {
            sync_lock_keys(msg);
        } else if constexpr (std::is_same_v<T, TouchpadGestureMsg>) {
            send_gesture(msg.gesture);
        }
    }, cmd);
}

} // namespace desklink
