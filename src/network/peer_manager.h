#pragma once

#include "common/config.h"
#include "common/types.h"
#include "crypto/crypto_engine.h"
#include "crypto/identity_store.h"
#include "network/discovery.h"
#include "network/mdns.h"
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
 * Symmetric P2P Mesh manager (Dual-Stack IPv4/IPv6):
 * - UDP Broadcast Discovery + native RFC 6762/6763 mDNS (_desklink._udp.local)
 * - Ephemeral ECDH P-256 + Persistent ECDSA P-256 TOFU + PIN fallback on first pair
 * - 3-Plane Encrypted Transport (Realtime UDP, Control TCP, Bulk TCP)
 * - Exponential backoff reconnect & sleep/resume network reset
 */
class PeerManager {
public:
    PeerManager() = default;
    ~PeerManager();

    bool start(const NetworkSettings& settings,
               const std::vector<MonitorRect>& local_monitors,
               IdentityStore* identity_store,
               FrameCallback on_realtime,
               FrameCallback on_control,
               FrameCallback on_bulk,
               PeerStateCallback on_peer_state);

    void stop();

    // Rebinds UDP/TCP sockets and resets manual peer backoff (used on WM_POWERBROADCAST / IP change)
    void reset_network(bool drop_active_sessions = true);

    void update_local_monitors(const std::vector<MonitorRect>& monitors);
    void update_settings(const NetworkSettings& settings);
    void set_bulk_bandwidth_limit_mbps(uint32_t mbps);

    void connect_manual_peer(const std::string& ip, uint16_t realtime_port);

    bool send_realtime(const PeerId& peer_id, const std::vector<uint8_t>& frame);
    bool send_control(const PeerId& peer_id, const std::vector<uint8_t>& frame);
    bool send_bulk(const PeerId& peer_id, const std::vector<uint8_t>& frame);

    void broadcast_control(const std::vector<uint8_t>& frame);

    void record_fec_recovery(const PeerId& peer_id);
    void update_audio_metrics(const PeerId& peer_id, double jitter_depth_ms, double e2e_latency_ms);
    bool get_peer_telemetry(const PeerId& peer_id, double& out_rtt_ms, double& out_loss_pct) const;
    bool is_peer_connected(const PeerId& peer_id) const;

    std::vector<PeerRuntimeInfo> peers() const;
    std::vector<float> peer_rtt_history(const PeerId& id) const;
    std::vector<float> peer_jitter_history(const PeerId& id) const;

private:
    struct PeerSession;
    struct ManualBackoffState {
        uint64_t next_retry_us = 0;
        uint32_t backoff_sec = 1;
    };

    bool bind_sockets();
    void close_sockets();
    void start_discovery_and_mdns();
    void spawn_worker(std::function<void()> fn);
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
    void on_mdns_peer(const MdnsPeerRecord& rec);
    void notify_state(const std::shared_ptr<PeerSession>& sess);
    void connect_bulk_outbound(std::shared_ptr<PeerSession> sess, std::string target_ip = {});

    NetworkSettings settings_;
    std::vector<MonitorRect> local_monitors_;
    IdentityStore* identity_store_ = nullptr;
    IdentityStore fallback_identity_;
    std::array<uint8_t, 6> local_mac_{};
    bool has_local_mac_ = false;
    uint64_t local_tag_ = 0;

    FrameCallback on_realtime_;
    FrameCallback on_control_;
    FrameCallback on_bulk_;
    PeerStateCallback on_peer_state_;

    DiscoveryService discovery_;
    MdnsService mdns_;
    std::atomic<bool> running_{false};
    std::atomic<int> active_workers_{0};
    std::atomic<uint32_t> bulk_limit_mbps_{0};
    std::atomic<bool> dscp_qos_{true};

    std::mutex sock_lifecycle_mutex_;
    std::mutex reset_mutex_;
    uint64_t last_reset_ms_ = 0;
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
    std::map<std::string, ManualBackoffState> manual_backoff_;
    mutable std::mutex config_mutex_;
};

} // namespace desklink
