#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include "input/input_hook.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <chrono>
#include <cstring>

namespace desklink {

InputHook* InputHook::instance_ = nullptr;

InputHook::~InputHook() {
    stop();
}

bool InputHook::start(const InputSettings& settings, InputHookCallbacks callbacks) {
    stop();
    settings_ = settings;
    callbacks_ = std::move(callbacks);
    instance_ = this;
    queue_.clear();

    wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    running_ = true;

    dispatch_thread_ = std::thread(&InputHook::dispatch_thread_proc, this);
    hook_thread_ = std::thread(&InputHook::hook_thread_proc, this);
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
    if (wake_event_) {
        CloseHandle(static_cast<HANDLE>(wake_event_));
        wake_event_ = nullptr;
    }
    hook_thread_id_ = 0;
    if (instance_ == this) instance_ = nullptr;
}

void InputHook::update_settings(const InputSettings& settings) {
    std::lock_guard<std::mutex> lock(settings_mutex_);
    settings_ = settings;
}

void InputHook::set_remote_capture(bool active, int32_t anchor_x, int32_t anchor_y) {
    anchor_x_.store(anchor_x, std::memory_order_relaxed);
    anchor_y_.store(anchor_y, std::memory_order_relaxed);
    reset_ll_tracking_.store(true, std::memory_order_release);
    remote_capture_.store(active, std::memory_order_release);
}

bool InputHook::check_hotkey_match(uint16_t vk, bool down, bool& out_consume) {
    out_consume = false;
    uint32_t mods = 0;
    if (mod_alt_.load(std::memory_order_relaxed)) mods |= MOD_ALT;
    if (mod_ctrl_.load(std::memory_order_relaxed)) mods |= MOD_CONTROL;
    if (mod_shift_.load(std::memory_order_relaxed)) mods |= MOD_SHIFT;
    if (mod_win_.load(std::memory_order_relaxed)) mods |= MOD_WIN;

    InputSettings s;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        s = settings_;
    }

    auto match = [&](const HotkeyBinding& hb) -> bool {
        return hb.vk_code != 0 && hb.vk_code == vk && hb.modifiers == mods;
    };

    if (match(s.hotkey_mic_ptt)) {
        if (down && !ptt_active_.exchange(true)) {
            if (callbacks_.on_mic_ptt) callbacks_.on_mic_ptt(true);
        } else if (!down && ptt_active_.exchange(false)) {
            if (callbacks_.on_mic_ptt) callbacks_.on_mic_ptt(false);
        }
        return true;
    }
    if (!down) return false;

    if (match(s.hotkey_cursor_lock)) {
        out_consume = true;
        if (callbacks_.on_toggle_cursor_lock) callbacks_.on_toggle_cursor_lock();
        return true;
    }
    if (match(s.hotkey_gaming_mode)) {
        out_consume = true;
        if (callbacks_.on_toggle_gaming_mode) callbacks_.on_toggle_gaming_mode();
        return true;
    }
    if (match(s.hotkey_lock_all)) {
        out_consume = true;
        if (callbacks_.on_lock_all_hotkey) callbacks_.on_lock_all_hotkey();
        return true;
    }
    for (size_t i = 0; i < s.peer_hotkeys.size(); ++i) {
        if (match(s.peer_hotkeys[i])) {
            out_consume = true;
            if (callbacks_.on_peer_hotkey) callbacks_.on_peer_hotkey(static_cast<int>(i));
            return true;
        }
    }
    // Failsafe return to local: Ctrl+Alt+Home
    if (mods == (MOD_CONTROL | MOD_ALT) && vk == VK_HOME) {
        out_consume = true;
        if (callbacks_.on_peer_hotkey) callbacks_.on_peer_hotkey(-1);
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

    const bool capturing = self->remote_capture_.load(std::memory_order_acquire);
    const uint64_t ts = qpc_now_us();

    CapturedEvent ev{};
    ev.timestamp_us = ts;

    switch (wparam) {
    case WM_MOUSEMOVE: {
        if (capturing) {
            return 1; // Raw Input (WM_INPUT) handles unclamped remote deltas
        }
        ev.kind = CapturedEventKind::MouseMoveLL;
        ev.x = ms->pt.x;
        ev.y = ms->pt.y;
        self->queue_.push(ev);
        SetEvent(static_cast<HANDLE>(self->wake_event_));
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
        if (!capturing) break;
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
        self->queue_.push(ev);
        SetEvent(static_cast<HANDLE>(self->wake_event_));
        return 1;
    }
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        if (!capturing) break;
        ev.kind = CapturedEventKind::MouseWheel;
        ev.horizontal = (wparam == WM_MOUSEHWHEEL);
        ev.wheel_delta = static_cast<int16_t>(HIWORD(ms->mouseData));
        self->queue_.push(ev);
        SetEvent(static_cast<HANDLE>(self->wake_event_));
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
    const uint16_t vk = static_cast<uint16_t>(kb->vkCode);

    if (vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_CONTROL) self->mod_ctrl_.store(down, std::memory_order_relaxed);
    if (vk == VK_LMENU || vk == VK_RMENU || vk == VK_MENU) self->mod_alt_.store(down, std::memory_order_relaxed);
    if (vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_SHIFT) self->mod_shift_.store(down, std::memory_order_relaxed);
    if (vk == VK_LWIN || vk == VK_RWIN) self->mod_win_.store(down, std::memory_order_relaxed);

    const bool capturing = self->remote_capture_.load(std::memory_order_acquire);

    // Check hotkeys directly; only swallow if matched and consumed
    bool consume = false;
    if (self->check_hotkey_match(vk, down, consume) && consume) {
        return 1;
    }

    if (!capturing) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    CapturedEvent ev{};
    ev.kind = CapturedEventKind::Key;
    ev.timestamp_us = qpc_now_us();
    ev.vk_code = vk;
    ev.scan_code = static_cast<uint16_t>(kb->scanCode);
    ev.down = down;
    ev.extended = (kb->flags & LLKHF_EXTENDED) != 0;
    self->queue_.push(ev);
    SetEvent(static_cast<HANDLE>(self->wake_event_));
    return 1;
}

LRESULT CALLBACK InputHook::raw_wnd_proc(void* hwnd_ptr, unsigned int msg, uintptr_t wparam, intptr_t lparam) {
    HWND hwnd = static_cast<HWND>(hwnd_ptr);
    auto* self = instance_;
    if (msg == WM_INPUT && self) {
        UINT sz = 0;
        GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, nullptr, &sz, sizeof(RAWINPUTHEADER));
        if (sz > 0 && sz <= 256) {
            uint8_t buf[256]{};
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, buf, &sz, sizeof(RAWINPUTHEADER)) == sz) {
                const auto* raw = reinterpret_cast<const RAWINPUT*>(buf);
                if (raw->header.dwType == RIM_TYPEMOUSE) {
                    const RAWMOUSE& rm = raw->data.mouse;
                    // Ignore absolute synthesized mouse inputs or zero deltas
                    if ((rm.usFlags & MOUSE_MOVE_ABSOLUTE) == 0 && (rm.lLastX != 0 || rm.lLastY != 0)) {
                        CapturedEvent ev{};
                        ev.kind = CapturedEventKind::MouseRawDelta;
                        ev.timestamp_us = qpc_now_us();
                        ev.dx = rm.lLastX;
                        ev.dy = rm.lLastY;
                        self->queue_.push(ev);
                        SetEvent(static_cast<HANDLE>(self->wake_event_));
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
    if (raw_hwnd) {
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = 0x01; // Generic Desktop
        rid.usUsage = 0x02;     // Mouse
        rid.dwFlags = RIDEV_INPUTSINK;
        rid.hwndTarget = raw_hwnd;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
    }

    HHOOK mouse_hook = SetWindowsHookExW(WH_MOUSE_LL, reinterpret_cast<HOOKPROC>(ll_mouse_proc), nullptr, 0);
    HHOOK key_hook = SetWindowsHookExW(WH_KEYBOARD_LL, reinterpret_cast<HOOKPROC>(ll_key_proc), nullptr, 0);

    if (!mouse_hook || !key_hook) {
        log_error("InputHook: failed to install global hooks");
    }

    MSG msg{};
    while (running_ && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (mouse_hook) UnhookWindowsHookEx(mouse_hook);
    if (key_hook) UnhookWindowsHookEx(key_hook);
    if (raw_hwnd) DestroyWindow(raw_hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

void InputHook::dispatch_thread_proc() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    bool has_last_ll = false;

    int32_t pending_dx = 0, pending_dy = 0;
    int32_t pending_raw_dx = 0, pending_raw_dy = 0;
    int32_t latest_x = 0, latest_y = 0;
    bool has_pending_move = false;
    bool has_pending_raw = false;
    uint64_t coalesce_start_us = 0;

    auto flush_moves = [&]() {
        if (has_pending_move && callbacks_.on_mouse_move) {
            callbacks_.on_mouse_move(latest_x, latest_y, pending_dx, pending_dy, qpc_now_us());
            pending_dx = 0;
            pending_dy = 0;
            has_pending_move = false;
        }
        if (has_pending_raw && callbacks_.on_mouse_raw_delta) {
            callbacks_.on_mouse_raw_delta(pending_raw_dx, pending_raw_dy, qpc_now_us());
            pending_raw_dx = 0;
            pending_raw_dy = 0;
            has_pending_raw = false;
        }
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
                if (remote_capture_.load(std::memory_order_acquire)) {
                    pending_raw_dx += ev.dx;
                    pending_raw_dy += ev.dy;
                    if (!has_pending_raw) {
                        has_pending_raw = true;
                        coalesce_start_us = ev.timestamp_us;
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
                        coalesce_start_us = ev.timestamp_us;
                    }
                }
                if (coalesce_us == 0) {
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
                if (callbacks_.on_key) {
                    callbacks_.on_key(ev.vk_code, ev.scan_code, ev.down, ev.extended);
                }
                break;
            }
        }

        if ((has_pending_move || has_pending_raw) &&
            (coalesce_us == 0 || (qpc_now_us() - coalesce_start_us >= coalesce_us))) {
            flush_moves();
        }
    }
}

} // namespace desklink
