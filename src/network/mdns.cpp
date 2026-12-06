#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "network/mdns.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "network/transport.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>

namespace desklink {

namespace {
constexpr uint16_t kDnsTypeA = 1;
constexpr uint16_t kDnsTypePTR = 12;
constexpr uint16_t kDnsTypeTXT = 16;
constexpr uint16_t kDnsTypeAAAA = 28;
constexpr uint16_t kDnsTypeSRV = 33;
constexpr uint16_t kDnsClassIN = 1;

void write_be16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
}

void write_be32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
}

bool read_be16(const uint8_t* data, size_t len, size_t& pos, uint16_t& out) {
    if (pos + 2 > len) return false;
    out = static_cast<uint16_t>((static_cast<uint16_t>(data[pos]) << 8) | data[pos + 1]);
    pos += 2;
    return true;
}

bool read_be32(const uint8_t* data, size_t len, size_t& pos, uint32_t& out) {
    if (pos + 4 > len) return false;
    out = (static_cast<uint32_t>(data[pos]) << 24) |
          (static_cast<uint32_t>(data[pos + 1]) << 16) |
          (static_cast<uint32_t>(data[pos + 2]) << 8) |
          static_cast<uint32_t>(data[pos + 3]);
    pos += 4;
    return true;
}

void write_dns_name(std::vector<uint8_t>& buf, const std::string& fqdn) {
    std::istringstream iss(fqdn);
    std::string label;
    while (std::getline(iss, label, '.')) {
        if (label.empty()) continue;
        if (label.size() > 63) label.resize(63);
        buf.push_back(static_cast<uint8_t>(label.size()));
        buf.insert(buf.end(), label.begin(), label.end());
    }
    buf.push_back(0);
}

bool read_dns_name(const uint8_t* data, size_t len, size_t& pos, std::string& out) {
    out.clear();
    size_t cur = pos;
    bool jumped = false;
    int hops = 0;

    while (cur < len && hops++ < 32) {
        const uint8_t label_len = data[cur];
        if (label_len == 0) {
            if (!jumped) pos = cur + 1;
            return true;
        }
        if ((label_len & 0xC0) == 0xC0) {
            if (cur + 1 >= len) return false;
            const uint16_t offset = static_cast<uint16_t>(((label_len & 0x3F) << 8) | data[cur + 1]);
            if (offset >= len) return false;
            if (!jumped) pos = cur + 2;
            cur = offset;
            jumped = true;
            continue;
        }
        cur++;
        if (cur + label_len > len) return false;
        if (!out.empty()) out.push_back('.');
        out.append(reinterpret_cast<const char*>(data + cur), label_len);
        cur += label_len;
    }
    return false;
}
} // namespace

MdnsService::~MdnsService() {
    stop();
}

std::vector<uint8_t> MdnsService::build_query_packet() {
    std::vector<uint8_t> buf;
    buf.reserve(64);
    write_be16(buf, 0);      // ID
    write_be16(buf, 0x0000); // Standard query
    write_be16(buf, 1);      // QDCOUNT
    write_be16(buf, 0);      // ANCOUNT
    write_be16(buf, 0);      // NSCOUNT
    write_be16(buf, 0);      // ARCOUNT

    write_dns_name(buf, kServiceType);
    write_be16(buf, kDnsTypePTR);
    write_be16(buf, kDnsClassIN);
    return buf;
}

std::vector<uint8_t> MdnsService::build_announce_packet(const MdnsPeerRecord& rec,
                                                        const std::vector<std::string>& ipv4s,
                                                        const std::vector<std::string>& ipv6s) {
    std::vector<uint8_t> buf;
    buf.reserve(512);

    const std::string instance_name = rec.hostname + "-" + rec.peer_id.substr(0, 6) + "." + kServiceType;
    const std::string host_target = rec.hostname + ".local";

    const uint16_t ancount = 3 + static_cast<uint16_t>(ipv4s.size() + ipv6s.size());
    write_be16(buf, 0);      // ID
    write_be16(buf, 0x8400); // Response, Authoritative
    write_be16(buf, 0);      // QDCOUNT
    write_be16(buf, ancount);
    write_be16(buf, 0);
    write_be16(buf, 0);

    // 1. PTR: _desklink._udp.local -> <instance>
    write_dns_name(buf, kServiceType);
    write_be16(buf, kDnsTypePTR);
    write_be16(buf, kDnsClassIN);
    write_be32(buf, 120);
    std::vector<uint8_t> ptr_rdata;
    write_dns_name(ptr_rdata, instance_name);
    write_be16(buf, static_cast<uint16_t>(ptr_rdata.size()));
    buf.insert(buf.end(), ptr_rdata.begin(), ptr_rdata.end());

    // 2. SRV: <instance> -> host_target:realtime_port
    write_dns_name(buf, instance_name);
    write_be16(buf, kDnsTypeSRV);
    write_be16(buf, kDnsClassIN | 0x8000);
    write_be32(buf, 120);
    std::vector<uint8_t> srv_rdata;
    write_be16(srv_rdata, 0); // Priority
    write_be16(srv_rdata, 0); // Weight
    write_be16(srv_rdata, rec.realtime_port);
    write_dns_name(srv_rdata, host_target);
    write_be16(buf, static_cast<uint16_t>(srv_rdata.size()));
    buf.insert(buf.end(), srv_rdata.begin(), srv_rdata.end());

    // 3. TXT: id=..., host=..., rt=..., bulk=...
    write_dns_name(buf, instance_name);
    write_be16(buf, kDnsTypeTXT);
    write_be16(buf, kDnsClassIN | 0x8000);
    write_be32(buf, 120);
    const std::string kv_items[4] = {
        "id=" + rec.peer_id,
        "host=" + rec.hostname,
        "rt=" + std::to_string(rec.realtime_port),
        "bulk=" + std::to_string(rec.bulk_port)
    };
    std::vector<uint8_t> txt_rdata;
    for (const auto& kv : kv_items) {
        const size_t l = std::min<size_t>(kv.size(), 255);
        txt_rdata.push_back(static_cast<uint8_t>(l));
        txt_rdata.insert(txt_rdata.end(), kv.begin(), kv.begin() + static_cast<std::ptrdiff_t>(l));
    }
    write_be16(buf, static_cast<uint16_t>(txt_rdata.size()));
    buf.insert(buf.end(), txt_rdata.begin(), txt_rdata.end());

    // 4. A records
    for (const auto& ip : ipv4s) {
        in_addr addr{};
        if (inet_pton(AF_INET, ip.c_str(), &addr) != 1) continue;
        write_dns_name(buf, host_target);
        write_be16(buf, kDnsTypeA);
        write_be16(buf, kDnsClassIN | 0x8000);
        write_be32(buf, 120);
        write_be16(buf, 4);
        const auto* raw = reinterpret_cast<const uint8_t*>(&addr.s_addr);
        buf.insert(buf.end(), raw, raw + 4);
    }

    // 5. AAAA records
    for (const auto& ip6 : ipv6s) {
        in6_addr addr6{};
        if (inet_pton(AF_INET6, ip6.c_str(), &addr6) != 1) continue;
        write_dns_name(buf, host_target);
        write_be16(buf, kDnsTypeAAAA);
        write_be16(buf, kDnsClassIN | 0x8000);
        write_be32(buf, 120);
        write_be16(buf, 16);
        const auto* raw = reinterpret_cast<const uint8_t*>(&addr6);
        buf.insert(buf.end(), raw, raw + 16);
    }

    return buf;
}

bool MdnsService::parse_packet(const uint8_t* data, size_t len,
                               std::vector<MdnsPeerRecord>& out_records,
                               bool& out_is_query_for_desklink) {
    out_records.clear();
    out_is_query_for_desklink = false;
    if (!data || len < 12) return false;

    size_t pos = 0;
    uint16_t id = 0, flags = 0, qd = 0, an = 0, ns = 0, ar = 0;
    if (!read_be16(data, len, pos, id) ||
        !read_be16(data, len, pos, flags) ||
        !read_be16(data, len, pos, qd) ||
        !read_be16(data, len, pos, an) ||
        !read_be16(data, len, pos, ns) ||
        !read_be16(data, len, pos, ar)) {
        return false;
    }

    for (uint16_t i = 0; i < qd; ++i) {
        std::string qname;
        uint16_t qtype = 0, qclass = 0;
        if (!read_dns_name(data, len, pos, qname) ||
            !read_be16(data, len, pos, qtype) ||
            !read_be16(data, len, pos, qclass)) {
            return false;
        }
        if (qname == kServiceType && (qtype == kDnsTypePTR || qtype == 255)) {
            out_is_query_for_desklink = true;
        }
    }

    MdnsPeerRecord parsed{};
    std::string a_ip;
    std::string aaaa_ip;
    bool saw_desklink = false;

    const uint32_t total_rr = static_cast<uint32_t>(an) + ns + ar;
    for (uint32_t i = 0; i < total_rr && pos < len; ++i) {
        std::string rr_name;
        uint16_t rtype = 0, rclass = 0, rdlen = 0;
        uint32_t ttl = 0;
        if (!read_dns_name(data, len, pos, rr_name) ||
            !read_be16(data, len, pos, rtype) ||
            !read_be16(data, len, pos, rclass) ||
            !read_be32(data, len, pos, ttl) ||
            !read_be16(data, len, pos, rdlen) ||
            pos + rdlen > len) {
            return false;
        }
        const size_t rdata_end = pos + rdlen;

        if (rtype == kDnsTypePTR && rr_name == kServiceType) {
            std::string target;
            size_t tmp = pos;
            if (read_dns_name(data, len, tmp, target)) {
                saw_desklink = true;
            }
        } else if (rtype == kDnsTypeSRV) {
            uint16_t prio = 0, weight = 0, port = 0;
            size_t tmp = pos;
            std::string target;
            if (read_be16(data, len, tmp, prio) &&
                read_be16(data, len, tmp, weight) &&
                read_be16(data, len, tmp, port) &&
                read_dns_name(data, len, tmp, target)) {
                parsed.realtime_port = port;
            }
        } else if (rtype == kDnsTypeTXT) {
            size_t tpos = pos;
            while (tpos < rdata_end) {
                const uint8_t slen = data[tpos++];
                if (tpos + slen > rdata_end) break;
                const std::string kv(reinterpret_cast<const char*>(data + tpos), slen);
                tpos += slen;
                const auto eq = kv.find('=');
                if (eq != std::string::npos) {
                    const std::string k = kv.substr(0, eq);
                    const std::string v = kv.substr(eq + 1);
                    if (k == "id") { parsed.peer_id = v; saw_desklink = true; }
                    else if (k == "host") parsed.hostname = v;
                    else if (k == "rt") parsed.realtime_port = static_cast<uint16_t>(std::atoi(v.c_str()));
                    else if (k == "bulk") parsed.bulk_port = static_cast<uint16_t>(std::atoi(v.c_str()));
                }
            }
        } else if (rtype == kDnsTypeA && rdlen == 4) {
            char ip_buf[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, data + pos, ip_buf, sizeof(ip_buf))) {
                a_ip = ip_buf;
            }
        } else if (rtype == kDnsTypeAAAA && rdlen == 16) {
            char ip_buf[INET6_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET6, data + pos, ip_buf, sizeof(ip_buf))) {
                aaaa_ip = ip_buf;
            }
        }

        pos = rdata_end;
    }

    if (saw_desklink && !parsed.peer_id.empty()) {
        parsed.ip = !a_ip.empty() ? a_ip : aaaa_ip;
        out_records.push_back(std::move(parsed));
    }
    return true;
}

bool MdnsService::start(const MdnsPeerRecord& local_info, bool enable_ipv6, MdnsPeerCallback on_peer) {
    stop();
    ensure_winsock();
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        local_info_ = local_info;
    }
    ipv6_enabled_ = enable_ipv6;
    on_peer_ = std::move(on_peer);

    // IPv4 mDNS socket
    SOCKET s4 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s4 != INVALID_SOCKET) {
        BOOL reuse = TRUE;
        setsockopt(s4, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        DWORD to = 150;
        setsockopt(s4, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
        sockaddr_in addr4{};
        addr4.sin_family = AF_INET;
        addr4.sin_addr.s_addr = INADDR_ANY;
        addr4.sin_port = htons(kMdnsPort);
        if (bind(s4, reinterpret_cast<const sockaddr*>(&addr4), sizeof(addr4)) == 0) {
            ip_mreq mreq{};
            inet_pton(AF_INET, "224.0.0.251", &mreq.imr_multiaddr);
            mreq.imr_interface.s_addr = INADDR_ANY;
            setsockopt(s4, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq));
            DWORD ttl = 255;
            setsockopt(s4, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof(ttl));
            sock_v4_ = static_cast<uintptr_t>(s4);
        } else {
            closesocket(s4);
        }
    }

    // IPv6 mDNS socket
    if (ipv6_enabled_) {
        SOCKET s6 = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (s6 != INVALID_SOCKET) {
            BOOL reuse = TRUE;
            setsockopt(s6, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
            BOOL v6only = TRUE;
            setsockopt(s6, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6only), sizeof(v6only));
            DWORD to = 150;
            setsockopt(s6, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
            sockaddr_in6 addr6{};
            addr6.sin6_family = AF_INET6;
            addr6.sin6_addr = in6addr_any;
            addr6.sin6_port = htons(kMdnsPort);
            if (bind(s6, reinterpret_cast<const sockaddr*>(&addr6), sizeof(addr6)) == 0) {
                ipv6_mreq mreq6{};
                inet_pton(AF_INET6, "ff02::fb", &mreq6.ipv6mr_multiaddr);
                mreq6.ipv6mr_interface = 0;
                setsockopt(s6, IPPROTO_IPV6, IPV6_JOIN_GROUP, reinterpret_cast<const char*>(&mreq6), sizeof(mreq6));
                sock_v6_ = static_cast<uintptr_t>(s6);
            } else {
                closesocket(s6);
            }
        }
    }

    if (sock_v4_ == ~uintptr_t(0) && sock_v6_ == ~uintptr_t(0)) {
        log_warn("mDNS: port 5353 unavailable, relying on LAN broadcast discovery");
        return false;
    }

    running_ = true;
    worker_ = std::thread(&MdnsService::run_loop, this);
    return true;
}

void MdnsService::update_local(const MdnsPeerRecord& local_info) {
    std::lock_guard<std::mutex> lock(info_mutex_);
    local_info_ = local_info;
}

void MdnsService::stop() {
    running_ = false;
    if (sock_v4_ != ~uintptr_t(0)) {
        closesocket(static_cast<SOCKET>(sock_v4_));
        sock_v4_ = ~uintptr_t(0);
    }
    if (sock_v6_ != ~uintptr_t(0)) {
        closesocket(static_cast<SOCKET>(sock_v6_));
        sock_v6_ = ~uintptr_t(0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
}

void MdnsService::send_announce() {
    MdnsPeerRecord rec;
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        rec = local_info_;
    }
    const auto v4 = get_local_ipv4_addresses();
    const auto v6 = ipv6_enabled_ ? get_local_ipv6_addresses() : std::vector<std::string>{};
    const auto pkt = build_announce_packet(rec, v4, v6);

    if (sock_v4_ != ~uintptr_t(0)) {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(kMdnsPort);
        inet_pton(AF_INET, "224.0.0.251", &dst.sin_addr);
        sendto(static_cast<SOCKET>(sock_v4_), reinterpret_cast<const char*>(pkt.data()),
               static_cast<int>(pkt.size()), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
    }
    if (sock_v6_ != ~uintptr_t(0)) {
        sockaddr_in6 dst6{};
        dst6.sin6_family = AF_INET6;
        dst6.sin6_port = htons(kMdnsPort);
        inet_pton(AF_INET6, "ff02::fb", &dst6.sin6_addr);
        sendto(static_cast<SOCKET>(sock_v6_), reinterpret_cast<const char*>(pkt.data()),
               static_cast<int>(pkt.size()), 0, reinterpret_cast<const sockaddr*>(&dst6), sizeof(dst6));
    }
}

void MdnsService::send_query() {
    const auto q = build_query_packet();
    if (sock_v4_ != ~uintptr_t(0)) {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(kMdnsPort);
        inet_pton(AF_INET, "224.0.0.251", &dst.sin_addr);
        sendto(static_cast<SOCKET>(sock_v4_), reinterpret_cast<const char*>(q.data()),
               static_cast<int>(q.size()), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
    }
    if (sock_v6_ != ~uintptr_t(0)) {
        sockaddr_in6 dst6{};
        dst6.sin6_family = AF_INET6;
        dst6.sin6_port = htons(kMdnsPort);
        inet_pton(AF_INET6, "ff02::fb", &dst6.sin6_addr);
        sendto(static_cast<SOCKET>(sock_v6_), reinterpret_cast<const char*>(q.data()),
               static_cast<int>(q.size()), 0, reinterpret_cast<const sockaddr*>(&dst6), sizeof(dst6));
    }
}

void MdnsService::run_loop() {
    auto last_announce = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    auto last_query = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    uint8_t buf[4096];

    auto process_sock = [&](uintptr_t sock_val) {
        if (sock_val == ~uintptr_t(0)) return;
        sockaddr_storage from{};
        int flen = sizeof(from);
        const int n = recvfrom(static_cast<SOCKET>(sock_val), reinterpret_cast<char*>(buf),
                               sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &flen);
        if (n <= 12) return;

        std::vector<MdnsPeerRecord> records;
        bool is_query = false;
        if (!parse_packet(buf, static_cast<size_t>(n), records, is_query)) return;

        if (is_query) {
            send_announce();
        }
        std::string local_id;
        {
            std::lock_guard<std::mutex> lock(info_mutex_);
            local_id = local_info_.peer_id;
        }
        for (auto& rec : records) {
            if (rec.peer_id == local_id) continue;
            if (rec.ip.empty()) {
                rec.ip = sockaddr_to_ip(reinterpret_cast<const sockaddr*>(&from));
            }
            if (on_peer_ && !rec.ip.empty()) {
                on_peer_(rec);
            }
        }
    };

    while (running_) {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_query >= std::chrono::seconds(4)) {
            last_query = now;
            send_query();
        }
        if (now - last_announce >= std::chrono::seconds(4)) {
            last_announce = now;
            send_announce();
        }
        process_sock(sock_v4_);
        process_sock(sock_v6_);
    }
}

} // namespace desklink
