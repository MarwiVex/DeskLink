#pragma once

#include "common/types.h"
#include "protocol/messages.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace desklink {

struct DiscoveredPeer {
    PeerId peer_id;
    std::string hostname;
    std::string ip;
    uint16_t realtime_port = kDefaultRealtimePort;
    uint16_t bulk_port = kDefaultBulkPort;
    std::array<uint8_t, 6> mac{};
    bool has_mac = false;
    std::vector<MonitorRect> monitors;
};

using PeerDiscoveredCallback = std::function<void(const DiscoveredPeer&)>;

class DiscoveryService {
public:
    DiscoveryService() = default;
    ~DiscoveryService();

    bool start(uint16_t discovery_port,
               const DiscoveryBeaconMsg& local_beacon,
               PeerDiscoveredCallback on_peer);
    void update_beacon(const DiscoveryBeaconMsg& local_beacon);
    void stop();

private:
    void run_loop();

    std::atomic<bool> running_{false};
    uint16_t port_ = kDefaultDiscoveryPort;
    DiscoveryBeaconMsg beacon_;
    std::mutex beacon_mutex_;
    PeerDiscoveredCallback on_peer_;
    std::thread worker_;
    uintptr_t sock_ = ~uintptr_t(0);
};

} // namespace desklink
