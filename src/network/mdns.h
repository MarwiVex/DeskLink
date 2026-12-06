#pragma once

#include "common/types.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace desklink {

struct MdnsPeerRecord {
    PeerId peer_id;
    std::string hostname;
    std::string ip;
    uint16_t realtime_port = kDefaultRealtimePort;
    uint16_t bulk_port = kDefaultBulkPort;
};

using MdnsPeerCallback = std::function<void(const MdnsPeerRecord&)>;

/**
 * Native RFC 6762/6763 mDNS responder & browser for `_desklink._udp.local`.
 * Joins IPv4 224.0.0.251:5353 and IPv6 [ff02::fb]:5353.
 */
class MdnsService {
public:
    static constexpr const char* kServiceType = "_desklink._udp.local";
    static constexpr uint16_t kMdnsPort = 5353;

    MdnsService() = default;
    ~MdnsService();

    bool start(const MdnsPeerRecord& local_info, bool enable_ipv6, MdnsPeerCallback on_peer);
    void update_local(const MdnsPeerRecord& local_info);
    void stop();

    // Exposed for unit testing RFC 6762/6763 packet encoding & decoding
    static std::vector<uint8_t> build_query_packet();
    static std::vector<uint8_t> build_announce_packet(const MdnsPeerRecord& rec,
                                                      const std::vector<std::string>& ipv4s,
                                                      const std::vector<std::string>& ipv6s);
    static bool parse_packet(const uint8_t* data, size_t len,
                             std::vector<MdnsPeerRecord>& out_records,
                             bool& out_is_query_for_desklink);

private:
    void run_loop();
    void send_announce();
    void send_query();

    std::atomic<bool> running_{false};
    bool ipv6_enabled_ = true;
    MdnsPeerRecord local_info_;
    std::mutex info_mutex_;
    MdnsPeerCallback on_peer_;
    uintptr_t sock_v4_ = ~uintptr_t(0);
    uintptr_t sock_v6_ = ~uintptr_t(0);
    std::thread worker_;
};

} // namespace desklink
