#include "topology/topology_engine.h"
#include "topology/monitor_info.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace desklink {

namespace {
float dpi_scale_factor(uint32_t dpi) {
    return dpi > 0 ? (96.0f / static_cast<float>(dpi)) : 1.0f;
}
} // namespace

void TopologyEngine::set_local_peer(const PeerId& id, const std::string& hostname,
                                    const std::vector<MonitorRect>& monitors) {
    std::lock_guard<std::mutex> lock(mutex_);
    local_peer_id_ = id;
    for (auto& pl : layouts_) {
        if (pl.peer_id == id) {
            pl.hostname = hostname;
            if (!monitors.empty()) pl.monitors = monitors;
            return;
        }
    }
    PeerLayout pl;
    pl.peer_id = id;
    pl.hostname = hostname;
    pl.canvas_x = 0.0f;
    pl.canvas_y = 0.0f;
    pl.monitors = monitors;
    layouts_.push_back(std::move(pl));
}

void TopologyEngine::upsert_peer(const PeerId& id, const std::string& hostname,
                                 const std::vector<MonitorRect>& monitors) {
    std::lock_guard<std::mutex> lock(mutex_);
    float max_right = 0.0f;
    for (const auto& existing : layouts_) {
        const auto rects = build_canvas_rects_unlocked(existing);
        for (const auto& r : rects) {
            max_right = std::max(max_right, r.cx + r.cw);
        }
        if (existing.peer_id == id) {
            // Update existing
            for (auto& pl : layouts_) {
                if (pl.peer_id == id) {
                    pl.hostname = hostname;
                    if (!monitors.empty()) pl.monitors = monitors;
                    return;
                }
            }
        }
    }

    PeerLayout pl;
    pl.peer_id = id;
    pl.hostname = hostname;
    pl.canvas_x = layouts_.empty() ? 0.0f : (max_right + 40.0f);
    pl.canvas_y = 0.0f;
    pl.monitors = monitors.empty() ? std::vector<MonitorRect>{MonitorRect{}} : monitors;
    layouts_.push_back(std::move(pl));
}

void TopologyEngine::remove_peer(const PeerId& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    layouts_.erase(
        std::remove_if(layouts_.begin(), layouts_.end(),
                       [&](const PeerLayout& pl) { return pl.peer_id == id && pl.peer_id != local_peer_id_; }),
        layouts_.end());
}

void TopologyEngine::load_layouts(const std::vector<PeerLayout>& layouts) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& incoming : layouts) {
        bool found = false;
        for (auto& existing : layouts_) {
            if (existing.peer_id == incoming.peer_id) {
                existing.canvas_x = incoming.canvas_x;
                existing.canvas_y = incoming.canvas_y;
                existing.sensitivity = incoming.sensitivity;
                if (!incoming.monitors.empty() && existing.peer_id != local_peer_id_) {
                    existing.monitors = incoming.monitors;
                }
                found = true;
                break;
            }
        }
        if (!found) {
            layouts_.push_back(incoming);
        }
    }
}

std::vector<PeerLayout> TopologyEngine::export_layouts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return layouts_;
}

void TopologyEngine::set_peer_position(const PeerId& id, float canvas_x, float canvas_y) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& pl : layouts_) {
        if (pl.peer_id == id) {
            pl.canvas_x = canvas_x;
            pl.canvas_y = canvas_y;
            return;
        }
    }
}

void TopologyEngine::set_peer_sensitivity(const PeerId& id, float sensitivity) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& pl : layouts_) {
        if (pl.peer_id == id) {
            pl.sensitivity = std::clamp(sensitivity, 0.1f, 5.0f);
            return;
        }
    }
}

float TopologyEngine::peer_sensitivity(const PeerId& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& pl : layouts_) {
        if (pl.peer_id == id) return pl.sensitivity;
    }
    return 1.0f;
}

std::vector<CanvasMonitorRect> TopologyEngine::build_canvas_rects_unlocked(const PeerLayout& pl) const {
    std::vector<CanvasMonitorRect> out;
    if (pl.monitors.empty()) return out;

    const DesktopBounds bounds = compute_desktop_bounds(pl.monitors);
    // Anchor group relative to bounding box top-left and compensate each monitor's DPI
    // while keeping relative offsets coherent.
    float base_dpi = 96.0f;
    for (const auto& m : pl.monitors) {
        if (m.primary) {
            base_dpi = static_cast<float>(m.dpi > 0 ? m.dpi : 96);
            break;
        }
    }
    const float group_scale = dpi_scale_factor(static_cast<uint32_t>(base_dpi));

    for (const auto& m : pl.monitors) {
        CanvasMonitorRect cm;
        cm.peer_id = pl.peer_id;
        cm.os_rect = m;
        const float ms = dpi_scale_factor(m.dpi);
        cm.cx = pl.canvas_x + static_cast<float>(m.x - bounds.min_x) * group_scale;
        cm.cy = pl.canvas_y + static_cast<float>(m.y - bounds.min_y) * group_scale;
        cm.cw = static_cast<float>(m.width) * ms;
        cm.ch = static_cast<float>(m.height) * ms;
        out.push_back(cm);
    }
    return out;
}

std::vector<CanvasMonitorRect> TopologyEngine::all_canvas_monitors() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<CanvasMonitorRect> all;
    for (const auto& pl : layouts_) {
        auto rects = build_canvas_rects_unlocked(pl);
        all.insert(all.end(), rects.begin(), rects.end());
    }
    return all;
}

std::optional<PeerLayout> TopologyEngine::get_peer_layout(const PeerId& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& pl : layouts_) {
        if (pl.peer_id == id) return pl;
    }
    return std::nullopt;
}

const MonitorRect* TopologyEngine::find_monitor_at_os_unlocked(const PeerLayout& pl, int32_t x, int32_t y) const {
    for (const auto& m : pl.monitors) {
        if (x >= m.x && x < m.x + m.width && y >= m.y && y < m.y + m.height) {
            return &m;
        }
    }
    // Nearest monitor fallback
    const MonitorRect* best = nullptr;
    int64_t best_dist = std::numeric_limits<int64_t>::max();
    for (const auto& m : pl.monitors) {
        const int32_t cx = std::clamp(x, m.x, m.x + m.width - 1);
        const int32_t cy = std::clamp(y, m.y, m.y + m.height - 1);
        const int64_t dx = x - cx;
        const int64_t dy = y - cy;
        const int64_t d2 = dx * dx + dy * dy;
        if (d2 < best_dist) {
            best_dist = d2;
            best = &m;
        }
    }
    return best;
}

bool TopologyEngine::is_in_dead_corner(const MonitorRect& m, int32_t x, int32_t y, int32_t corner_px) const {
    if (corner_px <= 0) return false;
    const bool near_left = (x - m.x) < corner_px;
    const bool near_right = (m.x + m.width - 1 - x) < corner_px;
    const bool near_top = (y - m.y) < corner_px;
    const bool near_bottom = (m.y + m.height - 1 - y) < corner_px;
    return (near_left || near_right) && (near_top || near_bottom);
}

void TopologyEngine::reset_edge_accumulator() {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_dir_ = EdgeDir::None;
    pending_start_us_ = 0;
    pending_push_px_ = 0;
}

EdgeTransitionResult TopologyEngine::find_neighbor_on_canvas_unlocked(
    const PeerId& from_peer,
    float from_cx, float from_cy,
    EdgeDir dir,
    bool wrap_around) const {
    EdgeTransitionResult res;

    std::vector<CanvasMonitorRect> candidates;
    for (const auto& pl : layouts_) {
        if (pl.peer_id == from_peer) continue;
        auto rects = build_canvas_rects_unlocked(pl);
        candidates.insert(candidates.end(), rects.begin(), rects.end());
    }
    if (candidates.empty()) return res;

    auto score_rect = [&](const CanvasMonitorRect& r, bool is_wrap, float& out_dist, float& hit_x, float& hit_y) -> bool {
        // Compute orthogonal overlap/distance and directional gap
        const float r_left = r.cx;
        const float r_right = r.cx + r.cw;
        const float r_top = r.cy;
        const float r_bottom = r.cy + r.ch;

        if (!is_wrap) {
            constexpr float kEps = 2.0f;
            if (dir == EdgeDir::Right && r_right > from_cx + kEps && r_left >= from_cx - 64.0f) {
                if (from_cy >= r_top - 24.0f && from_cy <= r_bottom + 24.0f) {
                    out_dist = std::max(0.0f, r_left - from_cx);
                    hit_x = r_left + 4.0f;
                    hit_y = std::clamp(from_cy, r_top + 4.0f, r_bottom - 4.0f);
                    return true;
                }
            } else if (dir == EdgeDir::Left && r_left < from_cx - kEps && r_right <= from_cx + 64.0f) {
                if (from_cy >= r_top - 24.0f && from_cy <= r_bottom + 24.0f) {
                    out_dist = std::max(0.0f, from_cx - r_right);
                    hit_x = r_right - 4.0f;
                    hit_y = std::clamp(from_cy, r_top + 4.0f, r_bottom - 4.0f);
                    return true;
                }
            } else if (dir == EdgeDir::Bottom && r_bottom > from_cy + kEps && r_top >= from_cy - 64.0f) {
                if (from_cx >= r_left - 24.0f && from_cx <= r_right + 24.0f) {
                    out_dist = std::max(0.0f, r_top - from_cy);
                    hit_x = std::clamp(from_cx, r_left + 4.0f, r_right - 4.0f);
                    hit_y = r_top + 4.0f;
                    return true;
                }
            } else if (dir == EdgeDir::Top && r_top < from_cy - kEps && r_bottom <= from_cy + 64.0f) {
                if (from_cx >= r_left - 24.0f && from_cx <= r_right + 24.0f) {
                    out_dist = std::max(0.0f, from_cy - r_bottom);
                    hit_x = std::clamp(from_cx, r_left + 4.0f, r_right - 4.0f);
                    hit_y = r_bottom - 4.0f;
                    return true;
                }
            }
            return false;
        } else {
            // Wrap around to the farthest opposite monitor
            if (dir == EdgeDir::Right) {
                out_dist = r_left; // minimize r_left
                hit_x = r_left + 4.0f;
                hit_y = std::clamp(from_cy, r_top + 4.0f, r_bottom - 4.0f);
                return true;
            } else if (dir == EdgeDir::Left) {
                out_dist = -r_right; // maximize r_right
                hit_x = r_right - 4.0f;
                hit_y = std::clamp(from_cy, r_top + 4.0f, r_bottom - 4.0f);
                return true;
            } else if (dir == EdgeDir::Bottom) {
                out_dist = r_top;
                hit_x = std::clamp(from_cx, r_left + 4.0f, r_right - 4.0f);
                hit_y = r_top + 4.0f;
                return true;
            } else if (dir == EdgeDir::Top) {
                out_dist = -r_bottom;
                hit_x = std::clamp(from_cx, r_left + 4.0f, r_right - 4.0f);
                hit_y = r_bottom - 4.0f;
                return true;
            }
            return false;
        }
    };

    const CanvasMonitorRect* best = nullptr;
    float best_dist = std::numeric_limits<float>::max();
    float best_hx = 0.0f, best_hy = 0.0f;

    for (const auto& c : candidates) {
        float d = 0.0f, hx = 0.0f, hy = 0.0f;
        if (score_rect(c, false, d, hx, hy) && d < best_dist) {
            best_dist = d;
            best = &c;
            best_hx = hx;
            best_hy = hy;
        }
    }

    if (!best && wrap_around) {
        for (const auto& c : candidates) {
            float d = 0.0f, hx = 0.0f, hy = 0.0f;
            if (score_rect(c, true, d, hx, hy) && d < best_dist) {
                best_dist = d;
                best = &c;
                best_hx = hx;
                best_hy = hy;
            }
        }
    }

    if (!best) return res;

    // Convert canvas hit point back to target monitor OS coordinates
    const float u = std::clamp((best_hx - best->cx) / std::max(1.0f, best->cw), 0.0f, 1.0f);
    const float v = std::clamp((best_hy - best->cy) / std::max(1.0f, best->ch), 0.0f, 1.0f);

    res.crossed = true;
    res.target_peer = best->peer_id;
    res.target_os_x = best->os_rect.x + static_cast<int32_t>(u * static_cast<float>(best->os_rect.width - 1));
    res.target_os_y = best->os_rect.y + static_cast<int32_t>(v * static_cast<float>(best->os_rect.height - 1));

    to_normalized_unlocked(best->peer_id, res.target_os_x, res.target_os_y, res.norm_x, res.norm_y);
    return res;
}

EdgeTransitionResult TopologyEngine::evaluate_crossing(
    const PeerId& active_peer,
    int32_t os_x,
    int32_t os_y,
    int32_t dx,
    int32_t dy,
    uint64_t now_us,
    const InputSettings& settings,
    bool cursor_locked) {
    EdgeTransitionResult empty;
    if (cursor_locked) return empty;

    std::lock_guard<std::mutex> lock(mutex_);
    const PeerLayout* active_layout = nullptr;
    for (const auto& pl : layouts_) {
        if (pl.peer_id == active_peer) {
            active_layout = &pl;
            break;
        }
    }
    if (!active_layout || active_layout->monitors.empty()) return empty;

    const MonitorRect* cur_mon = find_monitor_at_os_unlocked(*active_layout, os_x, os_y);
    if (!cur_mon) return empty;

    const int32_t nx = os_x + dx;
    const int32_t ny = os_y + dy;

    // If (nx, ny) lands inside another monitor of the SAME PC, do not cross peers
    for (const auto& m : active_layout->monitors) {
        if (nx >= m.x && nx < m.x + m.width && ny >= m.y && ny < m.y + m.height) {
            pending_dir_ = EdgeDir::None;
            pending_push_px_ = 0;
            return empty;
        }
    }

    EdgeDir dir = EdgeDir::None;
    int32_t push_amount = 0;
    if (nx < cur_mon->x && dx < 0) {
        dir = EdgeDir::Left;
        push_amount = cur_mon->x - nx;
    } else if (nx >= cur_mon->x + cur_mon->width && dx > 0) {
        dir = EdgeDir::Right;
        push_amount = nx - (cur_mon->x + cur_mon->width - 1);
    } else if (ny < cur_mon->y && dy < 0) {
        dir = EdgeDir::Top;
        push_amount = cur_mon->y - ny;
    } else if (ny >= cur_mon->y + cur_mon->height && dy > 0) {
        dir = EdgeDir::Bottom;
        push_amount = ny - (cur_mon->y + cur_mon->height - 1);
    }

    if (dir == EdgeDir::None) {
        pending_dir_ = EdgeDir::None;
        pending_push_px_ = 0;
        return empty;
    }

    if (is_in_dead_corner(*cur_mon, os_x, os_y, settings.dead_corner_px)) {
        return empty;
    }

    // Check if there is actually a neighbor before enforcing delay/resistance
    const auto canvas_rects = build_canvas_rects_unlocked(*active_layout);
    const CanvasMonitorRect* active_cm = nullptr;
    for (const auto& cr : canvas_rects) {
        if (cr.os_rect.id == cur_mon->id) {
            active_cm = &cr;
            break;
        }
    }
    if (!active_cm) return empty;

    const float u = std::clamp(static_cast<float>(os_x - cur_mon->x) / std::max(1, cur_mon->width - 1), 0.0f, 1.0f);
    const float v = std::clamp(static_cast<float>(os_y - cur_mon->y) / std::max(1, cur_mon->height - 1), 0.0f, 1.0f);
    const float from_cx = active_cm->cx + u * active_cm->cw;
    const float from_cy = active_cm->cy + v * active_cm->ch;

    auto candidate = find_neighbor_on_canvas_unlocked(active_peer, from_cx, from_cy, dir, settings.wrap_around);
    if (!candidate.crossed) {
        return empty;
    }

    // Edge resistance (delay + push px)
    if (pending_dir_ != dir) {
        pending_dir_ = dir;
        pending_start_us_ = now_us;
        pending_push_px_ = push_amount;
    } else {
        pending_push_px_ += push_amount;
    }

    const uint64_t elapsed_ms = (now_us >= pending_start_us_) ? ((now_us - pending_start_us_) / 1000ULL) : 0ULL;
    if (elapsed_ms < settings.edge_delay_ms || pending_push_px_ < settings.edge_push_px) {
        return empty;
    }

    pending_dir_ = EdgeDir::None;
    pending_push_px_ = 0;
    return candidate;
}

void TopologyEngine::clamp_to_peer(const PeerId& peer_id, int32_t& os_x, int32_t& os_y) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& pl : layouts_) {
        if (pl.peer_id == peer_id && !pl.monitors.empty()) {
            const MonitorRect* m = find_monitor_at_os_unlocked(pl, os_x, os_y);
            if (m) {
                os_x = std::clamp(os_x, m->x, m->x + m->width - 1);
                os_y = std::clamp(os_y, m->y, m->y + m->height - 1);
            }
            return;
        }
    }
}

void TopologyEngine::to_normalized_unlocked(const PeerId& peer_id, int32_t os_x, int32_t os_y, float& norm_x, float& norm_y) const {
    const PeerLayout* found = nullptr;
    for (const auto& pl : layouts_) {
        if (pl.peer_id == peer_id) {
            found = &pl;
            break;
        }
    }
    if (!found || found->monitors.empty()) {
        norm_x = 0.5f;
        norm_y = 0.5f;
        return;
    }
    const auto b = compute_desktop_bounds(found->monitors);
    norm_x = std::clamp(static_cast<float>(os_x - b.min_x) / std::max(1, b.width() - 1), 0.0f, 1.0f);
    norm_y = std::clamp(static_cast<float>(os_y - b.min_y) / std::max(1, b.height() - 1), 0.0f, 1.0f);
}

void TopologyEngine::to_normalized(const PeerId& peer_id, int32_t os_x, int32_t os_y, float& norm_x, float& norm_y) const {
    std::lock_guard<std::mutex> lock(mutex_);
    to_normalized_unlocked(peer_id, os_x, os_y, norm_x, norm_y);
}

} // namespace desklink
