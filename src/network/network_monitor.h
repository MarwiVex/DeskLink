#pragma once

#include <atomic>
#include <functional>
#include <thread>

namespace desklink {

struct SystemEventCallbacks {
    std::function<void()> on_power_suspend;
    std::function<void()> on_power_resume;
    std::function<void()> on_network_change;
    std::function<void()> on_display_change;
};

/**
 * Monitors Windows system events:
 * - WM_POWERBROADCAST (Sleep / Resume)
 * - WM_DISPLAYCHANGE / WM_DPICHANGED (Hotplug monitors or DPI change)
 * - NotifyUnicastIpAddressChange (Wi-Fi / Ethernet IP address add/remove)
 */
class SystemEventMonitor {
public:
    SystemEventMonitor() = default;
    ~SystemEventMonitor();

    bool start(SystemEventCallbacks callbacks);
    void stop();

private:
    void thread_proc();
    static intptr_t __stdcall wnd_proc(void* hwnd, unsigned int msg, uintptr_t wparam, intptr_t lparam);
    static void __stdcall ip_change_callback(void* ctx, void* row, int notification_type);

    SystemEventCallbacks callbacks_;
    std::atomic<bool> running_{false};
    std::atomic<unsigned long> thread_id_{0};
    void* hwnd_ = nullptr;
    void* ready_event_ = nullptr;
    void* ip_notify_handle_ = nullptr;
    std::thread worker_;
    static SystemEventMonitor* instance_;
};

} // namespace desklink
