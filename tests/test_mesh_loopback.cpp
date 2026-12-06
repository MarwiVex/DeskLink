#include "network/peer_manager.h"
#include "protocol/serializer.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;

    NetworkSettings cfg_a;
    cfg_a.local_peer_id = "peer_alpha_00001";
    cfg_a.hostname = "ALPHA";
    cfg_a.pairing_pin = "991122";
    cfg_a.realtime_port = 34800;
    cfg_a.discovery_port = 34801;
    cfg_a.bulk_port = 34802;
    cfg_a.auto_discovery = false;

    NetworkSettings cfg_b;
    cfg_b.local_peer_id = "peer_beta_000002";
    cfg_b.hostname = "BETA";
    cfg_b.pairing_pin = "991122";
    cfg_b.realtime_port = 34810;
    cfg_b.discovery_port = 34811;
    cfg_b.bulk_port = 34812;
    cfg_b.auto_discovery = false;

    std::atomic<bool> connected_a{false}, connected_b{false};
    std::atomic<bool> got_rt_mouse{false}, got_ctrl_key{false}, got_bulk_clip{false};

    PeerManager pm_a, pm_b;

    CHECK(pm_a.start(
        cfg_a, {{1, "M1", 0, 0, 1920, 1080, 96, true}},
        [](const PeerId&, MsgType, const std::vector<uint8_t>&) {},
        [](const PeerId&, MsgType, const std::vector<uint8_t>&) {},
        [](const PeerId&, MsgType, const std::vector<uint8_t>&) {},
        [&](const PeerId&, const PeerRuntimeInfo& info) {
            if (info.state == PeerConnectionState::Connected) connected_a = true;
        }));

    CHECK(pm_b.start(
        cfg_b, {{1, "M2", 0, 0, 2560, 1440, 144, true}},
        [&](const PeerId&, MsgType mt, const std::vector<uint8_t>& f) {
            if (mt == MsgType::MouseMoveAbs) {
                MouseMoveAbsMsg m;
                if (deserialize(f.data(), f.size(), m) && m.seq == 777) got_rt_mouse = true;
            }
        },
        [&](const PeerId&, MsgType mt, const std::vector<uint8_t>& f) {
            if (mt == MsgType::KeyEvent) {
                KeyEventMsg k;
                if (deserialize(f.data(), f.size(), k) && k.vk_code == 'Z') got_ctrl_key = true;
            }
        },
        [&](const PeerId&, MsgType mt, const std::vector<uint8_t>& f) {
            if (mt == MsgType::ClipboardPayload) {
                ClipboardPayloadMsg c;
                if (deserialize(f.data(), f.size(), c) &&
                    std::string(c.data.begin(), c.data.end()) == "MeshOK") {
                    got_bulk_clip = true;
                }
            }
        },
        [&](const PeerId&, const PeerRuntimeInfo& info) {
            if (info.state == PeerConnectionState::Connected) connected_b = true;
        }));

    pm_a.connect_manual_peer("127.0.0.1", cfg_b.realtime_port);

    for (int i = 0; i < 60 && !(connected_a && connected_b); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(connected_a && connected_b);

    // Wait briefly for bulk outbound channel
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    // Send on all 3 encrypted planes
    MouseMoveAbsMsg mv{777, 0.5f, 0.5f, 1280, 720, 12345};
    CHECK(pm_a.send_realtime(cfg_b.local_peer_id, serialize(mv)));

    KeyEventMsg ke{'Z', 0x2C, true, false};
    CHECK(pm_a.send_control(cfg_b.local_peer_id, serialize(ke)));

    ClipboardPayloadMsg cp;
    cp.hash_prefix = 999;
    cp.format = ClipboardFormatType::TextUtf8;
    const std::string s = "MeshOK";
    cp.data.assign(s.begin(), s.end());
    CHECK(pm_a.send_bulk(cfg_b.local_peer_id, serialize(cp)));

    for (int i = 0; i < 60 && !(got_rt_mouse && got_ctrl_key && got_bulk_clip); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(got_rt_mouse);
    CHECK(got_ctrl_key);
    CHECK(got_bulk_clip);

    pm_a.stop();
    pm_b.stop();

    std::cout << "test_mesh_loopback PASSED\n";
    return 0;
}
