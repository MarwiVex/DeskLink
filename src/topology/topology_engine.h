#pragma once

#include "common/config.h"
#include "common/types.h"

#include <mutex>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace desklink {

struct CanvasMonitorRect {
    PeerId peer_id;
    MonitorRect os_rect;
    float cx = 0.0f;
    float cy = 0.0f;
    float cw = 0.0f;
    float ch = 0.0f;
};

struct EdgeTransitionResult {
    bool crossed = false;
    PeerId target_peer;
    int32_t target_os_x = 0;
    int32_t target_os_y = 0;
    float norm_x = 0.0f;
    float norm_y = 0.0f;
};

/**
 * Free 2D multi-monitor topology engine:
 * - Arbitrary positioning + DPI compensation
 * - Magnetic snapping to neighbor edges/corners
 * - Active shared-edge calculation (for UI highlights & 2px IDropTarget strips)
 * - Dead corners, edge delay/push resistance, wrap-around, cursor lock, mesh hops
 */
class TopologyEngine {
public:
    void set_local_peer(const PeerId& id, const std::string& hostname, const std::vector<MonitorRect>& monitors);
    void upsert_peer(const PeerId& id, const std::string& hostname, const std::vector<MonitorRect>& monitors);
    void remove_peer(const PeerId& id);
    void set_connected_peers(const std::set<PeerId>& connected_ids);

    void load_layouts(const std::vector<PeerLayout>& layouts);
    std::vector<PeerLayout> export_layouts() const;

    void set_peer_position(const PeerId& id, float canvas_x, float canvas_y);

    // Snaps (raw_x, raw_y) magnetically to nearby peer monitor edges/corners
    std::pair<float, float> snap_peer_position(const PeerId& id, float raw_x, float raw_y,
                                               float snap_threshold = 45.0f) const;

    // Returns all touching/adjacent shared edges between distinct peers
    std::vector<SharedEdgeSegment> active_shared_edges(float gap_tolerance = 64.0f) const;

    void set_peer_sensitivity(const PeerId& id, float sensitivity);
    float peer_sensitivity(const PeerId& id) const;
    float dpi_compensation_ratio(const PeerId& from_peer, const PeerId& to_peer,
                                 int32_t to_os_x, int32_t to_os_y) const;

    std::vector<CanvasMonitorRect> all_canvas_monitors() const;
    std::optional<PeerLayout> get_peer_layout(const PeerId& id) const;

    EdgeTransitionResult evaluate_crossing(
        const PeerId& active_peer,
        int32_t os_x,
        int32_t os_y,
        int32_t dx,
        int32_t dy,
        uint64_t now_us,
        const InputSettings& settings,
        bool cursor_locked);

    void reset_edge_accumulator();

    void clamp_to_peer(const PeerId& peer_id, int32_t& os_x, int32_t& os_y) const;
    void to_normalized(const PeerId& peer_id, int32_t os_x, int32_t os_y, float& norm_x, float& norm_y) const;

private:
    enum class EdgeDir { None, Left, Right, Top, Bottom };

    void to_normalized_unlocked(const PeerId& peer_id, int32_t os_x, int32_t os_y, float& norm_x, float& norm_y) const;
    std::vector<CanvasMonitorRect> build_canvas_rects_unlocked(const PeerLayout& pl) const;
    const MonitorRect* find_monitor_at_os_unlocked(const PeerLayout& pl, int32_t x, int32_t y) const;
    bool is_in_dead_corner(const MonitorRect& m, int32_t x, int32_t y, int32_t corner_px) const;
    EdgeTransitionResult find_neighbor_on_canvas_unlocked(
        const PeerId& from_peer,
        float from_cx, float from_cy,
        EdgeDir dir,
        bool wrap_around) const;

    mutable std::mutex mutex_;
    PeerId local_peer_id_;
    std::vector<PeerLayout> layouts_;
    std::set<PeerId> connected_peers_;
    bool has_connectivity_filter_ = false;
    bool is_peer_active_unlocked(const PeerId& id) const;

    EdgeDir pending_dir_ = EdgeDir::None;
    uint64_t pending_start_us_ = 0;
    int32_t pending_push_px_ = 0;
};

} // namespace desklink
