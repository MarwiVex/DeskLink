#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include "input/cursor_overlay.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace desklink {

namespace {
constexpr UINT WM_SHOW_HALO = WM_APP + 42;
constexpr int kHaloSize = 96;
} // namespace

CursorOverlay::~CursorOverlay() {
    stop();
}

bool CursorOverlay::start() {
    stop();
    running_ = true;
    worker_ = std::thread(&CursorOverlay::thread_proc, this);
    return true;
}

void CursorOverlay::stop() {
    running_ = false;
    if (thread_id_ != 0) {
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    hwnd_ = nullptr;
    thread_id_ = 0;
}

void CursorOverlay::show_halo(int32_t x, int32_t y) {
    if (hwnd_) {
        PostMessageW(static_cast<HWND>(hwnd_), WM_SHOW_HALO,
                     static_cast<WPARAM>(x), static_cast<LPARAM>(y));
    }
}

void CursorOverlay::park_cursor_offscreen() {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    SetCursorPos(vx, vy + vh - 1);
}

void CursorOverlay::thread_proc() {
    thread_id_ = GetCurrentThreadId();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DeskLinkHaloOverlay";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"", WS_POPUP,
        0, 0, kHaloSize, kHaloSize,
        nullptr, nullptr, wc.hInstance, nullptr);
    hwnd_ = hwnd;

    auto render_halo = [&](int32_t cx, int32_t cy, float progress) {
        if (!hwnd) return;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = kHaloSize;
        bmi.bmiHeader.biHeight = -kHaloSize;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HDC screen_dc = GetDC(nullptr);
        HDC mem_dc = CreateCompatibleDC(screen_dc);
        HBITMAP bmp = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bmp && bits) {
            auto* px = static_cast<uint32_t*>(bits);
            const float half = kHaloSize * 0.5f;
            const float radius = 14.0f + progress * 26.0f;
            const float alpha_scale = (1.0f - progress);
            for (int y = 0; y < kHaloSize; ++y) {
                for (int x = 0; x < kHaloSize; ++x) {
                    const float dx = (x + 0.5f) - half;
                    const float dy = (y + 0.5f) - half;
                    const float d = std::sqrt(dx * dx + dy * dy);
                    const float ring = std::exp(-std::pow((d - radius) / 3.2f, 2.0f));
                    const uint8_t a = static_cast<uint8_t>(std::clamp(ring * alpha_scale * 220.0f, 0.0f, 255.0f));
                    // Premultiplied BGRA cyan-blue (#38BDF8)
                    const uint8_t r = static_cast<uint8_t>((56 * a) / 255);
                    const uint8_t g = static_cast<uint8_t>((189 * a) / 255);
                    const uint8_t b = static_cast<uint8_t>((248 * a) / 255);
                    px[y * kHaloSize + x] = (static_cast<uint32_t>(a) << 24) |
                                            (static_cast<uint32_t>(r) << 16) |
                                            (static_cast<uint32_t>(g) << 8) |
                                            static_cast<uint32_t>(b);
                }
            }
            HGDIOBJ old = SelectObject(mem_dc, bmp);
            POINT pt_dst{cx - kHaloSize / 2, cy - kHaloSize / 2};
            SIZE sz{kHaloSize, kHaloSize};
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
    uint64_t anim_start_tick = 0;

    MSG msg{};
    while (running_) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running_ = false;
                break;
            }
            if (msg.message == WM_SHOW_HALO) {
                anim_x = static_cast<int32_t>(msg.wParam);
                anim_y = static_cast<int32_t>(msg.lParam);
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
                render_halo(anim_x, anim_y, static_cast<float>(elapsed) / 340.0f);
                Sleep(16);
                continue;
            }
        }
        WaitMessage();
    }

    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

} // namespace desklink
