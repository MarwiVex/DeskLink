#include "topology/topology_engine.h"

#include <algorithm>
#include <cmath>
#include <iostream>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;

    TopologyEngine topo;
    // Peer A: Dual monitor (1366x768 primary + 1280x800 right), placed at (0, 0)
    topo.set_local_peer("peer_a", "PC-A", {
        {1, "A1", 0, 0, 1366, 768, 96, true},
        {2, "A2", 1366, 0, 1280, 800, 96, false}
    });

    // Peer B: 4K monitor @ 150% DPI (144 DPI -> logical 2560x1440), placed ABOVE Peer A!
    topo.upsert_peer("peer_b", "PC-B", {
        {1, "B1", 0, 0, 3840, 2160, 144, true}
    });
    topo.set_peer_position("peer_b", 0.0f, -1440.0f);

    InputSettings settings;
    settings.edge_delay_ms = 0;
    settings.edge_push_px = 1;
    settings.dead_corner_px = 40;
    settings.wrap_around = false;

    // 1. Moving from A1 into A2 (same PC) must NOT cross peers
    auto r1 = topo.evaluate_crossing("peer_a", 1365, 400, 5, 0, 100000, settings, false);
    CHECK(!r1.crossed);

    // 2. Dead corner check on top-right of A2 (near 2645, 5)
    auto r_dead = topo.evaluate_crossing("peer_a", 2645, 5, 5, 0, 100000, settings, false);
    CHECK(!r_dead.crossed);

    // 3. Moving UP from middle of A1 (x=600, y=0) into Peer B (placed above)
    auto r_up = topo.evaluate_crossing("peer_a", 600, 0, 0, -5, 100000, settings, false);
    CHECK(r_up.crossed);
    CHECK(r_up.target_peer == "peer_b");
    CHECK(r_up.target_os_y > 2000); // Entered bottom edge of 2160p monitor

    // 4. Cursor Lock blocks crossing
    auto r_locked = topo.evaluate_crossing("peer_a", 600, 0, 0, -5, 100000, settings, true);
    CHECK(!r_locked.crossed);

    // 5. Edge delay enforcement (50ms delay: first push rejected, push at +60ms accepted)
    settings.edge_delay_ms = 50;
    auto r_early = topo.evaluate_crossing("peer_a", 600, 0, 0, -5, 200000, settings, false);
    CHECK(!r_early.crossed);
    auto r_late = topo.evaluate_crossing("peer_a", 600, 0, 0, -5, 260000, settings, false);
    CHECK(r_late.crossed && r_late.target_peer == "peer_b");

    // 6. Magnetic edge snapping + active shared edges
    const auto [sx, sy] = topo.snap_peer_position("peer_b", 12.0f, -1425.0f, 45.0f);
    CHECK(std::abs(sx - 0.0f) < 1.0f);
    CHECK(std::abs(sy - (-1440.0f)) < 1.0f);

    const auto edges = topo.active_shared_edges();
    CHECK(!edges.empty());
    bool found_local_top = false;
    for (const auto& e : edges) {
        if (e.from_peer == "peer_a" && e.to_peer == "peer_b" && e.dir == EdgeDirection::Top) {
            found_local_top = true;
            CHECK(e.os_x2 > e.os_x1);
        }
    }
    CHECK(found_local_top);

    // 7. Mixed-DPI on same peer: 4K@200% (primary) + 1080p@100% (left at -1920,0) must NOT overlap
    {
        TopologyEngine mixed_topo;
        mixed_topo.set_local_peer("mixed_1", "PC-MIXED-1", {
            {1, "M_1080", -1920, 0, 1920, 1080, 96, false},
            {2, "M_4K", 0, 0, 3840, 2160, 192, true}
        });
        const auto rects = mixed_topo.all_canvas_monitors();
        CHECK(rects.size() == 2);
        const auto& r_1080 = rects[0];
        const auto& r_4k = rects[1];
        CHECK(std::abs(r_1080.cw - 1920.0f) < 0.5f);
        CHECK(std::abs(r_4k.cw - 1920.0f) < 0.5f);
        const float overlap_x = std::min(r_1080.cx + r_1080.cw, r_4k.cx + r_4k.cw) - std::max(r_1080.cx, r_4k.cx);
        CHECK(overlap_x <= 0.5f);
        CHECK(std::abs((r_1080.cx + r_1080.cw) - r_4k.cx) < 1.0f);
    }

    // 8. Mixed-DPI with 1080p@100% primary on right + 4K@200% secondary on left + neighbor active_shared_edges
    {
        TopologyEngine mixed_topo;
        mixed_topo.set_local_peer("mixed_2", "PC-MIXED-2", {
            {1, "M_4K", 0, 0, 3840, 2160, 192, false},
            {2, "M_1080", 3840, 0, 1920, 1080, 96, true}
        });
        mixed_topo.upsert_peer("neighbor", "PC-N", {
            {1, "N1", 0, 0, 1920, 1080, 96, true}
        });
        mixed_topo.set_peer_position("neighbor", 3840.0f, 0.0f);

        const auto rects = mixed_topo.all_canvas_monitors();
        CHECK(rects.size() == 3);
        const auto& r_4k = rects[0];
        const auto& r_1080 = rects[1];
        CHECK(std::abs(r_4k.cx - 0.0f) < 0.5f);
        CHECK(std::abs(r_4k.cw - 1920.0f) < 0.5f);
        CHECK(std::abs(r_1080.cx - 1920.0f) < 0.5f);
        CHECK(std::abs(r_1080.cw - 1920.0f) < 0.5f);

        const auto shared = mixed_topo.active_shared_edges();
        bool found_right_edge = false;
        for (const auto& e : shared) {
            if (e.from_peer == "mixed_2" && e.to_peer == "neighbor" && e.dir == EdgeDirection::Right) {
                found_right_edge = true;
                CHECK(e.os_x1 == 3840 + 1920 - 2);
                CHECK(e.os_x2 == 3840 + 1920);
                CHECK(e.os_y2 > e.os_y1);
            }
        }
        CHECK(found_right_edge);

        // 9. Perpendicular jitter <= 2px during edge_delay_ms does not reset accumulator
        InputSettings jset;
        jset.edge_delay_ms = 50;
        jset.edge_push_px = 5;
        jset.dead_corner_px = 0;
        jset.wrap_around = false;

        auto j1 = mixed_topo.evaluate_crossing("mixed_2", 3840 + 1919, 500, 5, 0, 100000, jset, false);
        CHECK(!j1.crossed);
        auto j2 = mixed_topo.evaluate_crossing("mixed_2", 3840 + 1919, 500, -1, 2, 130000, jset, false);
        CHECK(!j2.crossed);
        auto j3 = mixed_topo.evaluate_crossing("mixed_2", 3840 + 1919, 500, 1, 1, 160000, jset, false);
        CHECK(j3.crossed && j3.target_peer == "neighbor");
    }

    std::cout << "test_topology PASSED\n";
    return 0;
}
