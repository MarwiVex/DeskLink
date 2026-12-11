#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include "network/network_monitor.h"
#include "common/logger.h"

namespace desklink {

SystemEventMonitor* SystemEventMonitor::instance_ = nullptr;

SystemEventMonitor::~SystemEventMonitor() {
    stop();
}

bool SystemEventMonitor::start(SystemEventCallbacks callbacks) {
    stop();
    callbacks_ = std::move(callbacks);
    instance_ = this;
    thread_id_.store(0, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ready_event_ = ev;

    NotifyUnicastIpAddressChange(AF_UNSPEC,
                                 reinterpret_cast<PUNICAST_IPADDRESS_CHANGE_CALLBACK>(ip_change_callback),
                                 this, FALSE, &ip_notify_handle_);

    worker_ = std::thread(&SystemEventMonitor::thread_proc, this);
    if (ev != nullptr) {
        WaitForSingleObject(ev, INFINITE);
        CloseHandle(ev);
        ready_event_ = nullptr;
    }
    return true;
}

void SystemEventMonitor::stop() {
    running_.store(false, std::memory_order_release);
    if (ip_notify_handle_) {
        CancelMibChangeNotify2(ip_notify_handle_);
        ip_notify_handle_ = nullptr;
    }
    const unsigned long tid = thread_id_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    hwnd_ = nullptr;
    thread_id_.store(0, std::memory_order_release);
    if (instance_ == this) instance_ = nullptr;
}

void __stdcall SystemEventMonitor::ip_change_callback(void* ctx, void* row, int notification_type) {
    if (notification_type != MibAddInstance && notification_type != MibDeleteInstance) {
        return;
    }
    if (row) {
        const auto* addr_row = static_cast<const MIB_UNICASTIPADDRESS_ROW*>(row);
        if (addr_row->Address.si_family == AF_INET) {
            const uint32_t ip_host = ntohl(addr_row->Address.Ipv4.sin_addr.s_addr);
            if ((ip_host & 0xFF000000u) == 0x7F000000u ||
                (ip_host & 0xFFFF0000u) == 0xA9FE0000u) {
                return;
            }
        } else if (addr_row->Address.si_family == AF_INET6) {
            if (IN6_IS_ADDR_LOOPBACK(&addr_row->Address.Ipv6.sin6_addr) ||
                IN6_IS_ADDR_LINKLOCAL(&addr_row->Address.Ipv6.sin6_addr)) {
                return;
            }
        }
    }
    auto* self = static_cast<SystemEventMonitor*>(ctx);
    if (self && self->running_.load(std::memory_order_acquire) && self->callbacks_.on_network_change) {
        self->callbacks_.on_network_change();
    }
}

LRESULT CALLBACK SystemEventMonitor::wnd_proc(void* hwnd_ptr, unsigned int msg, uintptr_t wparam, intptr_t lparam) {
    HWND hwnd = static_cast<HWND>(hwnd_ptr);
    auto* self = instance_;
    if (self && self->running_.load(std::memory_order_acquire)) {
        if (msg == WM_POWERBROADCAST) {
            if (wparam == PBT_APMSUSPEND && self->callbacks_.on_power_suspend) {
                self->callbacks_.on_power_suspend();
            } else if ((wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND) &&
                       self->callbacks_.on_power_resume) {
                self->callbacks_.on_power_resume();
            }
        } else if (msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED) {
            if (self->callbacks_.on_display_change) {
                self->callbacks_.on_display_change();
            }
        }
    }
    return DefWindowProcW(hwnd, msg, wparam, static_cast<LPARAM>(lparam));
}

void SystemEventMonitor::thread_proc() {
    thread_id_.store(GetCurrentThreadId(), std::memory_order_release);

    // Force Win32 message queue creation before signaling ready_event_
    MSG init_msg{};
    PeekMessageW(&init_msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = reinterpret_cast<WNDPROC>(wnd_proc);
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DeskLinkSysEventWnd";
    RegisterClassExW(&wc);

    // Top-level invisible popup receives WM_POWERBROADCAST and WM_DISPLAYCHANGE
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP,
                                0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    hwnd_ = hwnd;

    if (ready_event_) {
        SetEvent(static_cast<HANDLE>(ready_event_));
    }

    MSG msg{};
    while (running_.load(std::memory_order_acquire) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

} // namespace desklink
