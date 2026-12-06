#pragma once

#include "common/types.h"

#include <vector>

namespace desklink {

std::vector<MonitorRect> enumerate_local_monitors();

// Bounding box of a peer's monitor set in its local OS coordinates
struct DesktopBounds {
    int32_t min_x = 0;
    int32_t min_y = 0;
    int32_t max_x = 1920;
    int32_t max_y = 1080;
    int32_t width() const { return max_x - min_x; }
    int32_t height() const { return max_y - min_y; }
};

DesktopBounds compute_desktop_bounds(const std::vector<MonitorRect>& monitors);

} // namespace desklink
