#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "network/discovery.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "protocol/serializer.h"

#include <chrono>

namespace desklink {

DiscoveryService::~DiscoveryService() {
    stop();
}

bool DiscoveryService::start(uint16_t discovery_port,
                             const DiscoveryBeaconMsg& local_beacon,
                             PeerDiscoveredCallback on_peer) {
    stop();
    port_ = discovery_port;
    {
        std::lock_guard<std::mutex> lock(beacon_mutex_);
        beacon_ = local_beacon;
    }
    on_peer_ = std::move(on_peer);

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        log_error("Discovery: failed to create UDP socket");
        return false;
    }

    BOOL reuse = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    BOOL bcast = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bcast), sizeof(bcast));

    DWORD rcv_timeout = 250;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_timeout), sizeof(rcv_timeout));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port_);
    if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        log_warn("Discovery: bind failed on port " + std::to_string(port_));
        closesocket(s);
        return false;
    }

    sock_ = static_cast<uintptr_t>(s);
    running_ = true;
    worker_ = std::thread(&DiscoveryService::run_loop, this);
    return true;
}

void DiscoveryService::update_beacon(const DiscoveryBeaconMsg& local_beacon) {
    std::lock_guard<std::mutex> lock(beacon_mutex_);
    beacon_ = local_beacon;
}

void DiscoveryService::stop() {
    running_ = false;
    if (sock_ != ~uintptr_t(0)) {
        closesocket(static_cast<SOCKET>(sock_));
        sock_ = ~uintptr_t(0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
}

void DiscoveryService::run_loop() {
    SOCKET s = static_cast<SOCKET>(sock_);
    auto last_announce = std::chrono::steady_clock::now() - std::chrono::seconds(5);
    uint8_t buf[8192];

    while (running_) {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_announce >= std::chrono::seconds(2)) {
            last_announce = now;
            std::vector<uint8_t> pkt;
            {
                std::lock_guard<std::mutex> lock(beacon_mutex_);
                pkt = serialize(beacon_);
            }
            const auto bcasts = get_broadcast_addresses();
            for (const auto& ip : bcasts) {
                sockaddr_in dst{};
                dst.sin_family = AF_INET;
                dst.sin_port = htons(port_);
                inet_pton(AF_INET, ip.c_str(), &dst.sin_addr);
                sendto(s, reinterpret_cast<const char*>(pkt.data()),
                       static_cast<int>(pkt.size()), 0,
                       reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
            }
        }

        sockaddr_in from{};
        int from_len = sizeof(from);
        const int n = recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                               reinterpret_cast<sockaddr*>(&from), &from_len);
        if (n > 0) {
            DiscoveryBeaconMsg msg;
            if (deserialize(buf, static_cast<size_t>(n), msg)) {
                std::string local_id;
                {
                    std::lock_guard<std::mutex> lock(beacon_mutex_);
                    local_id = beacon_.peer_id;
                }
                if (!msg.peer_id.empty() && msg.peer_id != local_id && on_peer_) {
                    char ip_str[INET_ADDRSTRLEN]{};
                    inet_ntop(AF_INET, &from.sin_addr, ip_str, sizeof(ip_str));
                    DiscoveredPeer dp;
                    dp.peer_id = msg.peer_id;
                    dp.hostname = msg.hostname;
                    dp.ip = ip_str;
                    dp.realtime_port = msg.realtime_port;
                    dp.bulk_port = msg.bulk_port;
                    dp.mac = msg.mac;
                    dp.has_mac = msg.has_mac;
                    dp.monitors = std::move(msg.monitors);
                    on_peer_(dp);
                }
            }
        }
    }
}

} // namespace desklink
