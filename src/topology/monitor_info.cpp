#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellscalingapi.h>

#include "topology/monitor_info.h"
#include "common/win_utils.h"

#include <algorithm>
#include <limits>

namespace desklink {

namespace {
struct EnumCtx {
    std::vector<MonitorRect>* list = nullptr;
    uint32_t next_id = 1;
};

BOOL CALLBACK monitor_enum_proc(HMONITOR hmon, HDC, LPRECT, LPARAM lparam) {
    auto* ctx = reinterpret_cast<EnumCtx*>(lparam);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, &mi)) {
        return TRUE;
    }

    UINT dpix = 96, dpiy = 96;
    if (FAILED(GetDpiForMonitor(hmon, MDT_EFFECTIVE_DPI, &dpix, &dpiy))) {
        dpix = 96;
    }

    MonitorRect mr;
    mr.id = ctx->next_id++;
    mr.name = wide_to_utf8(mi.szDevice);
    mr.x = mi.rcMonitor.left;
    mr.y = mi.rcMonitor.top;
    mr.width = mi.rcMonitor.right - mi.rcMonitor.left;
    mr.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
    mr.dpi = dpix;
    mr.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    ctx->list->push_back(std::move(mr));
    return TRUE;
}
} // namespace

std::vector<MonitorRect> enumerate_local_monitors() {
    std::vector<MonitorRect> mons;
    EnumCtx ctx{&mons, 1};
    EnumDisplayMonitors(nullptr, nullptr, monitor_enum_proc, reinterpret_cast<LPARAM>(&ctx));
    if (mons.empty()) {
        MonitorRect fallback;
        fallback.id = 1;
        fallback.name = "DISPLAY1";
        fallback.x = 0;
        fallback.y = 0;
        fallback.width = GetSystemMetrics(SM_CXSCREEN);
        fallback.height = GetSystemMetrics(SM_CYSCREEN);
        fallback.dpi = 96;
        fallback.primary = true;
        mons.push_back(fallback);
    }
    return mons;
}

DesktopBounds compute_desktop_bounds(const std::vector<MonitorRect>& monitors) {
    if (monitors.empty()) return {};
    DesktopBounds b;
    b.min_x = std::numeric_limits<int32_t>::max();
    b.min_y = std::numeric_limits<int32_t>::max();
    b.max_x = std::numeric_limits<int32_t>::min();
    b.max_y = std::numeric_limits<int32_t>::min();
    for (const auto& m : monitors) {
        b.min_x = std::min(b.min_x, m.x);
        b.min_y = std::min(b.min_y, m.y);
        b.max_x = std::max(b.max_x, m.x + m.width);
        b.max_y = std::max(b.max_y, m.y + m.height);
    }
    return b;
}

} // namespace desklink
