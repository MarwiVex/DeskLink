#include "crypto/identity_store.h"
#include "network/peer_manager.h"
#include "protocol/serializer.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;
    namespace fs = std::filesystem;

    // Isolated high ports (>= 35800) so live DeskLink instances (24800-24802) are untouched
    const fs::path dir_a = fs::temp_directory_path() / "desklink_v2_mesh_a";
    const fs::path dir_b = fs::temp_directory_path() / "desklink_v2_mesh_b";
    std::error_code ec;
    fs::remove_all(dir_a, ec);
    fs::remove_all(dir_b, ec);

    IdentityStore store_a, store_b;
    CHECK(store_a.init(dir_a.string()));
    CHECK(store_b.init(dir_b.string()));

    NetworkSettings cfg_a;
    cfg_a.local_peer_id = "peer_alpha_v2001";
    cfg_a.hostname = "ALPHA-V2";
    cfg_a.pairing_pin = "991122";
    cfg_a.realtime_port = 35800;
    cfg_a.discovery_port = 35801;
    cfg_a.bulk_port = 35802;
    cfg_a.auto_discovery = false;
    cfg_a.mdns_enabled = false;
    cfg_a.ipv6_enabled = true;
    cfg_a.tofu_require_pin_first_pair = true;

    NetworkSettings cfg_b;
    cfg_b.local_peer_id = "peer_beta_v20002";
    cfg_b.hostname = "BETA-V2";
    cfg_b.pairing_pin = "991122";
    cfg_b.realtime_port = 35820;
    cfg_b.discovery_port = 35821;
    cfg_b.bulk_port = 35822;
    cfg_b.auto_discovery = false;
    cfg_b.mdns_enabled = false;
    cfg_b.ipv6_enabled = true;
    cfg_b.tofu_require_pin_first_pair = true;

    // Phase 1: First-time pair via PIN + IPv4 loopback -> establishes TOFU keys
    {
        std::atomic<bool> connected_a{false}, connected_b{false};
        std::atomic<bool> got_rt_mouse{false}, got_ctrl_key{false}, got_bulk_clip{false};

        PeerManager pm_a, pm_b;
        CHECK(pm_a.start(
            cfg_a, {{1, "M1", 0, 0, 1920, 1080, 96, true}}, &store_a,
            [](const PeerId&, MsgType, const std::vector<uint8_t>&) {},
            [](const PeerId&, MsgType, const std::vector<uint8_t>&) {},
            [](const PeerId&, MsgType, const std::vector<uint8_t>&) {},
            [&](const PeerId&, const PeerRuntimeInfo& info) {
                if (info.state == PeerConnectionState::Connected) connected_a = true;
            }));

        CHECK(pm_b.start(
            cfg_b, {{1, "M2", 0, 0, 2560, 1440, 144, true}}, &store_b,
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
                        c.format == ClipboardFormatType::TextUtf8 &&
                        std::string(c.data.begin(), c.data.end()) == "MeshV2OK") {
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
        std::this_thread::sleep_for(std::chrono::milliseconds(150));

        MouseMoveAbsMsg mv{777, 0.5f, 0.5f, 1280, 720, true, 12345};
        CHECK(pm_a.send_realtime(cfg_b.local_peer_id, serialize(mv)));

        KeyEventMsg ke{'Z', 0x2C, true, false};
        CHECK(pm_a.send_control(cfg_b.local_peer_id, serialize(ke)));

        ClipboardPayloadMsg cp;
        cp.hash_prefix = 999;
        cp.format = ClipboardFormatType::TextUtf8;
        const std::string s = "MeshV2OK";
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
    }

    // Verify both IdentityStores pinned each other
    CHECK(!store_a.trusted_peers().empty());
    CHECK(!store_b.trusted_peers().empty());

    // Phase 2: Reconnect over Dual-Stack IPv6 "::1" using TOFU ECDSA signature + Bulk challenge-response (different PIN allowed once trusted)
    {
        cfg_a.pairing_pin = "111111";
        cfg_b.pairing_pin = "222222";
        std::atomic<bool> tofu_conn_a{false}, tofu_conn_b{false};
        std::atomic<bool> tofu_flag_a{false};
        std::atomic<bool> got_phase2_rt{false}, got_phase2_ctrl{false}, got_phase2_bulk{false};

        PeerManager pm_a2, pm_b2;
        CHECK(pm_a2.start(
            cfg_a, {{1, "M1", 0, 0, 1920, 1080, 96, true}}, &store_a,
            [](const PeerId&, MsgType, const std::vector<uint8_t>&) {},
            [](const PeerId&, MsgType, const std::vector<uint8_t>&) {},
            [](const PeerId&, MsgType, const std::vector<uint8_t>&) {},
            [&](const PeerId&, const PeerRuntimeInfo& info) {
                if (info.state == PeerConnectionState::Connected) {
                    tofu_conn_a = true;
                    if (info.trusted_by_tofu) tofu_flag_a = true;
                }
            }));

        CHECK(pm_b2.start(
            cfg_b, {{1, "M2", 0, 0, 2560, 1440, 144, true}}, &store_b,
            [&](const PeerId&, MsgType mt, const std::vector<uint8_t>& f) {
                if (mt == MsgType::MouseMoveAbs) {
                    MouseMoveAbsMsg m;
                    if (deserialize(f.data(), f.size(), m) && m.seq == 888) got_phase2_rt = true;
                }
            },
            [&](const PeerId&, MsgType mt, const std::vector<uint8_t>& f) {
                if (mt == MsgType::KeyEvent) {
                    KeyEventMsg k;
                    if (deserialize(f.data(), f.size(), k) && k.vk_code == 'Q') got_phase2_ctrl = true;
                }
            },
            [&](const PeerId&, MsgType mt, const std::vector<uint8_t>& f) {
                if (mt == MsgType::ClipboardPayload) {
                    ClipboardPayloadMsg c;
                    if (deserialize(f.data(), f.size(), c) &&
                        c.format == ClipboardFormatType::TextUtf8 &&
                        std::string(c.data.begin(), c.data.end()) == "Phase2BulkOK") {
                        got_phase2_bulk = true;
                    }
                }
            },
            [&](const PeerId&, const PeerRuntimeInfo& info) {
                if (info.state == PeerConnectionState::Connected) tofu_conn_b = true;
            }));

        pm_a2.connect_manual_peer("::1", cfg_b.realtime_port);
        for (int i = 0; i < 60 && !(tofu_conn_a && tofu_conn_b); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(tofu_conn_a && tofu_conn_b);
        CHECK(tofu_flag_a);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));

        MouseMoveAbsMsg mv2{888, 0.25f, 0.75f, 640, 1080, true, 54321};
        CHECK(pm_a2.send_realtime(cfg_b.local_peer_id, serialize(mv2)));

        KeyEventMsg ke2{'Q', 0x10, true, false};
        CHECK(pm_a2.send_control(cfg_b.local_peer_id, serialize(ke2)));

        ClipboardPayloadMsg cp2;
        cp2.hash_prefix = 1001;
        cp2.format = ClipboardFormatType::TextUtf8;
        const std::string s2 = "Phase2BulkOK";
        cp2.data.assign(s2.begin(), s2.end());
        CHECK(pm_a2.send_bulk(cfg_b.local_peer_id, serialize(cp2)));

        for (int i = 0; i < 60 && !(got_phase2_rt && got_phase2_ctrl && got_phase2_bulk); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(got_phase2_rt);
        CHECK(got_phase2_ctrl);
        CHECK(got_phase2_bulk);

        pm_a2.stop();
        pm_b2.stop();
    }

    fs::remove_all(dir_a, ec);
    fs::remove_all(dir_b, ec);

    std::cout << "test_mesh_loopback PASSED\n";
    return 0;
}
