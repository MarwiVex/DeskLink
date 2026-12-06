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
            for (auto& pl : layouts_) {
                if (pl.peer_id == id) {
                    if (!hostname.empty()) pl.hostname = hostname;
                    if (!monitors.empty()) pl.monitors = monitors;
                    return;
                }
            }
        }
    }

    PeerLayout pl;
    pl.peer_id = id;
    pl.hostname = hostname;
    pl.canvas_x = layouts_.empty() ? 0.0f : max_right;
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

std::pair<float, float> TopologyEngine::snap_peer_position(
    const PeerId& id, float raw_x, float raw_y, float snap_threshold) const {
    std::lock_guard<std::mutex> lock(mutex_);

    const PeerLayout* target = nullptr;
    for (const auto& pl : layouts_) {
        if (pl.peer_id == id) { target = &pl; break; }
    }
    if (!target) return {raw_x, raw_y};

    PeerLayout temp = *target;
    temp.canvas_x = raw_x;
    temp.canvas_y = raw_y;
    const auto moving_rects = build_canvas_rects_unlocked(temp);

    std::vector<CanvasMonitorRect> static_rects;
    for (const auto& pl : layouts_) {
        if (pl.peer_id == id) continue;
        auto rects = build_canvas_rects_unlocked(pl);
        static_rects.insert(static_rects.end(), rects.begin(), rects.end());
    }
    if (static_rects.empty() || moving_rects.empty()) return {raw_x, raw_y};

    float best_dx = 0.0f;
    float best_dy = 0.0f;
    float min_abs_dx = snap_threshold + 1.0f;
    float min_abs_dy = snap_threshold + 1.0f;

    for (const auto& m : moving_rects) {
        const float m_l = m.cx, m_r = m.cx + m.cw;
        const float m_t = m.cy, m_b = m.cy + m.ch;
        for (const auto& s : static_rects) {
            const float s_l = s.cx, s_r = s.cx + s.cw;
            const float s_t = s.cy, s_b = s.cy + s.ch;

            const bool y_overlap = (m_b >= s_t - snap_threshold) && (m_t <= s_b + snap_threshold);
            const bool x_overlap = (m_r >= s_l - snap_threshold) && (m_l <= s_r + snap_threshold);

            if (y_overlap) {
                const float x_candidates[4] = {
                    s_r - m_l, // Snap moving left to static right
                    s_l - m_r, // Snap moving right to static left
                    s_l - m_l, // Align left edges (when stacked vertically)
                    s_r - m_r  // Align right edges
                };
                for (float d : x_candidates) {
                    if (std::abs(d) < min_abs_dx) {
                        min_abs_dx = std::abs(d);
                        best_dx = d;
                    }
                }
            }
            if (x_overlap) {
                const float y_candidates[4] = {
                    s_b - m_t, // Snap moving top to static bottom
                    s_t - m_b, // Snap moving bottom to static top
                    s_t - m_t, // Align top edges (when side-by-side)
                    s_b - m_b  // Align bottom edges
                };
                for (float d : y_candidates) {
                    if (std::abs(d) < min_abs_dy) {
                        min_abs_dy = std::abs(d);
                        best_dy = d;
                    }
                }
            }
        }
    }

    const float out_x = (min_abs_dx <= snap_threshold) ? (raw_x + best_dx) : raw_x;
    const float out_y = (min_abs_dy <= snap_threshold) ? (raw_y + best_dy) : raw_y;
    return {out_x, out_y};
}

std::vector<SharedEdgeSegment> TopologyEngine::active_shared_edges(float gap_tolerance) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SharedEdgeSegment> segments;
    std::vector<CanvasMonitorRect> all;
    for (const auto& pl : layouts_) {
        auto rects = build_canvas_rects_unlocked(pl);
        all.insert(all.end(), rects.begin(), rects.end());
    }

    for (size_t i = 0; i < all.size(); ++i) {
        const auto& a = all[i];
        const float a_l = a.cx, a_r = a.cx + a.cw;
        const float a_t = a.cy, a_b = a.cy + a.ch;

        for (size_t j = 0; j < all.size(); ++j) {
            if (all[j].peer_id == a.peer_id) continue;
            const auto& b = all[j];
            const float b_l = b.cx, b_r = b.cx + b.cw;
            const float b_t = b.cy, b_b = b.cy + b.ch;

            // Check Right edge of A touching Left edge of B
            if (b_l >= a_r - 24.0f && b_l <= a_r + gap_tolerance) {
                const float y1 = std::max(a_t, b_t);
                const float y2 = std::min(a_b, b_b);
                if (y2 > y1 + 8.0f) {
                    SharedEdgeSegment seg;
                    seg.from_peer = a.peer_id;
                    seg.to_peer = b.peer_id;
                    seg.dir = EdgeDirection::Right;
                    seg.cx1 = a_r; seg.cy1 = y1;
                    seg.cx2 = a_r; seg.cy2 = y2;
                    const float v1 = std::clamp((y1 - a_t) / std::max(1.0f, a.ch), 0.0f, 1.0f);
                    const float v2 = std::clamp((y2 - a_t) / std::max(1.0f, a.ch), 0.0f, 1.0f);
                    seg.os_x1 = a.os_rect.x + a.os_rect.width - 2;
                    seg.os_x2 = a.os_rect.x + a.os_rect.width;
                    seg.os_y1 = a.os_rect.y + static_cast<int32_t>(v1 * a.os_rect.height);
                    seg.os_y2 = a.os_rect.y + static_cast<int32_t>(v2 * a.os_rect.height);
                    segments.push_back(std::move(seg));
                }
            }
            // Check Left edge of A touching Right edge of B
            if (b_r <= a_l + 24.0f && b_r >= a_l - gap_tolerance) {
                const float y1 = std::max(a_t, b_t);
                const float y2 = std::min(a_b, b_b);
                if (y2 > y1 + 8.0f) {
                    SharedEdgeSegment seg;
                    seg.from_peer = a.peer_id;
                    seg.to_peer = b.peer_id;
                    seg.dir = EdgeDirection::Left;
                    seg.cx1 = a_l; seg.cy1 = y1;
                    seg.cx2 = a_l; seg.cy2 = y2;
                    const float v1 = std::clamp((y1 - a_t) / std::max(1.0f, a.ch), 0.0f, 1.0f);
                    const float v2 = std::clamp((y2 - a_t) / std::max(1.0f, a.ch), 0.0f, 1.0f);
                    seg.os_x1 = a.os_rect.x;
                    seg.os_x2 = a.os_rect.x + 2;
                    seg.os_y1 = a.os_rect.y + static_cast<int32_t>(v1 * a.os_rect.height);
                    seg.os_y2 = a.os_rect.y + static_cast<int32_t>(v2 * a.os_rect.height);
                    segments.push_back(std::move(seg));
                }
            }
            // Check Bottom edge of A touching Top edge of B
            if (b_t >= a_b - 24.0f && b_t <= a_b + gap_tolerance) {
                const float x1 = std::max(a_l, b_l);
                const float x2 = std::min(a_r, b_r);
                if (x2 > x1 + 8.0f) {
                    SharedEdgeSegment seg;
                    seg.from_peer = a.peer_id;
                    seg.to_peer = b.peer_id;
                    seg.dir = EdgeDirection::Bottom;
                    seg.cx1 = x1; seg.cy1 = a_b;
                    seg.cx2 = x2; seg.cy2 = a_b;
                    const float u1 = std::clamp((x1 - a_l) / std::max(1.0f, a.cw), 0.0f, 1.0f);
                    const float u2 = std::clamp((x2 - a_l) / std::max(1.0f, a.cw), 0.0f, 1.0f);
                    seg.os_x1 = a.os_rect.x + static_cast<int32_t>(u1 * a.os_rect.width);
                    seg.os_x2 = a.os_rect.x + static_cast<int32_t>(u2 * a.os_rect.width);
                    seg.os_y1 = a.os_rect.y + a.os_rect.height - 2;
                    seg.os_y2 = a.os_rect.y + a.os_rect.height;
                    segments.push_back(std::move(seg));
                }
            }
            // Check Top edge of A touching Bottom edge of B
            if (b_b <= a_t + 24.0f && b_b >= a_t - gap_tolerance) {
                const float x1 = std::max(a_l, b_l);
                const float x2 = std::min(a_r, b_r);
                if (x2 > x1 + 8.0f) {
                    SharedEdgeSegment seg;
                    seg.from_peer = a.peer_id;
                    seg.to_peer = b.peer_id;
                    seg.dir = EdgeDirection::Top;
                    seg.cx1 = x1; seg.cy1 = a_t;
                    seg.cx2 = x2; seg.cy2 = a_t;
                    const float u1 = std::clamp((x1 - a_l) / std::max(1.0f, a.cw), 0.0f, 1.0f);
                    const float u2 = std::clamp((x2 - a_l) / std::max(1.0f, a.cw), 0.0f, 1.0f);
                    seg.os_x1 = a.os_rect.x + static_cast<int32_t>(u1 * a.os_rect.width);
                    seg.os_x2 = a.os_rect.x + static_cast<int32_t>(u2 * a.os_rect.width);
                    seg.os_y1 = a.os_rect.y;
                    seg.os_y2 = a.os_rect.y + 2;
                    segments.push_back(std::move(seg));
                }
            }
        }
    }
    return segments;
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
            if (dir == EdgeDir::Right) {
                out_dist = r_left;
                hit_x = r_left + 4.0f;
                hit_y = std::clamp(from_cy, r_top + 4.0f, r_bottom - 4.0f);
                return true;
            } else if (dir == EdgeDir::Left) {
                out_dist = -r_right;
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
