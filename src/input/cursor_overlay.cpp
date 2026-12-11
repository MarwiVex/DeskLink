#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellscalingapi.h>

#include "input/cursor_overlay.h"
#include "common/logger.h"
#include "common/types.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace desklink {

CursorOverlay* CursorOverlay::instance_ = nullptr;

namespace {
constexpr UINT WM_SHOW_HALO = WM_APP + 42;
constexpr UINT WM_CAPTURE_BEGIN = WM_APP + 43;
constexpr UINT WM_CAPTURE_END = WM_APP + 44;
constexpr UINT WM_PARK_CORNER = WM_APP + 45;
constexpr UINT WM_ARM_VERIFY = WM_APP + 46;
constexpr UINT_PTR kVerifyTimerId = 77;
constexpr int kBaseHaloSize = 96;

void move_cursor_injected(int32_t target_x, int32_t target_y) {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    const int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
    const int px = std::clamp(target_x, vx, vx + vw - 1);
    const int py = std::clamp(target_y, vy, vy + vh - 1);

    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = static_cast<LONG>(std::llround((static_cast<double>(px - vx) * 65535.0) / std::max(1, vw - 1)));
    in.mi.dy = static_cast<LONG>(std::llround((static_cast<double>(py - vy) * 65535.0) / std::max(1, vh - 1)));
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    in.mi.dwExtraInfo = kInjectedInputTag;
    SendInput(1, &in, sizeof(INPUT));
}

int get_halo_size_for_point(int32_t x, int32_t y) {
    POINT pt{x, y};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    UINT dpi_x = 96;
    UINT dpi_y = 96;
    if (mon && SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y)) && dpi_x > 0) {
        return std::clamp(static_cast<int>(std::lround(static_cast<double>(kBaseHaloSize) * static_cast<double>(dpi_x) / 96.0)), 64, 384);
    }
    return kBaseHaloSize;
}
} // namespace

CursorOverlay::~CursorOverlay() {
    stop();
}

bool CursorOverlay::start() {
    stop();
    instance_ = this;
    ready_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ready_event_) {
        instance_ = nullptr;
        return false;
    }
    ready_ok_.store(false, std::memory_order_release);
    running_ = true;
    worker_ = std::thread(&CursorOverlay::thread_proc, this);

    const DWORD wait_res = WaitForSingleObject(static_cast<HANDLE>(ready_event_), 3000);
    const bool ok = (wait_res == WAIT_OBJECT_0) && ready_ok_.load(std::memory_order_acquire);
    if (!ok) {
        stop();
        return false;
    }
    CloseHandle(static_cast<HANDLE>(ready_event_));
    ready_event_ = nullptr;
    return true;
}

void CursorOverlay::stop() {
    running_ = false;
    if (capture_active_.load(std::memory_order_acquire)) {
        ClipCursor(nullptr);
    }
    if (thread_id_ != 0) {
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (ready_event_) {
        CloseHandle(static_cast<HANDLE>(ready_event_));
        ready_event_ = nullptr;
    }
    halo_hwnd_ = nullptr;
    capture_hwnd_ = nullptr;
    thread_id_ = 0;
    if (instance_ == this) instance_ = nullptr;
}

void CursorOverlay::show_halo(int32_t x, int32_t y) {
    if (halo_hwnd_) {
        PostMessageW(static_cast<HWND>(halo_hwnd_), WM_SHOW_HALO,
                     static_cast<WPARAM>(static_cast<intptr_t>(x)),
                     static_cast<LPARAM>(static_cast<intptr_t>(y)));
    }
}

void CursorOverlay::begin_cursor_capture(int32_t park_x, int32_t park_y, bool has_park_pos) {
    has_custom_park_.store(has_park_pos, std::memory_order_release);
    if (has_park_pos) {
        park_x_.store(park_x, std::memory_order_release);
        park_y_.store(park_y, std::memory_order_release);
    }
    capture_active_.store(true, std::memory_order_release);
    if (capture_hwnd_) {
        PostMessageW(static_cast<HWND>(capture_hwnd_), WM_CAPTURE_BEGIN, 0, 0);
    }
}

void CursorOverlay::park_position(int32_t& out_x, int32_t& out_y) const {
    out_x = park_x_.load(std::memory_order_acquire);
    out_y = park_y_.load(std::memory_order_acquire);
}

void CursorOverlay::end_cursor_capture(int32_t restore_x, int32_t restore_y, bool restore_pos) {
    restore_x_.store(restore_x, std::memory_order_release);
    restore_y_.store(restore_y, std::memory_order_release);
    capture_active_.store(false, std::memory_order_release);
    if (capture_hwnd_) {
        DWORD_PTR res = 0;
        if (!SendMessageTimeoutW(static_cast<HWND>(capture_hwnd_), WM_CAPTURE_END,
                                 restore_pos ? 1 : 0, 0,
                                 SMTO_ABORTIFHUNG | SMTO_BLOCK, 80, &res)) {
            PostMessageW(static_cast<HWND>(capture_hwnd_), WM_CAPTURE_END,
                         restore_pos ? 1 : 0, 0);
        }
    }
}

void CursorOverlay::place_cursor(int32_t x, int32_t y) {
    restore_x_.store(x, std::memory_order_release);
    restore_y_.store(y, std::memory_order_release);
    // Synchronous: with the hook no longer capturing, nothing can swallow this move.
    SetCursorPos(x, y);
    if (capture_hwnd_) {
        // Arm the safety-net verifier on the overlay thread
        PostMessageW(static_cast<HWND>(capture_hwnd_), WM_ARM_VERIFY, 0, 0);
    }
}

void CursorOverlay::park_cursor_offscreen() {
    if (capture_hwnd_) {
        PostMessageW(static_cast<HWND>(capture_hwnd_), WM_PARK_CORNER, 0, 0);
    }
}

LRESULT CALLBACK CursorOverlay::capture_wnd_proc(void* hwnd_ptr, unsigned int msg, uintptr_t wparam, intptr_t lparam) {
    HWND hwnd = static_cast<HWND>(hwnd_ptr);
    auto* self = instance_;

    if (msg == WM_SETCURSOR && self && self->capture_active_.load(std::memory_order_acquire)) {
        SetCursor(nullptr);
        return TRUE;
    }

    if (msg == WM_CAPTURE_BEGIN) {
        // END is delivered with SendMessage (overtakes queued posts). A stale BEGIN that arrives after
        // the capture was already ended must NOT re-park/clip the cursor at the primary monitor center.
        if (!self || !self->capture_active_.load(std::memory_order_acquire)) {
            return 0;
        }
        int cx = 0;
        int cy = 0;
        if (self->has_custom_park_.load(std::memory_order_acquire)) {
            cx = self->park_x_.load(std::memory_order_acquire);
            cy = self->park_y_.load(std::memory_order_acquire);
        } else {
            cx = GetSystemMetrics(SM_CXSCREEN) / 2;
            cy = GetSystemMetrics(SM_CYSCREEN) / 2;
            self->park_x_.store(cx, std::memory_order_release);
            self->park_y_.store(cy, std::memory_order_release);
        }
        KillTimer(hwnd, kVerifyTimerId);
        SetWindowPos(hwnd, HWND_TOPMOST, cx, cy, 1, 1, SWP_SHOWWINDOW | SWP_NOACTIVATE);
        SetLayeredWindowAttributes(hwnd, 0, 1, LWA_ALPHA); // 1/255 alpha so Windows honors WM_SETCURSOR cleanly
        RECT rc{cx, cy, cx + 1, cy + 1};
        move_cursor_injected(cx, cy);
        ClipCursor(&rc);
        SetCursor(nullptr);
        return 0;
    }

    if (msg == WM_CAPTURE_END) {
        ClipCursor(nullptr);
        ShowWindow(hwnd, SW_HIDE);
        if (wparam != 0 && self) {
            // Legacy path (restore requested through END): async tagged move + verifier
            const int rx = self->restore_x_.load(std::memory_order_acquire);
            const int ry = self->restore_y_.load(std::memory_order_acquire);
            move_cursor_injected(rx, ry);
            self->verify_ticks_.store(5, std::memory_order_release);
            SetTimer(hwnd, kVerifyTimerId, 20, nullptr);
        }
        return 0;
    }

    if (msg == WM_ARM_VERIFY) {
        if (self) {
            self->verify_ticks_.store(5, std::memory_order_release);
            SetTimer(hwnd, kVerifyTimerId, 20, nullptr);
        }
        return 0;
    }

    if (msg == WM_TIMER && wparam == kVerifyTimerId) {
        if (!self || self->capture_active_.load(std::memory_order_acquire)) {
            KillTimer(hwnd, kVerifyTimerId);
            return 0;
        }
        const int remaining = self->verify_ticks_.fetch_sub(1, std::memory_order_acq_rel);
        if (remaining <= 1) {
            KillTimer(hwnd, kVerifyTimerId);
        }
        POINT pt{};
        if (GetCursorPos(&pt)) {
            const int px = self->park_x_.load(std::memory_order_acquire);
            const int py = self->park_y_.load(std::memory_order_acquire);
            const int tol = (remaining >= 4) ? 48 : 8;
            if (std::abs(pt.x - px) <= tol && std::abs(pt.y - py) <= tol) {
                const int rx = self->restore_x_.load(std::memory_order_acquire);
                const int ry = self->restore_y_.load(std::memory_order_acquire);
                if (std::abs(rx - px) > 120 || std::abs(ry - py) > 120) {
                    log_warn("CursorOverlay: cursor stuck at park center after restore; re-applying position");
                    SetCursorPos(rx, ry);
                }
            }
        }
        return 0;
    }

    if (msg == WM_PARK_CORNER) {
        const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        move_cursor_injected(vx, vy + vh - 1);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wparam, static_cast<LPARAM>(lparam));
}

void CursorOverlay::thread_proc() {
    thread_id_ = GetCurrentThreadId();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DeskLinkHaloOverlay";
    RegisterClassExW(&wc);

    WNDCLASSEXW cwc{};
    cwc.cbSize = sizeof(cwc);
    cwc.lpfnWndProc = reinterpret_cast<WNDPROC>(capture_wnd_proc);
    cwc.hInstance = wc.hInstance;
    cwc.hCursor = nullptr;
    cwc.lpszClassName = L"DeskLinkCursorCapture1x1";
    RegisterClassExW(&cwc);

    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"", WS_POPUP,
        0, 0, kBaseHaloSize, kBaseHaloSize,
        nullptr, nullptr, wc.hInstance, nullptr);
    halo_hwnd_ = hwnd;

    HWND cap_hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        cwc.lpszClassName, L"", WS_POPUP,
        0, 0, 1, 1,
        nullptr, nullptr, wc.hInstance, nullptr);
    capture_hwnd_ = cap_hwnd;

    MSG msg{};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    const bool ready = (hwnd != nullptr && cap_hwnd != nullptr);
    ready_ok_.store(ready, std::memory_order_release);
    if (ready_event_) {
        SetEvent(static_cast<HANDLE>(ready_event_));
    }

    auto render_halo = [&](int32_t cx, int32_t cy, float progress, int halo_size) {
        if (!hwnd || halo_size <= 0) return;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = halo_size;
        bmi.bmiHeader.biHeight = -halo_size;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HDC screen_dc = GetDC(nullptr);
        HDC mem_dc = CreateCompatibleDC(screen_dc);
        HBITMAP bmp = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bmp && bits) {
            auto* px = static_cast<uint32_t*>(bits);
            const float scale = static_cast<float>(halo_size) / static_cast<float>(kBaseHaloSize);
            const float half = static_cast<float>(halo_size) * 0.5f;
            const float radius = (14.0f + progress * 26.0f) * scale;
            const float sigma = 3.2f * scale;
            const float alpha_scale = (1.0f - progress);
            for (int y = 0; y < halo_size; ++y) {
                for (int x = 0; x < halo_size; ++x) {
                    const float dx = (static_cast<float>(x) + 0.5f) - half;
                    const float dy = (static_cast<float>(y) + 0.5f) - half;
                    const float d = std::sqrt(dx * dx + dy * dy);
                    const float ring = std::exp(-std::pow((d - radius) / sigma, 2.0f));
                    const uint8_t a = static_cast<uint8_t>(std::clamp(ring * alpha_scale * 220.0f, 0.0f, 255.0f));
                    const uint8_t r = static_cast<uint8_t>((56 * a) / 255);
                    const uint8_t g = static_cast<uint8_t>((189 * a) / 255);
                    const uint8_t b = static_cast<uint8_t>((248 * a) / 255);
                    px[y * halo_size + x] = (static_cast<uint32_t>(a) << 24) |
                                            (static_cast<uint32_t>(r) << 16) |
                                            (static_cast<uint32_t>(g) << 8) |
                                            static_cast<uint32_t>(b);
                }
            }
            HGDIOBJ old = SelectObject(mem_dc, bmp);
            POINT pt_dst{cx - halo_size / 2, cy - halo_size / 2};
            SIZE sz{halo_size, halo_size};
            POINT pt_src{0, 0};
            BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            UpdateLayeredWindow(hwnd, screen_dc, &pt_dst, &sz, mem_dc, &pt_src, 0, &bf, ULW_ALPHA);
            SelectObject(mem_dc, old);
            DeleteObject(bmp);
        }
        DeleteDC(mem_dc);
        ReleaseDC(nullptr, screen_dc);
    };

    bool animating = false;
    int32_t anim_x = 0, anim_y = 0;
    int anim_halo_size = kBaseHaloSize;
    uint64_t anim_start_tick = 0;

    while (running_ && ready) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running_ = false;
                break;
            }
            if (msg.message == WM_SHOW_HALO) {
                anim_x = static_cast<int32_t>(static_cast<intptr_t>(msg.wParam));
                anim_y = static_cast<int32_t>(static_cast<intptr_t>(msg.lParam));
                anim_halo_size = get_halo_size_for_point(anim_x, anim_y);
                anim_start_tick = GetTickCount64();
                animating = true;
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            } else {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (!running_) break;

        if (animating) {
            const uint64_t elapsed = GetTickCount64() - anim_start_tick;
            if (elapsed >= 340) {
                animating = false;
                ShowWindow(hwnd, SW_HIDE);
            } else {
                render_halo(anim_x, anim_y, static_cast<float>(elapsed) / 340.0f, anim_halo_size);
                Sleep(16);
                continue;
            }
        }
        WaitMessage();
    }

    ClipCursor(nullptr);
    if (cap_hwnd) DestroyWindow(cap_hwnd);
    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassW(cwc.lpszClassName, wc.hInstance);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

} // namespace desklink
