#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "network/peer_manager.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "network/transport.h"
#include "protocol/serializer.h"

#include <chrono>
#include <cstring>

namespace desklink {

struct PeerManager::PeerSession {
    PeerRuntimeInfo info;
    uint64_t tag = 0;

    PeerCipher realtime_cipher;
    PeerCipher bulk_cipher;
    std::vector<uint8_t> bulk_auth_secret;

    std::atomic<uint64_t> ctrl_tx_seq{1};
    std::atomic<uint64_t> udp_tx_seq{1};
    std::atomic<uint64_t> bulk_tx_seq{1};

    std::mutex ctrl_sock_mutex;
    uintptr_t ctrl_sock = ~uintptr_t(0);

    std::mutex bulk_sock_mutex;
    uintptr_t bulk_sock = ~uintptr_t(0);

    std::mutex udp_addr_mutex;
    sockaddr_in udp_addr{};
    bool has_udp_addr = false;

    PeerTelemetry telemetry;
    uint64_t last_connect_attempt_us = 0;
    uint64_t last_seen_us = 0;
    uint32_t next_ping_id = 1;
    std::mutex ping_mutex;
    std::map<uint32_t, uint64_t> pending_pings;
};

PeerManager::~PeerManager() {
    stop();
}

bool PeerManager::start(const NetworkSettings& settings,
                        const std::vector<MonitorRect>& local_monitors,
                        FrameCallback on_realtime,
                        FrameCallback on_control,
                        FrameCallback on_bulk,
                        PeerStateCallback on_peer_state) {
    stop();
    ensure_winsock();

    settings_ = settings;
    local_monitors_ = local_monitors;
    local_tag_ = compute_peer_tag(settings.local_peer_id);
    has_local_mac_ = get_primary_mac_address(local_mac_);
    on_realtime_ = std::move(on_realtime);
    on_control_ = std::move(on_control);
    on_bulk_ = std::move(on_bulk);
    on_peer_state_ = std::move(on_peer_state);

    // 1. Bind Realtime UDP socket
    SOCKET us = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (us == INVALID_SOCKET) {
        log_error("PeerManager: failed to create UDP socket");
        return false;
    }
    configure_udp_socket(static_cast<uintptr_t>(us), settings_.dscp_qos);
    DWORD rcv_to = 100;
    setsockopt(us, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_to), sizeof(rcv_to));
    sockaddr_in uaddr{};
    uaddr.sin_family = AF_INET;
    uaddr.sin_addr.s_addr = INADDR_ANY;
    uaddr.sin_port = htons(settings_.realtime_port);
    if (bind(us, reinterpret_cast<const sockaddr*>(&uaddr), sizeof(uaddr)) == SOCKET_ERROR) {
        log_error("PeerManager: UDP bind failed on port " + std::to_string(settings_.realtime_port));
        closesocket(us);
        return false;
    }
    udp_sock_ = static_cast<uintptr_t>(us);

    // 2. Bind Control TCP listener
    auto create_listener = [](uint16_t port) -> uintptr_t {
        SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (ls == INVALID_SOCKET) return ~uintptr_t(0);
        BOOL reuse = TRUE;
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(port);
        if (bind(ls, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
            listen(ls, 16) == SOCKET_ERROR) {
            closesocket(ls);
            return ~uintptr_t(0);
        }
        return static_cast<uintptr_t>(ls);
    };

    tcp_ctrl_listen_ = create_listener(settings_.realtime_port);
    tcp_bulk_listen_ = create_listener(settings_.bulk_port);
    if (tcp_ctrl_listen_ == ~uintptr_t(0) || tcp_bulk_listen_ == ~uintptr_t(0)) {
        log_error("PeerManager: TCP bind/listen failed");
        stop();
        return false;
    }

    running_ = true;
    ctrl_accept_thread_ = std::thread(&PeerManager::accept_control_loop, this);
    bulk_accept_thread_ = std::thread(&PeerManager::accept_bulk_loop, this);
    udp_thread_ = std::thread(&PeerManager::udp_recv_loop, this);
    maint_thread_ = std::thread(&PeerManager::maintenance_loop, this);

    // 3. Start Discovery if enabled
    if (settings_.auto_discovery) {
        DiscoveryBeaconMsg beacon;
        beacon.peer_id = settings_.local_peer_id;
        beacon.hostname = settings_.hostname;
        beacon.realtime_port = settings_.realtime_port;
        beacon.bulk_port = settings_.bulk_port;
        beacon.has_mac = has_local_mac_;
        beacon.mac = local_mac_;
        beacon.monitors = local_monitors_;
        discovery_.start(settings_.discovery_port, beacon,
                         [this](const DiscoveredPeer& dp) { on_discovered_peer(dp); });
    }

    log_info("PeerManager started on ports RT=" + std::to_string(settings_.realtime_port) +
             " Bulk=" + std::to_string(settings_.bulk_port));
    return true;
}

void PeerManager::stop() {
    running_ = false;
    discovery_.stop();

    auto close_sock = [](uintptr_t& s) {
        if (s != ~uintptr_t(0)) {
            shutdown(static_cast<SOCKET>(s), SD_BOTH);
            closesocket(static_cast<SOCKET>(s));
            s = ~uintptr_t(0);
        }
    };
    close_sock(udp_sock_);
    close_sock(tcp_ctrl_listen_);
    close_sock(tcp_bulk_listen_);

    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        for (auto& [id, sess] : sessions_) {
            {
                std::lock_guard<std::mutex> sl(sess->ctrl_sock_mutex);
                close_sock(sess->ctrl_sock);
            }
            {
                std::lock_guard<std::mutex> bl(sess->bulk_sock_mutex);
                close_sock(sess->bulk_sock);
            }
            sess->info.state = PeerConnectionState::Disconnected;
        }
    }

    if (ctrl_accept_thread_.joinable()) ctrl_accept_thread_.join();
    if (bulk_accept_thread_.joinable()) bulk_accept_thread_.join();
    if (udp_thread_.joinable()) udp_thread_.join();
    if (maint_thread_.joinable()) maint_thread_.join();
}

void PeerManager::update_local_monitors(const std::vector<MonitorRect>& monitors) {
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        local_monitors_ = monitors;
    }
    DiscoveryBeaconMsg beacon;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        beacon.peer_id = settings_.local_peer_id;
        beacon.hostname = settings_.hostname;
        beacon.realtime_port = settings_.realtime_port;
        beacon.bulk_port = settings_.bulk_port;
        beacon.has_mac = has_local_mac_;
        beacon.mac = local_mac_;
        beacon.monitors = local_monitors_;
    }
    discovery_.update_beacon(beacon);

    TopologyUpdateMsg upd;
    upd.peer_id = beacon.peer_id;
    upd.monitors = monitors;
    broadcast_control(serialize(upd));
}

void PeerManager::update_settings(const NetworkSettings& settings) {
    std::lock_guard<std::mutex> lock(config_mutex_);
    settings_ = settings;
}

void PeerManager::set_bulk_bandwidth_limit_mbps(uint32_t mbps) {
    bulk_limit_mbps_ = mbps;
}

std::shared_ptr<PeerManager::PeerSession> PeerManager::get_or_create_session(const PeerId& id) {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    auto it = sessions_.find(id);
    if (it != sessions_.end()) return it->second;
    auto sess = std::make_shared<PeerSession>();
    sess->info.id = id;
    sess->tag = compute_peer_tag(id);
    sessions_[id] = sess;
    tag_to_peer_[sess->tag] = id;
    return sess;
}

std::shared_ptr<PeerManager::PeerSession> PeerManager::find_session_by_tag(uint64_t tag) const {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    auto it = tag_to_peer_.find(tag);
    if (it == tag_to_peer_.end()) return nullptr;
    auto sit = sessions_.find(it->second);
    return sit != sessions_.end() ? sit->second : nullptr;
}

void PeerManager::notify_state(const std::shared_ptr<PeerSession>& sess) {
    if (on_peer_state_) {
        on_peer_state_(sess->info.id, sess->info);
    }
}

void PeerManager::on_discovered_peer(const DiscoveredPeer& dp) {
    auto sess = get_or_create_session(dp.peer_id);
    bool need_connect = false;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        sess->info.hostname = dp.hostname;
        sess->info.ip = dp.ip;
        sess->info.realtime_port = dp.realtime_port;
        sess->info.bulk_port = dp.bulk_port;
        if (dp.has_mac) {
            sess->info.mac = dp.mac;
            sess->info.has_mac = true;
        }
        sess->info.monitors = dp.monitors;
        sess->last_seen_us = qpc_now_us();

        if (sess->info.state == PeerConnectionState::Disconnected) {
            // Deterministic tie-breaker for auto-discovery: smaller peer_id initiates
            if (settings_.local_peer_id < dp.peer_id) {
                const uint64_t now = qpc_now_us();
                if (now - sess->last_connect_attempt_us > 2'000'000ULL) {
                    sess->last_connect_attempt_us = now;
                    sess->info.state = PeerConnectionState::Handshaking;
                    need_connect = true;
                }
            }
        }
    }

    // Update UDP destination address
    {
        std::lock_guard<std::mutex> ul(sess->udp_addr_mutex);
        if (!sess->has_udp_addr) {
            sess->udp_addr.sin_family = AF_INET;
            sess->udp_addr.sin_port = htons(dp.realtime_port);
            inet_pton(AF_INET, dp.ip.c_str(), &sess->udp_addr.sin_addr);
            sess->has_udp_addr = true;
        }
    }

    if (need_connect) {
        std::thread([this, ip = dp.ip, port = dp.realtime_port]() {
            connect_manual_peer(ip, port);
        }).detach();
    }
}

void PeerManager::connect_manual_peer(const std::string& ip, uint16_t realtime_port) {
    ensure_winsock();
    if (!running_) return;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return;
    configure_tcp_low_latency(static_cast<uintptr_t>(s), true);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(realtime_port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
        closesocket(s);
        return;
    }

    if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(s);
        return;
    }

    std::thread(&PeerManager::handle_control_connection, this,
                static_cast<uintptr_t>(s), ip, true, realtime_port).detach();
}

void PeerManager::accept_control_loop() {
    SOCKET ls = static_cast<SOCKET>(tcp_ctrl_listen_);
    while (running_) {
        sockaddr_in from{};
        int flen = sizeof(from);
        SOCKET client = accept(ls, reinterpret_cast<sockaddr*>(&from), &flen);
        if (client == INVALID_SOCKET) {
            if (!running_) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        char ip_str[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &from.sin_addr, ip_str, sizeof(ip_str));
        configure_tcp_low_latency(static_cast<uintptr_t>(client), true);
        std::thread(&PeerManager::handle_control_connection, this,
                    static_cast<uintptr_t>(client), std::string(ip_str), false, static_cast<uint16_t>(0)).detach();
    }
}

void PeerManager::accept_bulk_loop() {
    SOCKET ls = static_cast<SOCKET>(tcp_bulk_listen_);
    while (running_) {
        sockaddr_in from{};
        int flen = sizeof(from);
        SOCKET client = accept(ls, reinterpret_cast<sockaddr*>(&from), &flen);
        if (client == INVALID_SOCKET) {
            if (!running_) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        char ip_str[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &from.sin_addr, ip_str, sizeof(ip_str));
        std::thread(&PeerManager::handle_bulk_connection, this,
                    static_cast<uintptr_t>(client), std::string(ip_str), false, PeerId{}).detach();
    }
}

void PeerManager::handle_control_connection(uintptr_t sock, const std::string& remote_ip,
                                            bool outbound, uint16_t /*target_port*/) {
    auto close_and_exit = [&]() {
        closesocket(static_cast<SOCKET>(sock));
    };

    NetworkSettings cfg_copy;
    std::vector<MonitorRect> mons_copy;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        cfg_copy = settings_;
        mons_copy = local_monitors_;
    }

    CryptoEngine ecdh;
    std::vector<uint8_t> local_pub;
    if (!ecdh.generate_ecdh_keypair(local_pub)) {
        close_and_exit();
        return;
    }

    HandshakeHelloMsg local_hello;
    local_hello.peer_id = cfg_copy.local_peer_id;
    local_hello.hostname = cfg_copy.hostname;
    local_hello.realtime_port = cfg_copy.realtime_port;
    local_hello.bulk_port = cfg_copy.bulk_port;
    local_hello.has_mac = has_local_mac_;
    local_hello.mac = local_mac_;
    local_hello.ecdh_public_blob = local_pub;
    local_hello.monitors = mons_copy;

    HandshakeHelloMsg remote_hello;
    std::vector<uint8_t> frame;

    if (outbound) {
        if (!send_tcp_frame(sock, serialize(local_hello)) ||
            !recv_tcp_frame(sock, frame, 65536) ||
            !deserialize(frame.data(), frame.size(), remote_hello)) {
            close_and_exit();
            return;
        }
    } else {
        if (!recv_tcp_frame(sock, frame, 65536) ||
            !deserialize(frame.data(), frame.size(), remote_hello) ||
            !send_tcp_frame(sock, serialize(local_hello))) {
            close_and_exit();
            return;
        }
    }

    if (remote_hello.peer_id.empty() || remote_hello.peer_id == cfg_copy.local_peer_id) {
        close_and_exit();
        return;
    }

    std::vector<uint8_t> shared_secret;
    if (!ecdh.derive_shared_secret(remote_hello.ecdh_public_blob, shared_secret)) {
        close_and_exit();
        return;
    }

    const auto& client_pub = outbound ? local_pub : remote_hello.ecdh_public_blob;
    const auto& server_pub = outbound ? remote_hello.ecdh_public_blob : local_pub;

    const auto local_proof = CryptoEngine::compute_pin_proof(
        cfg_copy.pairing_pin, client_pub, server_pub, cfg_copy.local_peer_id);
    const auto expected_remote_proof = CryptoEngine::compute_pin_proof(
        cfg_copy.pairing_pin, client_pub, server_pub, remote_hello.peer_id);

    HandshakeVerifyMsg verify_msg;
    verify_msg.peer_id = cfg_copy.local_peer_id;
    verify_msg.pin_proof = local_proof;

    HandshakeVerifyMsg remote_verify;
    if (outbound) {
        if (!send_tcp_frame(sock, serialize(verify_msg)) ||
            !recv_tcp_frame(sock, frame, 4096) ||
            !deserialize(frame.data(), frame.size(), remote_verify)) {
            close_and_exit();
            return;
        }
    } else {
        if (!recv_tcp_frame(sock, frame, 4096) ||
            !deserialize(frame.data(), frame.size(), remote_verify) ||
            !send_tcp_frame(sock, serialize(verify_msg))) {
            close_and_exit();
            return;
        }
    }

    const bool pin_ok = CryptoEngine::constant_time_equal(
        remote_verify.pin_proof.data(), expected_remote_proof.data(), 32);

    HandshakeResultMsg res;
    res.accepted = pin_ok;
    res.reason = pin_ok ? "OK" : "Invalid pairing PIN";
    send_tcp_frame(sock, serialize(res));

    HandshakeResultMsg remote_res;
    if (!recv_tcp_frame(sock, frame, 4096) ||
        !deserialize(frame.data(), frame.size(), remote_res)) {
        close_and_exit();
        return;
    }

    auto sess = get_or_create_session(remote_hello.peer_id);
    if (!pin_ok || !remote_res.accepted) {
        sess->info.hostname = remote_hello.hostname;
        sess->info.ip = remote_ip;
        sess->info.state = PeerConnectionState::AuthFailed;
        notify_state(sess);
        log_warn("Handshake rejected for peer " + remote_hello.hostname + " (" + remote_ip + ")");
        close_and_exit();
        return;
    }

    // Derive disjoint realtime & bulk session keys
    const SessionKeys rt_keys = CryptoEngine::derive_session_keys(
        shared_secret, cfg_copy.pairing_pin + ":RT", cfg_copy.local_peer_id, remote_hello.peer_id);
    const SessionKeys bulk_keys = CryptoEngine::derive_session_keys(
        shared_secret, cfg_copy.pairing_pin + ":BULK", cfg_copy.local_peer_id, remote_hello.peer_id);

    if (!sess->realtime_cipher.init(rt_keys) || !sess->bulk_cipher.init(bulk_keys)) {
        close_and_exit();
        return;
    }
    sess->bulk_auth_secret = shared_secret;
    sess->ctrl_tx_seq = 1;
    sess->udp_tx_seq = 1;
    sess->bulk_tx_seq = 1;

    {
        std::lock_guard<std::mutex> sl(sess->ctrl_sock_mutex);
        if (sess->ctrl_sock != ~uintptr_t(0)) {
            closesocket(static_cast<SOCKET>(sess->ctrl_sock));
        }
        sess->ctrl_sock = sock;
    }

    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        sess->info.hostname = remote_hello.hostname;
        sess->info.ip = remote_ip;
        sess->info.realtime_port = remote_hello.realtime_port;
        sess->info.bulk_port = remote_hello.bulk_port;
        if (remote_hello.has_mac) {
            sess->info.mac = remote_hello.mac;
            sess->info.has_mac = true;
        }
        sess->info.monitors = remote_hello.monitors;
        sess->info.state = PeerConnectionState::Connected;
        sess->last_seen_us = qpc_now_us();
    }

    {
        std::lock_guard<std::mutex> ul(sess->udp_addr_mutex);
        sess->udp_addr.sin_family = AF_INET;
        sess->udp_addr.sin_port = htons(remote_hello.realtime_port);
        inet_pton(AF_INET, remote_ip.c_str(), &sess->udp_addr.sin_addr);
        sess->has_udp_addr = true;
    }

    log_info("Connected & encrypted P2P session with " + remote_hello.hostname + " (" + remote_ip + ")");
    notify_state(sess);

    // Outbound initiator also establishes Bulk TCP channel
    if (outbound) {
        std::thread(&PeerManager::connect_bulk_outbound, this, sess).detach();
    }

    reader_control_loop(sess, sock);
}

void PeerManager::connect_bulk_outbound(std::shared_ptr<PeerSession> sess) {
    if (!running_) return;
    SOCKET bs = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (bs == INVALID_SOCKET) return;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(sess->info.bulk_port);
    if (inet_pton(AF_INET, sess->info.ip.c_str(), &addr.sin_addr) != 1 ||
        connect(bs, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(bs);
        return;
    }
    handle_bulk_connection(static_cast<uintptr_t>(bs), sess->info.ip, true, sess->info.id);
}

void PeerManager::handle_bulk_connection(uintptr_t sock, const std::string& /*remote_ip*/,
                                         bool outbound, const PeerId& known_peer_id) {
    auto close_bulk = [&]() {
        closesocket(static_cast<SOCKET>(sock));
    };

    std::string local_id;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        local_id = settings_.local_peer_id;
    }

    std::shared_ptr<PeerSession> sess;
    if (outbound) {
        sess = get_or_create_session(known_peer_id);
        HandshakeVerifyMsg auth;
        auth.peer_id = local_id;
        auth.pin_proof = CryptoEngine::hmac_sha256(
            sess->bulk_auth_secret.data(), sess->bulk_auth_secret.size(),
            reinterpret_cast<const uint8_t*>(local_id.data()), local_id.size());
        if (!send_tcp_frame(sock, serialize(auth))) {
            close_bulk();
            return;
        }
    } else {
        std::vector<uint8_t> frame;
        HandshakeVerifyMsg auth;
        if (!recv_tcp_frame(sock, frame, 4096) ||
            !deserialize(frame.data(), frame.size(), auth)) {
            close_bulk();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(sessions_mutex_);
            auto it = sessions_.find(auth.peer_id);
            if (it == sessions_.end()) {
                close_bulk();
                return;
            }
            sess = it->second;
        }
        const auto expected = CryptoEngine::hmac_sha256(
            sess->bulk_auth_secret.data(), sess->bulk_auth_secret.size(),
            reinterpret_cast<const uint8_t*>(auth.peer_id.data()), auth.peer_id.size());
        if (!CryptoEngine::constant_time_equal(auth.pin_proof.data(), expected.data(), 32)) {
            close_bulk();
            return;
        }
    }

    {
        std::lock_guard<std::mutex> bl(sess->bulk_sock_mutex);
        if (sess->bulk_sock != ~uintptr_t(0)) {
            closesocket(static_cast<SOCKET>(sess->bulk_sock));
        }
        sess->bulk_sock = sock;
    }

    reader_bulk_loop(sess, sock);
}

void PeerManager::reader_control_loop(std::shared_ptr<PeerSession> sess, uintptr_t sock) {
    std::vector<uint8_t> enc_frame;
    std::vector<uint8_t> plain_frame;
    const uint8_t aad = 0x02; // Control plane domain tag

    while (running_) {
        if (!recv_tcp_frame(sock, enc_frame, 4 * 1024 * 1024)) {
            break;
        }
        uint64_t seq = 0;
        if (!sess->realtime_cipher.decrypt(enc_frame.data(), enc_frame.size(), &aad, 1, false, seq, plain_frame)) {
            continue;
        }
        sess->telemetry.record_rx_bytes(enc_frame.size());
        sess->last_seen_us = qpc_now_us();

        bool ok = false;
        const MsgType mt = peek_msg_type(plain_frame, ok);
        if (ok && on_control_) {
            on_control_(sess->info.id, mt, plain_frame);
        }
    }

    bool state_changed = false;
    {
        std::lock_guard<std::mutex> sl(sess->ctrl_sock_mutex);
        if (sess->ctrl_sock == sock) {
            closesocket(static_cast<SOCKET>(sock));
            sess->ctrl_sock = ~uintptr_t(0);
            sess->info.state = PeerConnectionState::Disconnected;
            state_changed = true;
        }
    }
    if (state_changed) {
        notify_state(sess);
    }
}

void PeerManager::reader_bulk_loop(std::shared_ptr<PeerSession> sess, uintptr_t sock) {
    std::vector<uint8_t> enc_frame;
    std::vector<uint8_t> plain_frame;
    const uint8_t aad = 0x03; // Bulk plane domain tag

    while (running_) {
        if (!recv_tcp_frame(sock, enc_frame, 64 * 1024 * 1024)) {
            break;
        }
        uint64_t seq = 0;
        if (!sess->bulk_cipher.decrypt(enc_frame.data(), enc_frame.size(), &aad, 1, false, seq, plain_frame)) {
            continue;
        }
        sess->telemetry.record_rx_bytes(enc_frame.size());
        bool ok = false;
        const MsgType mt = peek_msg_type(plain_frame, ok);
        if (ok && on_bulk_) {
            on_bulk_(sess->info.id, mt, plain_frame);
        }
    }

    std::lock_guard<std::mutex> bl(sess->bulk_sock_mutex);
    if (sess->bulk_sock == sock) {
        closesocket(static_cast<SOCKET>(sock));
        sess->bulk_sock = ~uintptr_t(0);
    }
}

void PeerManager::udp_recv_loop() {
    SOCKET s = static_cast<SOCKET>(udp_sock_);
    uint8_t buf[65536];
    std::vector<uint8_t> plain;

    while (running_) {
        sockaddr_in from{};
        int flen = sizeof(from);
        const int n = recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                               reinterpret_cast<sockaddr*>(&from), &flen);
        if (n <= 8) continue;

        uint64_t sender_tag = 0;
        std::memcpy(&sender_tag, buf, 8);
        auto sess = find_session_by_tag(sender_tag);
        if (!sess || !sess->realtime_cipher.is_ready()) continue;

        uint64_t seq = 0;
        if (!sess->realtime_cipher.decrypt(buf + 8, static_cast<size_t>(n - 8),
                                           buf, 8, true, seq, plain)) {
            continue;
        }

        const uint64_t now_us = qpc_now_us();
        sess->last_seen_us = now_us;

        // Learn actual UDP source address (essential for NAT or multi-port loopback)
        {
            std::lock_guard<std::mutex> ul(sess->udp_addr_mutex);
            sess->udp_addr = from;
            sess->has_udp_addr = true;
        }

        bool ok = false;
        const MsgType mt = peek_msg_type(plain, ok);
        if (!ok) continue;

        if (mt == MsgType::Ping) {
            PingPongMsg pp;
            if (deserialize(plain.data(), plain.size(), pp)) {
                pp.t_remote_rx_us = now_us;
                send_realtime(sess->info.id, serialize(MsgType::Pong, pp));
            }
            continue;
        }
        if (mt == MsgType::Pong) {
            PingPongMsg pp;
            if (deserialize(plain.data(), plain.size(), pp)) {
                uint64_t sent_us = 0;
                {
                    std::lock_guard<std::mutex> pl(sess->ping_mutex);
                    auto it = sess->pending_pings.find(pp.ping_id);
                    if (it != sess->pending_pings.end()) {
                        sent_us = it->second;
                        sess->pending_pings.erase(it);
                    }
                }
                if (sent_us > 0 && now_us >= sent_us) {
                    const double rtt_ms = static_cast<double>(now_us - sent_us) / 1000.0;
                    sess->telemetry.record_ping_rtt(rtt_ms);
                }
            }
            continue;
        }

        if (mt == MsgType::MouseMoveAbs) {
            MouseMoveAbsMsg m;
            if (deserialize(plain.data(), plain.size(), m)) {
                sess->telemetry.record_udp_arrival(m.seq, m.timestamp_us, now_us, static_cast<size_t>(n));
            }
        } else if (mt == MsgType::AudioFrame) {
            AudioFrameMsg a;
            if (deserialize(plain.data(), plain.size(), a)) {
                sess->telemetry.record_udp_arrival(a.seq, a.timestamp_us, now_us, static_cast<size_t>(n));
            }
        } else {
            sess->telemetry.record_rx_bytes(static_cast<size_t>(n));
        }

        if (on_realtime_) {
            on_realtime_(sess->info.id, mt, plain);
        }
    }
}

void PeerManager::maintenance_loop() {
    while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (!running_) break;

        const uint64_t now_us = qpc_now_us();
        std::vector<std::shared_ptr<PeerSession>> active;
        {
            std::lock_guard<std::mutex> lock(sessions_mutex_);
            for (auto& [id, sess] : sessions_) {
                sess->telemetry.tick(now_us);
                if (sess->info.state == PeerConnectionState::Connected) {
                    active.push_back(sess);
                }
            }
        }

        for (auto& sess : active) {
            PingPongMsg ping;
            {
                std::lock_guard<std::mutex> pl(sess->ping_mutex);
                ping.ping_id = sess->next_ping_id++;
                ping.t_origin_us = now_us;
                sess->pending_pings[ping.ping_id] = now_us;
                if (sess->pending_pings.size() > 32) {
                    sess->pending_pings.erase(sess->pending_pings.begin());
                }
            }
            send_realtime(sess->info.id, serialize(MsgType::Ping, ping));
        }
    }
}

bool PeerManager::send_realtime(const PeerId& peer_id, const std::vector<uint8_t>& frame) {
    if (udp_sock_ == ~uintptr_t(0)) return false;
    std::shared_ptr<PeerSession> sess;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        auto it = sessions_.find(peer_id);
        if (it == sessions_.end()) return false;
        sess = it->second;
    }
    if (!sess->realtime_cipher.is_ready()) return false;

    sockaddr_in dst{};
    {
        std::lock_guard<std::mutex> ul(sess->udp_addr_mutex);
        if (!sess->has_udp_addr) return false;
        dst = sess->udp_addr;
    }

    // MSB = 1 ensures UDP nonces are strictly disjoint from Control TCP nonces (MSB = 0)
    const uint64_t seq = (1ULL << 63) | sess->udp_tx_seq.fetch_add(1, std::memory_order_relaxed);
    uint8_t aad[8]{};
    std::memcpy(aad, &local_tag_, 8);

    std::vector<uint8_t> enc;
    if (!sess->realtime_cipher.encrypt(seq, aad, 8, frame.data(), frame.size(), enc)) {
        return false;
    }

    std::vector<uint8_t> pkt(8 + enc.size());
    std::memcpy(pkt.data(), aad, 8);
    std::memcpy(pkt.data() + 8, enc.data(), enc.size());

    const int sent = sendto(static_cast<SOCKET>(udp_sock_),
                            reinterpret_cast<const char*>(pkt.data()),
                            static_cast<int>(pkt.size()), 0,
                            reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
    if (sent > 0) {
        sess->telemetry.record_tx_bytes(static_cast<size_t>(sent));
        return true;
    }
    return false;
}

bool PeerManager::send_control(const PeerId& peer_id, const std::vector<uint8_t>& frame) {
    std::shared_ptr<PeerSession> sess;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        auto it = sessions_.find(peer_id);
        if (it == sessions_.end()) return false;
        sess = it->second;
    }
    if (!sess->realtime_cipher.is_ready()) return false;

    const uint8_t aad = 0x02;
    std::lock_guard<std::mutex> sl(sess->ctrl_sock_mutex);
    if (sess->ctrl_sock == ~uintptr_t(0)) return false;

    const uint64_t seq = sess->ctrl_tx_seq.fetch_add(1, std::memory_order_relaxed) & ~(1ULL << 63);
    std::vector<uint8_t> enc;
    if (!sess->realtime_cipher.encrypt(seq, &aad, 1, frame.data(), frame.size(), enc)) {
        return false;
    }
    if (send_tcp_frame(sess->ctrl_sock, enc)) {
        sess->telemetry.record_tx_bytes(enc.size());
        return true;
    }
    return false;
}

bool PeerManager::send_bulk(const PeerId& peer_id, const std::vector<uint8_t>& frame) {
    std::shared_ptr<PeerSession> sess;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        auto it = sessions_.find(peer_id);
        if (it == sessions_.end()) return false;
        sess = it->second;
    }
    if (!sess->bulk_cipher.is_ready()) return false;

    // Optional bandwidth pacing so bulk never starves realtime audio/mouse on Wi-Fi
    const uint32_t limit_mbps = bulk_limit_mbps_.load(std::memory_order_relaxed);
    if (limit_mbps > 0 && frame.size() > 1024) {
        const double bits = static_cast<double>(frame.size()) * 8.0;
        const double wait_us = bits / static_cast<double>(limit_mbps);
        if (wait_us > 100.0) {
            std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int64_t>(wait_us)));
        }
    }

    const uint8_t aad = 0x03;
    std::lock_guard<std::mutex> bl(sess->bulk_sock_mutex);
    if (sess->bulk_sock == ~uintptr_t(0)) return false;

    const uint64_t seq = sess->bulk_tx_seq.fetch_add(1, std::memory_order_relaxed);
    std::vector<uint8_t> enc;
    if (!sess->bulk_cipher.encrypt(seq, &aad, 1, frame.data(), frame.size(), enc)) {
        return false;
    }
    if (send_tcp_frame(sess->bulk_sock, enc)) {
        sess->telemetry.record_tx_bytes(enc.size());
        return true;
    }
    return false;
}

void PeerManager::broadcast_control(const std::vector<uint8_t>& frame) {
    std::vector<PeerId> ids;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        for (const auto& [id, sess] : sessions_) {
            if (sess->info.state == PeerConnectionState::Connected) {
                ids.push_back(id);
            }
        }
    }
    for (const auto& id : ids) {
        send_control(id, frame);
    }
}

std::vector<PeerRuntimeInfo> PeerManager::peers() const {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    std::vector<PeerRuntimeInfo> out;
    out.reserve(sessions_.size());
    for (const auto& [id, sess] : sessions_) {
        PeerRuntimeInfo info = sess->info;
        info.telemetry = sess->telemetry.snapshot();
        out.push_back(std::move(info));
    }
    return out;
}

std::vector<float> PeerManager::peer_rtt_history(const PeerId& id) const {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    auto it = sessions_.find(id);
    if (it == sessions_.end()) return {};
    const auto arr = it->second->telemetry.rtt_history();
    return {arr.begin(), arr.end()};
}

std::vector<float> PeerManager::peer_jitter_history(const PeerId& id) const {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    auto it = sessions_.find(id);
    if (it == sessions_.end()) return {};
    const auto arr = it->second->telemetry.jitter_history();
    return {arr.begin(), arr.end()};
}

} // namespace desklink
