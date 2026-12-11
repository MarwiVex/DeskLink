#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <mmsystem.h>
#include <hidsdi.h>

#include "input/input_hook.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace desklink {

namespace {
struct TimePeriodGuard {
    bool active = false;
    explicit TimePeriodGuard(UINT period_ms) {
        active = (timeBeginPeriod(period_ms) == TIMERR_NOERROR);
        period_ = period_ms;
    }
    ~TimePeriodGuard() {
        if (active) {
            timeEndPeriod(period_);
        }
    }
private:
    UINT period_ = 1;
};
} // namespace

InputHook* InputHook::instance_ = nullptr;

InputHook::~InputHook() {
    stop();
}

void InputHook::reset_modifier_and_local_state() {
    l_ctrl_.store(false, std::memory_order_relaxed);
    r_ctrl_.store(false, std::memory_order_relaxed);
    l_alt_.store(false, std::memory_order_relaxed);
    r_alt_.store(false, std::memory_order_relaxed);
    l_shift_.store(false, std::memory_order_relaxed);
    r_shift_.store(false, std::memory_order_relaxed);
    l_win_.store(false, std::memory_order_relaxed);
    r_win_.store(false, std::memory_order_relaxed);
    ptt_active_.store(false, std::memory_order_relaxed);

    for (auto& k : local_keys_down_) {
        k.store(false, std::memory_order_relaxed);
    }
    for (auto& b : local_buttons_down_) {
        b.store(false, std::memory_order_relaxed);
    }

    hid_last_gesture_us_ = 0;
    hid_dx_ = 0.0f;
    hid_dy_ = 0.0f;
    hid_fingers_ = 0;
    hid_has_prev_xy_ = false;
    hid_prev_x_ = 0;
    hid_prev_y_ = 0;
    hid_last_dev_ = nullptr;
    hid_preparsed_.clear();
    raw_abs_valid_ = false;
    raw_abs_last_x_ = 0;
    raw_abs_last_y_ = 0;
}

bool InputHook::start(const InputSettings& settings, InputHookCallbacks callbacks) {
    stop();
    settings_ = settings;
    callbacks_ = std::move(callbacks);
    instance_ = this;
    queue_.clear();
    reset_modifier_and_local_state();

    wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ready_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!wake_event_ || !ready_event_) {
        stop();
        return false;
    }

    hooks_ready_ok_.store(false, std::memory_order_release);
    running_ = true;

    dispatch_thread_ = std::thread(&InputHook::dispatch_thread_proc, this);
    hook_thread_ = std::thread(&InputHook::hook_thread_proc, this);

    const DWORD wait_res = WaitForSingleObject(static_cast<HANDLE>(ready_event_), 5000);
    const bool ready_ok = (wait_res == WAIT_OBJECT_0) && hooks_ready_ok_.load(std::memory_order_acquire);
    if (!ready_ok) {
        stop();
        return false;
    }

    CloseHandle(static_cast<HANDLE>(ready_event_));
    ready_event_ = nullptr;
    return true;
}

void InputHook::stop() {
    running_ = false;
    remote_capture_.store(false, std::memory_order_release);
    if (hook_thread_id_ != 0) {
        PostThreadMessageW(hook_thread_id_, WM_QUIT, 0, 0);
    }
    if (wake_event_) {
        SetEvent(static_cast<HANDLE>(wake_event_));
    }
    if (hook_thread_.joinable()) hook_thread_.join();
    if (dispatch_thread_.joinable()) dispatch_thread_.join();
    if (ready_event_) {
        CloseHandle(static_cast<HANDLE>(ready_event_));
        ready_event_ = nullptr;
    }
    if (wake_event_) {
        CloseHandle(static_cast<HANDLE>(wake_event_));
        wake_event_ = nullptr;
    }
    hook_thread_id_ = 0;
    reset_modifier_and_local_state();
    if (instance_ == this) instance_ = nullptr;
}

void InputHook::update_settings(const InputSettings& settings) {
    std::lock_guard<std::mutex> lock(settings_mutex_);
    settings_ = settings;
}

void InputHook::set_remote_capture(bool active, int32_t /*anchor_x*/, int32_t /*anchor_y*/) {
    if (active) {
        restore_guard_active_.store(false, std::memory_order_release);
    }
    reset_ll_tracking_.store(true, std::memory_order_release);
    reset_raw_tracking_.store(true, std::memory_order_release);
    remote_capture_.store(active, std::memory_order_release);
}

void InputHook::end_remote_capture_at(int32_t restore_x,
                                      int32_t restore_y,
                                      int32_t park_x,
                                      int32_t park_y,
                                      bool restore_pos) {
    if (restore_pos) {
        restore_target_x_.store(restore_x, std::memory_order_release);
        restore_target_y_.store(restore_y, std::memory_order_release);
        restore_park_x_.store(park_x, std::memory_order_release);
        restore_park_y_.store(park_y, std::memory_order_release);
        restore_good_events_.store(0, std::memory_order_release);
        restore_guard_until_us_.store(qpc_now_us() + 100'000ULL, std::memory_order_release);
        restore_guard_active_.store(true, std::memory_order_release);
        // Move synchronously while remote_capture_ is STILL true so ll_mouse_proc swallows concurrent RIT moves
        SetCursorPos(restore_x, restore_y);
    } else {
        restore_guard_active_.store(false, std::memory_order_release);
    }

    HWND rhw = static_cast<HWND>(raw_hwnd_.load(std::memory_order_acquire));
    if (rhw && GetCurrentThreadId() != hook_thread_id_) {
        DWORD_PTR dummy = 0;
        SendMessageTimeoutW(rhw, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 15, &dummy);
    }

    reset_ll_tracking_.store(true, std::memory_order_release);
    reset_raw_tracking_.store(true, std::memory_order_release);
    remote_capture_.store(false, std::memory_order_release);

    if (restore_pos) {
        SetCursorPos(restore_x, restore_y);
    }
}

void InputHook::start_hotkey_capture(HotkeyCaptureCallback cb) {
    std::lock_guard<std::mutex> lock(bind_mutex_);
    bind_cb_ = std::move(cb);
    binding_active_.store(true, std::memory_order_release);
}

void InputHook::cancel_hotkey_capture() {
    HotkeyCaptureCallback cb;
    {
        std::lock_guard<std::mutex> lock(bind_mutex_);
        if (binding_active_.exchange(false, std::memory_order_acq_rel)) {
            cb = std::move(bind_cb_);
        }
    }
    if (cb) cb(false, {});
}

bool InputHook::classify_touchpad_swipe(int finger_count, float dx, float dy, TouchpadGestureType& out_gesture) {
    constexpr float kSwipeThresh = 32.0f;
    if (finger_count < 3) return false;
    if (std::abs(dx) < kSwipeThresh && std::abs(dy) < kSwipeThresh) return false;

    if (finger_count >= 4) {
        out_gesture = TouchpadGestureType::FourFingerSwitch;
        return true;
    }
    if (std::abs(dy) >= std::abs(dx)) {
        out_gesture = (dy < 0.0f) ? TouchpadGestureType::ThreeFingerUp : TouchpadGestureType::ThreeFingerDown;
    } else {
        out_gesture = (dx < 0.0f) ? TouchpadGestureType::ThreeFingerLeft : TouchpadGestureType::ThreeFingerRight;
    }
    return true;
}

bool InputHook::is_altgr_active(bool l_ctrl, bool r_ctrl, bool l_alt, bool r_alt) {
    return l_ctrl && r_alt && !r_ctrl && !l_alt;
}

uint32_t InputHook::current_modifiers() const {
    const bool lc = l_ctrl_.load(std::memory_order_relaxed);
    const bool rc = r_ctrl_.load(std::memory_order_relaxed);
    const bool la = l_alt_.load(std::memory_order_relaxed);
    const bool ra = r_alt_.load(std::memory_order_relaxed);

    uint32_t mods = 0;
    if (!is_altgr_active(lc, rc, la, ra)) {
        if (la || ra) mods |= MOD_ALT;
        if (lc || rc) mods |= MOD_CONTROL;
    }
    if (l_shift_.load(std::memory_order_relaxed) || r_shift_.load(std::memory_order_relaxed)) mods |= MOD_SHIFT;
    if (l_win_.load(std::memory_order_relaxed) || r_win_.load(std::memory_order_relaxed)) mods |= MOD_WIN;
    return mods;
}

bool InputHook::push_event(const CapturedEvent& ev, bool critical) {
    if (queue_.push(ev)) {
        if (wake_event_) SetEvent(static_cast<HANDLE>(wake_event_));
        return true;
    }
    if (!critical) {
        return false;
    }
    if (wake_event_) SetEvent(static_cast<HANDLE>(wake_event_));
    for (int attempt = 0; attempt < 16; ++attempt) {
        SwitchToThread();
        if (queue_.push(ev)) {
            if (wake_event_) SetEvent(static_cast<HANDLE>(wake_event_));
            return true;
        }
    }
    log_warn("InputHook: RingBuffer full, critical input/hotkey event dropped");
    return false;
}

bool InputHook::check_hotkey_match(uint16_t vk, bool down, bool& out_consume) {
    out_consume = false;
    const bool altgr = is_altgr_active(
        l_ctrl_.load(std::memory_order_relaxed),
        r_ctrl_.load(std::memory_order_relaxed),
        l_alt_.load(std::memory_order_relaxed),
        r_alt_.load(std::memory_order_relaxed));
    const uint32_t mods = current_modifiers();

    InputSettings s;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        s = settings_;
    }

    auto match = [&](const HotkeyBinding& hb) -> bool {
        if (hb.vk_code == 0 || hb.vk_code != vk || hb.modifiers != mods) {
            return false;
        }
        if (altgr && (hb.modifiers & (MOD_CONTROL | MOD_ALT)) == (MOD_CONTROL | MOD_ALT)) {
            return false;
        }
        return true;
    };

    if (match(s.hotkey_mic_ptt)) {
        if (down && !ptt_active_.exchange(true)) {
            CapturedEvent ev{};
            ev.kind = CapturedEventKind::MicPtt;
            ev.timestamp_us = qpc_now_us();
            ev.down = true;
            push_event(ev, true);
        } else if (!down && ptt_active_.exchange(false)) {
            CapturedEvent ev{};
            ev.kind = CapturedEventKind::MicPtt;
            ev.timestamp_us = qpc_now_us();
            ev.down = false;
            push_event(ev, true);
        }
        return true;
    }
    if (!down) return false;

    auto emit_hotkey = [&](HotkeyActionKind action, int32_t peer_idx = 0) {
        out_consume = true;
        CapturedEvent ev{};
        ev.kind = CapturedEventKind::HotkeyTrigger;
        ev.timestamp_us = qpc_now_us();
        ev.hotkey_action = action;
        ev.peer_index = peer_idx;
        push_event(ev, true);
    };

    if (match(s.hotkey_cursor_lock)) {
        emit_hotkey(HotkeyActionKind::CursorLock);
        return true;
    }
    if (match(s.hotkey_gaming_mode)) {
        emit_hotkey(HotkeyActionKind::GamingMode);
        return true;
    }
    if (match(s.hotkey_lock_all)) {
        emit_hotkey(HotkeyActionKind::LockAll);
        return true;
    }
    for (size_t i = 0; i < s.peer_hotkeys.size(); ++i) {
        if (match(s.peer_hotkeys[i])) {
            emit_hotkey(HotkeyActionKind::PeerSwitch, static_cast<int32_t>(i));
            return true;
        }
    }
    // Failsafe return to local: Ctrl+Alt+Home (always) or Ctrl+Alt+Esc (while remote capture is active)
    if (!altgr && mods == (MOD_CONTROL | MOD_ALT) &&
        (vk == VK_HOME || (vk == VK_ESCAPE && remote_capture_.load(std::memory_order_acquire)))) {
        emit_hotkey(HotkeyActionKind::PeerSwitch, -1);
        return true;
    }
    return false;
}

LRESULT CALLBACK InputHook::ll_mouse_proc(int code, WPARAM wparam, LPARAM lparam) {
    auto* self = instance_;
    if (code < 0 || !self) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lparam);
    if (ms->dwExtraInfo == kInjectedInputTag) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    // Handle interactive hotkey binding for XButton1/2 (callback dispatched off-hook)
    if (self->binding_active_.load(std::memory_order_acquire) && wparam == WM_XBUTTONDOWN) {
        const WORD xbtn = HIWORD(ms->mouseData);
        const uint32_t vk = (xbtn == XBUTTON2) ? VK_XBUTTON2 : VK_XBUTTON1;
        if (self->binding_active_.exchange(false, std::memory_order_acq_rel)) {
            CapturedEvent bev{};
            bev.kind = CapturedEventKind::HotkeyBindComplete;
            bev.timestamp_us = qpc_now_us();
            bev.bind_accepted = true;
            bev.bind_result = HotkeyBinding{self->current_modifiers(), vk};
            self->push_event(bev, true);
        }
        return 1;
    }

    // Check side mouse buttons against hotkey bindings
    if (wparam == WM_XBUTTONDOWN || wparam == WM_XBUTTONUP) {
        const WORD xbtn = HIWORD(ms->mouseData);
        const uint16_t vk = (xbtn == XBUTTON2) ? VK_XBUTTON2 : VK_XBUTTON1;
        bool consume = false;
        if (self->check_hotkey_match(vk, wparam == WM_XBUTTONDOWN, consume) && consume) {
            return 1;
        }
    }

    const bool capturing = self->remote_capture_.load(std::memory_order_acquire);
    const uint64_t ts = qpc_now_us();

    CapturedEvent ev{};
    ev.timestamp_us = ts;

    switch (wparam) {
    case WM_MOUSEMOVE: {
        if (capturing) {
            return 1; // Unclamped WM_INPUT Raw Input provides remote deltas
        }
        if (self->restore_guard_active_.load(std::memory_order_acquire)) {
            if (ts > self->restore_guard_until_us_.load(std::memory_order_acquire)) {
                self->restore_guard_active_.store(false, std::memory_order_release);
            } else {
                const int32_t tx = self->restore_target_x_.load(std::memory_order_acquire);
                const int32_t ty = self->restore_target_y_.load(std::memory_order_acquire);
                const int32_t px = self->restore_park_x_.load(std::memory_order_acquire);
                const int32_t py = self->restore_park_y_.load(std::memory_order_acquire);
                const bool target_far_from_park =
                    (std::abs(tx - px) > 100 || std::abs(ty - py) > 100);
                const bool pt_near_park =
                    (std::abs(ms->pt.x - px) <= 220 && std::abs(ms->pt.y - py) <= 220);
                const bool pt_far_from_target =
                    (std::abs(ms->pt.x - tx) > 100 || std::abs(ms->pt.y - ty) > 100);
                if (target_far_from_park && pt_near_park && pt_far_from_target) {
                    // Stale in-flight RIT WM_MOUSEMOVE computed from the old park center: swallow & re-pin
                    SetCursorPos(tx, ty);
                    return 1;
                }
                if (!pt_far_from_target) {
                    if (self->restore_good_events_.fetch_add(1, std::memory_order_acq_rel) + 1 >= 2) {
                        self->restore_guard_active_.store(false, std::memory_order_release);
                    }
                }
            }
        }
        ev.kind = CapturedEventKind::MouseMoveLL;
        ev.x = ms->pt.x;
        ev.y = ms->pt.y;
        self->push_event(ev, false);
        break;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP: {
        ev.kind = CapturedEventKind::MouseButton;
        ev.x = ms->pt.x;
        ev.y = ms->pt.y;
        if (wparam == WM_LBUTTONDOWN || wparam == WM_LBUTTONUP) {
            ev.button = 1;
            ev.down = (wparam == WM_LBUTTONDOWN);
        } else if (wparam == WM_RBUTTONDOWN || wparam == WM_RBUTTONUP) {
            ev.button = 2;
            ev.down = (wparam == WM_RBUTTONDOWN);
        } else if (wparam == WM_MBUTTONDOWN || wparam == WM_MBUTTONUP) {
            ev.button = 3;
            ev.down = (wparam == WM_MBUTTONDOWN);
        } else {
            const WORD xbtn = HIWORD(ms->mouseData);
            ev.button = (xbtn == XBUTTON2) ? 5 : 4;
            ev.down = (wparam == WM_XBUTTONDOWN);
        }

        if (!capturing) {
            if (ev.button >= 1 && ev.button < self->local_buttons_down_.size()) {
                self->local_buttons_down_[ev.button].store(ev.down, std::memory_order_relaxed);
            }
            break;
        }

        // If the button was pressed locally before capture started, let its matching UP pass through locally.
        if (!ev.down && ev.button >= 1 && ev.button < self->local_buttons_down_.size() &&
            self->local_buttons_down_[ev.button].load(std::memory_order_relaxed)) {
            self->local_buttons_down_[ev.button].store(false, std::memory_order_relaxed);
            return CallNextHookEx(nullptr, code, wparam, lparam);
        }

        self->push_event(ev, !ev.down);
        return 1;
    }
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        if (!capturing) break;
        ev.kind = CapturedEventKind::MouseWheel;
        ev.horizontal = (wparam == WM_MOUSEHWHEEL);
        ev.wheel_delta = static_cast<int16_t>(HIWORD(ms->mouseData)); // Preserves sub-120 smooth deltas
        self->push_event(ev, false);
        return 1;
    }
    default:
        break;
    }

    return CallNextHookEx(nullptr, code, wparam, lparam);
}

LRESULT CALLBACK InputHook::ll_key_proc(int code, WPARAM wparam, LPARAM lparam) {
    auto* self = instance_;
    if (code < 0 || !self) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
    if (kb->dwExtraInfo == kInjectedInputTag) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    const bool down = (wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN);
    const bool extended = (kb->flags & LLKHF_EXTENDED) != 0;
    const uint16_t vk = static_cast<uint16_t>(kb->vkCode);

    const bool is_mod = (vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_CONTROL ||
                         vk == VK_LMENU || vk == VK_RMENU || vk == VK_MENU ||
                         vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_SHIFT ||
                         vk == VK_LWIN || vk == VK_RWIN);

    if (vk == VK_LCONTROL) self->l_ctrl_.store(down, std::memory_order_relaxed);
    else if (vk == VK_RCONTROL) self->r_ctrl_.store(down, std::memory_order_relaxed);
    else if (vk == VK_CONTROL) (extended ? self->r_ctrl_ : self->l_ctrl_).store(down, std::memory_order_relaxed);
    else if (vk == VK_LMENU) self->l_alt_.store(down, std::memory_order_relaxed);
    else if (vk == VK_RMENU) self->r_alt_.store(down, std::memory_order_relaxed);
    else if (vk == VK_MENU) (extended ? self->r_alt_ : self->l_alt_).store(down, std::memory_order_relaxed);
    else if (vk == VK_LSHIFT) self->l_shift_.store(down, std::memory_order_relaxed);
    else if (vk == VK_RSHIFT) self->r_shift_.store(down, std::memory_order_relaxed);
    else if (vk == VK_SHIFT) self->l_shift_.store(down, std::memory_order_relaxed);
    else if (vk == VK_LWIN) self->l_win_.store(down, std::memory_order_relaxed);
    else if (vk == VK_RWIN) self->r_win_.store(down, std::memory_order_relaxed);

    // Interactive hotkey binding mode (dispatched off-hook)
    if (self->binding_active_.load(std::memory_order_acquire) && down && !is_mod) {
        const bool accepted = (vk != VK_ESCAPE);
        if (self->binding_active_.exchange(false, std::memory_order_acq_rel)) {
            CapturedEvent bev{};
            bev.kind = CapturedEventKind::HotkeyBindComplete;
            bev.timestamp_us = qpc_now_us();
            bev.bind_accepted = accepted;
            bev.bind_result = HotkeyBinding{self->current_modifiers(), accepted ? vk : 0u};
            self->push_event(bev, true);
        }
        return 1;
    }

    const bool capturing = self->remote_capture_.load(std::memory_order_acquire);

    bool consume = false;
    if (self->check_hotkey_match(vk, down, consume) && consume) {
        return 1;
    }

    if (!capturing) {
        if (vk < self->local_keys_down_.size()) {
            self->local_keys_down_[vk].store(down, std::memory_order_relaxed);
        }
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    // If key was pressed locally before remote capture engaged, let matching UP pass through locally
    if (!down && vk < self->local_keys_down_.size() &&
        self->local_keys_down_[vk].load(std::memory_order_relaxed)) {
        self->local_keys_down_[vk].store(false, std::memory_order_relaxed);
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    CapturedEvent ev{};
    ev.kind = CapturedEventKind::Key;
    ev.timestamp_us = qpc_now_us();
    ev.vk_code = vk;
    if (vk == VK_PACKET) {
        ev.unicode_char = static_cast<uint32_t>(kb->scanCode);
        ev.scan_code = 0;
    } else {
        ev.scan_code = static_cast<uint16_t>(kb->scanCode);
        ev.unicode_char = 0;
    }
    ev.down = down;
    ev.extended = extended;
    self->push_event(ev, !down);
    return 1;
}

LRESULT CALLBACK InputHook::raw_wnd_proc(void* hwnd_ptr, unsigned int msg, uintptr_t wparam, intptr_t lparam) {
    HWND hwnd = static_cast<HWND>(hwnd_ptr);
    auto* self = instance_;

    if (msg == WM_INPUT && self) {
        if (self->reset_raw_tracking_.exchange(false, std::memory_order_acq_rel)) {
            self->hid_dx_ = 0.0f;
            self->hid_dy_ = 0.0f;
            self->hid_fingers_ = 0;
            self->hid_has_prev_xy_ = false;
            self->raw_abs_valid_ = false;
        }

        UINT sz = 0;
        GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, nullptr, &sz, sizeof(RAWINPUTHEADER));
        if (sz > 0 && sz <= 1024) {
            uint8_t buf[1024]{};
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, buf, &sz, sizeof(RAWINPUTHEADER)) == sz) {
                const auto* raw = reinterpret_cast<const RAWINPUT*>(buf);
                if (raw->header.dwType == RIM_TYPEMOUSE) {
                    const RAWMOUSE& rm = raw->data.mouse;
                    if (raw->header.hDevice != nullptr && rm.ulExtraInformation != kInjectedInputTag) {
                        int32_t rel_dx = 0;
                        int32_t rel_dy = 0;
                        bool emit_delta = false;

                        if ((rm.usFlags & MOUSE_MOVE_ABSOLUTE) != 0) {
                            const bool vdesk = (rm.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
                            const int w = std::max(1, GetSystemMetrics(vdesk ? SM_CXVIRTUALSCREEN : SM_CXSCREEN));
                            const int h = std::max(1, GetSystemMetrics(vdesk ? SM_CYVIRTUALSCREEN : SM_CYSCREEN));
                            const int32_t px = static_cast<int32_t>(std::llround(
                                (static_cast<double>(rm.lLastX) * static_cast<double>(w - 1)) / 65535.0));
                            const int32_t py = static_cast<int32_t>(std::llround(
                                (static_cast<double>(rm.lLastY) * static_cast<double>(h - 1)) / 65535.0));
                            if (self->raw_abs_valid_) {
                                rel_dx = px - self->raw_abs_last_x_;
                                rel_dy = py - self->raw_abs_last_y_;
                                emit_delta = (rel_dx != 0 || rel_dy != 0);
                            }
                            self->raw_abs_last_x_ = px;
                            self->raw_abs_last_y_ = py;
                            self->raw_abs_valid_ = true;
                        } else {
                            self->raw_abs_valid_ = false;
                            rel_dx = rm.lLastX;
                            rel_dy = rm.lLastY;
                            emit_delta = (rel_dx != 0 || rel_dy != 0);
                        }

                        if (emit_delta) {
                            CapturedEvent ev{};
                            ev.kind = CapturedEventKind::MouseRawDelta;
                            ev.timestamp_us = qpc_now_us();
                            ev.dx = rel_dx;
                            ev.dy = rel_dy;
                            self->push_event(ev, false);
                        }
                    }
                } else if (raw->header.dwType == RIM_TYPEHID &&
                           raw->header.hDevice != nullptr &&
                           self->settings_.touchpad_gestures_enabled &&
                           self->remote_capture_.load(std::memory_order_acquire)) {
                    const auto& hid = raw->data.hid;
                    const size_t min_hdr = offsetof(RAWINPUT, data) + offsetof(RAWHID, bRawData);
                    if (sz >= min_hdr &&
                        hid.dwSizeHid >= 8 &&
                        hid.dwCount >= 1 &&
                        static_cast<size_t>(hid.dwSizeHid) * static_cast<size_t>(hid.dwCount) <= (sz - min_hdr)) {

                        if (self->hid_last_dev_ != raw->header.hDevice) {
                            self->hid_last_dev_ = raw->header.hDevice;
                            self->hid_preparsed_.clear();
                            UINT ppd_sz = 0;
                            if (GetRawInputDeviceInfoW(raw->header.hDevice, RIDI_PREPARSEDDATA, nullptr, &ppd_sz) == 0 &&
                                ppd_sz > 0 && ppd_sz <= 65536) {
                                self->hid_preparsed_.resize(ppd_sz);
                                if (GetRawInputDeviceInfoW(raw->header.hDevice, RIDI_PREPARSEDDATA,
                                                           self->hid_preparsed_.data(), &ppd_sz) == static_cast<UINT>(-1)) {
                                    self->hid_preparsed_.clear();
                                }
                            }
                        }

                        bool parsed_via_hidp = false;
                        if (!self->hid_preparsed_.empty()) {
                            auto* ppd = reinterpret_cast<PHIDP_PREPARSED_DATA>(self->hid_preparsed_.data());
                            HIDP_CAPS caps{};
                            if (HidP_GetCaps(ppd, &caps) == HIDP_STATUS_SUCCESS &&
                                caps.InputReportByteLength > 0 &&
                                hid.dwSizeHid >= caps.InputReportByteLength) {
                                const PCHAR report = reinterpret_cast<PCHAR>(const_cast<BYTE*>(hid.bRawData));
                                const ULONG report_len = hid.dwSizeHid;
                                ULONG contact_cnt_val = 0;
                                if (HidP_GetUsageValue(HidP_Input, 0x0D, 0, 0x54, &contact_cnt_val,
                                                       ppd, report, report_len) == HIDP_STATUS_SUCCESS) {
                                    parsed_via_hidp = true;
                                    if (contact_cnt_val >= 3 && contact_cnt_val <= 5) {
                                        ULONG x_val = 0;
                                        ULONG y_val = 0;
                                        bool got_xy =
                                            (HidP_GetUsageValue(HidP_Input, 0x01, 1, 0x30, &x_val,
                                                                ppd, report, report_len) == HIDP_STATUS_SUCCESS &&
                                             HidP_GetUsageValue(HidP_Input, 0x01, 1, 0x31, &y_val,
                                                                ppd, report, report_len) == HIDP_STATUS_SUCCESS);
                                        if (!got_xy) {
                                            got_xy =
                                                (HidP_GetUsageValue(HidP_Input, 0x01, 0, 0x30, &x_val,
                                                                    ppd, report, report_len) == HIDP_STATUS_SUCCESS &&
                                                 HidP_GetUsageValue(HidP_Input, 0x01, 0, 0x31, &y_val,
                                                                    ppd, report, report_len) == HIDP_STATUS_SUCCESS);
                                        }
                                        if (got_xy) {
                                            const int32_t cur_x = static_cast<int32_t>(x_val);
                                            const int32_t cur_y = static_cast<int32_t>(y_val);
                                            if (self->hid_has_prev_xy_ &&
                                                self->hid_fingers_ == static_cast<int>(contact_cnt_val)) {
                                                self->hid_dx_ += static_cast<float>(cur_x - self->hid_prev_x_) * 0.1f;
                                                self->hid_dy_ += static_cast<float>(cur_y - self->hid_prev_y_) * 0.1f;
                                            }
                                            self->hid_prev_x_ = cur_x;
                                            self->hid_prev_y_ = cur_y;
                                            self->hid_has_prev_xy_ = true;
                                            self->hid_fingers_ = static_cast<int>(contact_cnt_val);
                                        }
                                    } else {
                                        self->hid_dx_ = 0.0f;
                                        self->hid_dy_ = 0.0f;
                                        self->hid_fingers_ = 0;
                                        self->hid_has_prev_xy_ = false;
                                    }
                                }
                            }
                        }

                        if (!parsed_via_hidp) {
                            const uint8_t contact_cnt = hid.bRawData[1] & 0x0F;
                            if (contact_cnt >= 3 && contact_cnt <= 5) {
                                const int16_t raw_x = static_cast<int16_t>(hid.bRawData[2] | (hid.bRawData[3] << 8));
                                const int16_t raw_y = static_cast<int16_t>(hid.bRawData[4] | (hid.bRawData[5] << 8));
                                self->hid_fingers_ = contact_cnt;
                                self->hid_dx_ += static_cast<float>(raw_x) * 0.02f;
                                self->hid_dy_ += static_cast<float>(raw_y) * 0.02f;
                            } else {
                                self->hid_dx_ = 0.0f;
                                self->hid_dy_ = 0.0f;
                                self->hid_fingers_ = 0;
                            }
                        }

                        if (self->hid_fingers_ >= 3) {
                            const uint64_t now = qpc_now_us();
                            TouchpadGestureType g{};
                            if ((now - self->hid_last_gesture_us_ > 450'000ULL) &&
                                classify_touchpad_swipe(self->hid_fingers_, self->hid_dx_, self->hid_dy_, g)) {
                                self->hid_last_gesture_us_ = now;
                                self->hid_dx_ = 0.0f;
                                self->hid_dy_ = 0.0f;
                                self->hid_fingers_ = 0;
                                self->hid_has_prev_xy_ = false;
                                CapturedEvent gev{};
                                gev.kind = CapturedEventKind::TouchpadGesture;
                                gev.timestamp_us = now;
                                gev.gesture = g;
                                self->push_event(gev, false);
                            }
                        }
                    }
                }
            }
        }
    }
    return DefWindowProcW(hwnd, msg, wparam, static_cast<LPARAM>(lparam));
}

void InputHook::hook_thread_proc() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    hook_thread_id_ = GetCurrentThreadId();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = reinterpret_cast<WNDPROC>(raw_wnd_proc);
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DeskLinkRawInputWnd";
    RegisterClassExW(&wc);

    HWND raw_hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    raw_hwnd_.store(raw_hwnd, std::memory_order_release);
    if (raw_hwnd) {
        RAWINPUTDEVICE rids[2]{};
        // Mouse Raw Input
        rids[0].usUsagePage = 0x01;
        rids[0].usUsage = 0x02;
        rids[0].dwFlags = RIDEV_INPUTSINK;
        rids[0].hwndTarget = raw_hwnd;
        // Precision Touchpad HID Raw Input
        rids[1].usUsagePage = 0x0D;
        rids[1].usUsage = 0x05;
        rids[1].dwFlags = RIDEV_INPUTSINK;
        rids[1].hwndTarget = raw_hwnd;
        RegisterRawInputDevices(rids, 2, sizeof(RAWINPUTDEVICE));
    }

    HHOOK mouse_hook = SetWindowsHookExW(WH_MOUSE_LL, reinterpret_cast<HOOKPROC>(ll_mouse_proc), nullptr, 0);
    HHOOK key_hook = SetWindowsHookExW(WH_KEYBOARD_LL, reinterpret_cast<HOOKPROC>(ll_key_proc), nullptr, 0);

    MSG msg{};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    const bool ok = (mouse_hook != nullptr && key_hook != nullptr);
    if (!ok) {
        log_error("InputHook: failed to install global hooks");
    }

    hooks_ready_ok_.store(ok, std::memory_order_release);
    if (ready_event_) {
        SetEvent(static_cast<HANDLE>(ready_event_));
    }

    if (ok) {
        while (running_ && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    raw_hwnd_.store(nullptr, std::memory_order_release);
    if (mouse_hook) UnhookWindowsHookEx(mouse_hook);
    if (key_hook) UnhookWindowsHookEx(key_hook);
    if (raw_hwnd) DestroyWindow(raw_hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

void InputHook::dispatch_thread_proc() {
    TimePeriodGuard timer_res(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    bool has_last_ll = false;

    int32_t pending_dx = 0, pending_dy = 0;
    int32_t pending_raw_dx = 0, pending_raw_dy = 0;
    int32_t latest_x = 0, latest_y = 0;
    bool has_pending_move = false;
    bool has_pending_raw = false;
    uint64_t coalesce_start_us = 0;
    uint64_t last_flush_us = 0;

    auto flush_moves = [&]() {
        const uint64_t now = qpc_now_us();
        if (has_pending_move && callbacks_.on_mouse_move) {
            callbacks_.on_mouse_move(latest_x, latest_y, pending_dx, pending_dy, now);
            pending_dx = 0;
            pending_dy = 0;
            has_pending_move = false;
        }
        if (has_pending_raw && callbacks_.on_mouse_raw_delta) {
            callbacks_.on_mouse_raw_delta(pending_raw_dx, pending_raw_dy, now);
            pending_raw_dx = 0;
            pending_raw_dy = 0;
            has_pending_raw = false;
        }
        last_flush_us = now;
    };

    while (running_) {
        uint32_t coalesce_us = 1000;
        {
            std::lock_guard<std::mutex> lock(settings_mutex_);
            coalesce_us = settings_.mouse_coalesce_us;
        }

        const DWORD wait_ms = (has_pending_move || has_pending_raw) ? 1 : 20;
        WaitForSingleObject(static_cast<HANDLE>(wake_event_), wait_ms);

        CapturedEvent ev;
        while (queue_.pop(ev)) {
            if (reset_ll_tracking_.exchange(false, std::memory_order_acq_rel)) {
                has_last_ll = false;
                pending_dx = 0;
                pending_dy = 0;
                has_pending_move = false;
                pending_raw_dx = 0;
                pending_raw_dy = 0;
                has_pending_raw = false;
            }
            switch (ev.kind) {
            case CapturedEventKind::MouseMoveLL: {
                if (remote_capture_.load(std::memory_order_acquire)) {
                    break;
                }
                latest_x = ev.x;
                latest_y = ev.y;
                has_last_ll = true;
                break;
            }
            case CapturedEventKind::MouseRawDelta: {
                const uint64_t now_us = ev.timestamp_us;
                if (remote_capture_.load(std::memory_order_acquire)) {
                    pending_raw_dx += ev.dx;
                    pending_raw_dy += ev.dy;
                    if (!has_pending_raw) {
                        has_pending_raw = true;
                        coalesce_start_us = now_us;
                    }
                } else {
                    if (!has_last_ll) {
                        POINT pt{};
                        if (GetCursorPos(&pt)) {
                            latest_x = pt.x;
                            latest_y = pt.y;
                            has_last_ll = true;
                        }
                    }
                    pending_dx += ev.dx;
                    pending_dy += ev.dy;
                    if (!has_pending_move) {
                        has_pending_move = true;
                        coalesce_start_us = now_us;
                    }
                }
                if (coalesce_us == 0 || (now_us >= last_flush_us && (now_us - last_flush_us) >= coalesce_us)) {
                    flush_moves();
                }
                break;
            }
            case CapturedEventKind::MouseButton:
                flush_moves();
                if (callbacks_.on_mouse_button) {
                    callbacks_.on_mouse_button(ev.button, ev.down, ev.x, ev.y);
                }
                break;
            case CapturedEventKind::MouseWheel:
                flush_moves();
                if (callbacks_.on_mouse_wheel) {
                    callbacks_.on_mouse_wheel(ev.horizontal, ev.wheel_delta);
                }
                break;
            case CapturedEventKind::Key:
                flush_moves();
                if (callbacks_.on_key_msg) {
                    KeyEventMsg msg;
                    msg.vk_code = ev.vk_code;
                    msg.scan_code = ev.scan_code;
                    msg.down = ev.down;
                    msg.extended = ev.extended;
                    msg.unicode_char = ev.unicode_char;
                    callbacks_.on_key_msg(msg);
                } else if (callbacks_.on_key) {
                    callbacks_.on_key(ev.vk_code, ev.scan_code, ev.down, ev.extended);
                }
                break;
            case CapturedEventKind::TouchpadGesture:
                flush_moves();
                if (callbacks_.on_touchpad_gesture) {
                    callbacks_.on_touchpad_gesture(ev.gesture);
                }
                break;
            case CapturedEventKind::HotkeyTrigger:
                flush_moves();
                switch (ev.hotkey_action) {
                case HotkeyActionKind::CursorLock:
                    if (callbacks_.on_toggle_cursor_lock) callbacks_.on_toggle_cursor_lock();
                    break;
                case HotkeyActionKind::GamingMode:
                    if (callbacks_.on_toggle_gaming_mode) callbacks_.on_toggle_gaming_mode();
                    break;
                case HotkeyActionKind::LockAll:
                    if (callbacks_.on_lock_all_hotkey) callbacks_.on_lock_all_hotkey();
                    break;
                case HotkeyActionKind::PeerSwitch:
                    if (callbacks_.on_peer_hotkey) callbacks_.on_peer_hotkey(ev.peer_index);
                    break;
                case HotkeyActionKind::None:
                    break;
                }
                break;
            case CapturedEventKind::MicPtt:
                if (callbacks_.on_mic_ptt) {
                    callbacks_.on_mic_ptt(ev.down);
                }
                break;
            case CapturedEventKind::HotkeyBindComplete: {
                HotkeyCaptureCallback cb;
                {
                    std::lock_guard<std::mutex> lock(bind_mutex_);
                    cb = std::move(bind_cb_);
                }
                if (cb) {
                    cb(ev.bind_accepted, ev.bind_result);
                }
                break;
            }
            }
        }

        if ((has_pending_move || has_pending_raw) &&
            (coalesce_us == 0 || (qpc_now_us() - coalesce_start_us >= coalesce_us))) {
            flush_moves();
        }
    }
}

} // namespace desklink
