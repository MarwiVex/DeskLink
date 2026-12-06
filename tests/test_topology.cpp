#include "topology/topology_engine.h"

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

    std::cout << "test_topology PASSED\n";
    return 0;
}
