#pragma once

#include "common/config.h"
#include "common/types.h"
#include "crypto/crypto_engine.h"
#include "network/discovery.h"
#include "network/telemetry.h"
#include "protocol/messages.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace desklink {

using FrameCallback = std::function<void(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame)>;
using PeerStateCallback = std::function<void(const PeerId& peer_id, const PeerRuntimeInfo& info)>;

/**
 * Symmetric P2P Mesh manager handling:
 * - UDP Discovery & manual IP peers (no 4-PC cap)
 * - ECDH P-256 + PIN mutual authentication
 * - 3-Plane Encrypted Transport (Realtime UDP, Control TCP, Bulk TCP)
 * - RTT/Jitter/Loss telemetry & auto-reconnect
 */
class PeerManager {
public:
    PeerManager() = default;
    ~PeerManager();

    bool start(const NetworkSettings& settings,
               const std::vector<MonitorRect>& local_monitors,
               FrameCallback on_realtime,
               FrameCallback on_control,
               FrameCallback on_bulk,
               PeerStateCallback on_peer_state);

    void stop();

    void update_local_monitors(const std::vector<MonitorRect>& monitors);
    void update_settings(const NetworkSettings& settings);
    void set_bulk_bandwidth_limit_mbps(uint32_t mbps);

    // Explicitly add/connect to a peer by IP & port
    void connect_manual_peer(const std::string& ip, uint16_t realtime_port);

    // Send on the 3 planes
    bool send_realtime(const PeerId& peer_id, const std::vector<uint8_t>& frame);
    bool send_control(const PeerId& peer_id, const std::vector<uint8_t>& frame);
    bool send_bulk(const PeerId& peer_id, const std::vector<uint8_t>& frame);

    void broadcast_control(const std::vector<uint8_t>& frame);

    std::vector<PeerRuntimeInfo> peers() const;
    std::vector<float> peer_rtt_history(const PeerId& id) const;
    std::vector<float> peer_jitter_history(const PeerId& id) const;

private:
    struct PeerSession;

    void accept_control_loop();
    void accept_bulk_loop();
    void udp_recv_loop();
    void maintenance_loop();

    void handle_control_connection(uintptr_t sock, const std::string& remote_ip, bool outbound, uint16_t target_port);
    void handle_bulk_connection(uintptr_t sock, const std::string& remote_ip, bool outbound, const PeerId& known_peer_id);
    void reader_control_loop(std::shared_ptr<PeerSession> sess, uintptr_t sock);
    void reader_bulk_loop(std::shared_ptr<PeerSession> sess, uintptr_t sock);

    std::shared_ptr<PeerSession> get_or_create_session(const PeerId& id);
    std::shared_ptr<PeerSession> find_session_by_tag(uint64_t tag) const;
    void on_discovered_peer(const DiscoveredPeer& dp);
    void notify_state(const std::shared_ptr<PeerSession>& sess);
    void connect_bulk_outbound(std::shared_ptr<PeerSession> sess);

    NetworkSettings settings_;
    std::vector<MonitorRect> local_monitors_;
    std::array<uint8_t, 6> local_mac_{};
    bool has_local_mac_ = false;
    uint64_t local_tag_ = 0;

    FrameCallback on_realtime_;
    FrameCallback on_control_;
    FrameCallback on_bulk_;
    PeerStateCallback on_peer_state_;

    DiscoveryService discovery_;
    std::atomic<bool> running_{false};
    std::atomic<uint32_t> bulk_limit_mbps_{0};

    uintptr_t udp_sock_ = ~uintptr_t(0);
    uintptr_t tcp_ctrl_listen_ = ~uintptr_t(0);
    uintptr_t tcp_bulk_listen_ = ~uintptr_t(0);

    std::thread ctrl_accept_thread_;
    std::thread bulk_accept_thread_;
    std::thread udp_thread_;
    std::thread maint_thread_;

    mutable std::mutex sessions_mutex_;
    std::map<PeerId, std::shared_ptr<PeerSession>> sessions_;
    std::map<uint64_t, PeerId> tag_to_peer_;
    std::mutex config_mutex_;
};

} // namespace desklink
