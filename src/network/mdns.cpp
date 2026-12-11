#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>

#include "network/mdns.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "network/transport.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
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

std::string normalize_dns_name(std::string s) {
    while (!s.empty() && s.back() == '.') {
        s.pop_back();
    }
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool ends_with_str(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::vector<in_addr> get_active_ipv4_ifaces() {
    std::vector<in_addr> ifaces;
    ULONG buf_len = 16384;
    std::vector<uint8_t> buf(buf_len);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    }
    if (ret != NO_ERROR) return ifaces;

    std::set<uint32_t> seen;
    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET) {
                auto* sin = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
                if (seen.insert(sin->sin_addr.s_addr).second) {
                    ifaces.push_back(sin->sin_addr);
                }
            }
        }
    }
    return ifaces;
}

std::vector<ULONG> get_active_ipv6_ifindices() {
    std::vector<ULONG> indices;
    ULONG buf_len = 32768;
    std::vector<uint8_t> buf(buf_len);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG ret = GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        ret = GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    }
    if (ret != NO_ERROR) return indices;

    std::set<ULONG> seen;
    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        if (a->Ipv6IfIndex != 0 && seen.insert(a->Ipv6IfIndex).second) {
            indices.push_back(a->Ipv6IfIndex);
        }
    }
    return indices;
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

    std::vector<in_addr> valid_v4;
    for (const auto& ip : ipv4s) {
        in_addr addr{};
        if (inet_pton(AF_INET, ip.c_str(), &addr) == 1) {
            valid_v4.push_back(addr);
        }
    }
    std::vector<in6_addr> valid_v6;
    for (const auto& ip6 : ipv6s) {
        const auto pct = ip6.find('%');
        const std::string clean_ip6 = (pct == std::string::npos) ? ip6 : ip6.substr(0, pct);
        in6_addr addr6{};
        if (inet_pton(AF_INET6, clean_ip6.c_str(), &addr6) == 1) {
            valid_v6.push_back(addr6);
        }
    }

    const uint16_t ancount = 3 + static_cast<uint16_t>(valid_v4.size() + valid_v6.size());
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
    for (const auto& addr : valid_v4) {
        write_dns_name(buf, host_target);
        write_be16(buf, kDnsTypeA);
        write_be16(buf, kDnsClassIN | 0x8000);
        write_be32(buf, 120);
        write_be16(buf, 4);
        const auto* raw = reinterpret_cast<const uint8_t*>(&addr.s_addr);
        buf.insert(buf.end(), raw, raw + 4);
    }

    // 5. AAAA records
    for (const auto& addr6 : valid_v6) {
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

    const std::string service_key = normalize_dns_name(kServiceType);
    const std::string service_suffix = "." + service_key;

    for (uint16_t i = 0; i < qd; ++i) {
        std::string qname;
        uint16_t qtype = 0, qclass = 0;
        if (!read_dns_name(data, len, pos, qname) ||
            !read_be16(data, len, pos, qtype) ||
            !read_be16(data, len, pos, qclass)) {
            return false;
        }
        if (normalize_dns_name(qname) == service_key && (qtype == kDnsTypePTR || qtype == 255)) {
            out_is_query_for_desklink = true;
        }
    }

    struct SrvInfo {
        uint16_t port = 0;
        std::string target;
    };
    struct TxtInfo {
        PeerId peer_id;
        std::string hostname;
        uint16_t rt_port = 0;
        uint16_t bulk_port = 0;
        bool has_rt = false;
        bool has_bulk = false;
    };

    std::set<std::string> desklink_instances;
    std::map<std::string, SrvInfo> srv_by_name;
    std::map<std::string, TxtInfo> txt_by_name;
    std::map<std::string, std::string> a_by_name;
    std::map<std::string, std::string> aaaa_by_name;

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
        const std::string owner = normalize_dns_name(rr_name);

        if (rtype == kDnsTypePTR && owner == service_key) {
            std::string target;
            size_t tmp = pos;
            if (read_dns_name(data, len, tmp, target)) {
                const std::string tnorm = normalize_dns_name(target);
                if (!tnorm.empty()) {
                    desklink_instances.insert(tnorm);
                }
            }
        } else if (rtype == kDnsTypeSRV) {
            uint16_t prio = 0, weight = 0, port = 0;
            size_t tmp = pos;
            std::string target;
            if (read_be16(data, len, tmp, prio) &&
                read_be16(data, len, tmp, weight) &&
                read_be16(data, len, tmp, port) &&
                read_dns_name(data, len, tmp, target)) {
                srv_by_name[owner] = SrvInfo{port, normalize_dns_name(target)};
                if (ends_with_str(owner, service_suffix)) {
                    desklink_instances.insert(owner);
                }
            }
        } else if (rtype == kDnsTypeTXT) {
            TxtInfo& txt = txt_by_name[owner];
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
                    if (k == "id") txt.peer_id = v;
                    else if (k == "host") txt.hostname = v;
                    else if (k == "rt") {
                        txt.rt_port = static_cast<uint16_t>(std::atoi(v.c_str()));
                        txt.has_rt = true;
                    } else if (k == "bulk") {
                        txt.bulk_port = static_cast<uint16_t>(std::atoi(v.c_str()));
                        txt.has_bulk = true;
                    }
                }
            }
            if (ends_with_str(owner, service_suffix) && !txt.peer_id.empty()) {
                desklink_instances.insert(owner);
            }
        } else if (rtype == kDnsTypeA && rdlen == 4) {
            char ip_buf[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, data + pos, ip_buf, sizeof(ip_buf))) {
                a_by_name.try_emplace(owner, ip_buf);
            }
        } else if (rtype == kDnsTypeAAAA && rdlen == 16) {
            char ip_buf[INET6_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET6, data + pos, ip_buf, sizeof(ip_buf))) {
                aaaa_by_name.try_emplace(owner, ip_buf);
            }
        }

        pos = rdata_end;
    }

    for (const auto& inst : desklink_instances) {
        auto txt_it = txt_by_name.find(inst);
        if (txt_it == txt_by_name.end() || txt_it->second.peer_id.empty()) {
            continue;
        }
        const TxtInfo& txt = txt_it->second;

        MdnsPeerRecord parsed{};
        parsed.peer_id = txt.peer_id;
        parsed.hostname = txt.hostname;
        if (txt.has_bulk && txt.bulk_port != 0) {
            parsed.bulk_port = txt.bulk_port;
        }

        std::string host_target;
        auto srv_it = srv_by_name.find(inst);
        if (srv_it != srv_by_name.end()) {
            if (srv_it->second.port != 0) {
                parsed.realtime_port = srv_it->second.port;
            }
            host_target = srv_it->second.target;
        } else if (!txt.hostname.empty()) {
            host_target = normalize_dns_name(txt.hostname + ".local");
        }

        if (txt.has_rt && txt.rt_port != 0) {
            parsed.realtime_port = txt.rt_port;
        }

        if (!host_target.empty()) {
            auto a_it = a_by_name.find(host_target);
            if (a_it != a_by_name.end()) {
                parsed.ip = a_it->second;
            } else {
                auto aaaa_it = aaaa_by_name.find(host_target);
                if (aaaa_it != aaaa_by_name.end()) {
                    parsed.ip = aaaa_it->second;
                }
            }
        }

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
            const auto ifaces = get_active_ipv4_ifaces();
            if (ifaces.empty()) {
                ip_mreq mreq{};
                inet_pton(AF_INET, "224.0.0.251", &mreq.imr_multiaddr);
                mreq.imr_interface.s_addr = INADDR_ANY;
                setsockopt(s4, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq));
            } else {
                for (const auto& if_addr : ifaces) {
                    ip_mreq mreq{};
                    inet_pton(AF_INET, "224.0.0.251", &mreq.imr_multiaddr);
                    mreq.imr_interface = if_addr;
                    setsockopt(s4, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq));
                }
            }
            DWORD ttl = 255;
            setsockopt(s4, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof(ttl));
            BOOL loop4 = FALSE;
            setsockopt(s4, IPPROTO_IP, IP_MULTICAST_LOOP, reinterpret_cast<const char*>(&loop4), sizeof(loop4));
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
                const auto ifindices = get_active_ipv6_ifindices();
                if (ifindices.empty()) {
                    ipv6_mreq mreq6{};
                    inet_pton(AF_INET6, "ff02::fb", &mreq6.ipv6mr_multiaddr);
                    mreq6.ipv6mr_interface = 0;
                    setsockopt(s6, IPPROTO_IPV6, IPV6_JOIN_GROUP, reinterpret_cast<const char*>(&mreq6), sizeof(mreq6));
                } else {
                    for (ULONG ifidx : ifindices) {
                        ipv6_mreq mreq6{};
                        inet_pton(AF_INET6, "ff02::fb", &mreq6.ipv6mr_multiaddr);
                        mreq6.ipv6mr_interface = ifidx;
                        setsockopt(s6, IPPROTO_IPV6, IPV6_JOIN_GROUP, reinterpret_cast<const char*>(&mreq6), sizeof(mreq6));
                    }
                }
                DWORD hops = 255;
                setsockopt(s6, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, reinterpret_cast<const char*>(&hops), sizeof(hops));
                BOOL loop6 = FALSE;
                setsockopt(s6, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, reinterpret_cast<const char*>(&loop6), sizeof(loop6));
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
    const auto v6 = ipv6_enabled_ ? get_local_ipv6_addresses(true) : std::vector<std::string>{};
    const auto pkt = build_announce_packet(rec, v4, v6);

    if (sock_v4_ != ~uintptr_t(0)) {
        SOCKET s4 = static_cast<SOCKET>(sock_v4_);
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(kMdnsPort);
        inet_pton(AF_INET, "224.0.0.251", &dst.sin_addr);
        const auto ifaces = get_active_ipv4_ifaces();
        if (ifaces.empty()) {
            sendto(s4, reinterpret_cast<const char*>(pkt.data()),
                   static_cast<int>(pkt.size()), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
        } else {
            for (const auto& if_addr : ifaces) {
                setsockopt(s4, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&if_addr), sizeof(if_addr));
                sendto(s4, reinterpret_cast<const char*>(pkt.data()),
                       static_cast<int>(pkt.size()), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
            }
        }
    }
    if (sock_v6_ != ~uintptr_t(0)) {
        SOCKET s6 = static_cast<SOCKET>(sock_v6_);
        sockaddr_in6 dst6{};
        dst6.sin6_family = AF_INET6;
        dst6.sin6_port = htons(kMdnsPort);
        inet_pton(AF_INET6, "ff02::fb", &dst6.sin6_addr);
        const auto ifindices = get_active_ipv6_ifindices();
        if (ifindices.empty()) {
            sendto(s6, reinterpret_cast<const char*>(pkt.data()),
                   static_cast<int>(pkt.size()), 0, reinterpret_cast<const sockaddr*>(&dst6), sizeof(dst6));
        } else {
            for (ULONG ifidx : ifindices) {
                DWORD idx = static_cast<DWORD>(ifidx);
                setsockopt(s6, IPPROTO_IPV6, IPV6_MULTICAST_IF, reinterpret_cast<const char*>(&idx), sizeof(idx));
                sendto(s6, reinterpret_cast<const char*>(pkt.data()),
                       static_cast<int>(pkt.size()), 0, reinterpret_cast<const sockaddr*>(&dst6), sizeof(dst6));
            }
        }
    }
}

void MdnsService::send_query() {
    const auto q = build_query_packet();
    if (sock_v4_ != ~uintptr_t(0)) {
        SOCKET s4 = static_cast<SOCKET>(sock_v4_);
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(kMdnsPort);
        inet_pton(AF_INET, "224.0.0.251", &dst.sin_addr);
        const auto ifaces = get_active_ipv4_ifaces();
        if (ifaces.empty()) {
            sendto(s4, reinterpret_cast<const char*>(q.data()),
                   static_cast<int>(q.size()), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
        } else {
            for (const auto& if_addr : ifaces) {
                setsockopt(s4, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&if_addr), sizeof(if_addr));
                sendto(s4, reinterpret_cast<const char*>(q.data()),
                       static_cast<int>(q.size()), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
            }
        }
    }
    if (sock_v6_ != ~uintptr_t(0)) {
        SOCKET s6 = static_cast<SOCKET>(sock_v6_);
        sockaddr_in6 dst6{};
        dst6.sin6_family = AF_INET6;
        dst6.sin6_port = htons(kMdnsPort);
        inet_pton(AF_INET6, "ff02::fb", &dst6.sin6_addr);
        const auto ifindices = get_active_ipv6_ifindices();
        if (ifindices.empty()) {
            sendto(s6, reinterpret_cast<const char*>(q.data()),
                   static_cast<int>(q.size()), 0, reinterpret_cast<const sockaddr*>(&dst6), sizeof(dst6));
        } else {
            for (ULONG ifidx : ifindices) {
                DWORD idx = static_cast<DWORD>(ifidx);
                setsockopt(s6, IPPROTO_IPV6, IPV6_MULTICAST_IF, reinterpret_cast<const char*>(&idx), sizeof(idx));
                sendto(s6, reinterpret_cast<const char*>(q.data()),
                       static_cast<int>(q.size()), 0, reinterpret_cast<const sockaddr*>(&dst6), sizeof(dst6));
            }
        }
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
            // Prefer the actual packet source IP on the reachable LAN interface rather than the
            // first A record in the DNS payload (which may be a virtual/host-only adapter IP).
            const std::string from_ip = sockaddr_to_ip(reinterpret_cast<const sockaddr*>(&from));
            if (!from_ip.empty()) {
                rec.ip = from_ip;
            } else if (from.ss_family == AF_INET6 && !rec.ip.empty() && rec.ip.find('%') == std::string::npos) {
                const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(&from);
                in6_addr parsed6{};
                if (inet_pton(AF_INET6, rec.ip.c_str(), &parsed6) == 1 &&
                    IN6_IS_ADDR_LINKLOCAL(&parsed6) && sin6->sin6_scope_id != 0) {
                    rec.ip += "%" + std::to_string(sin6->sin6_scope_id);
                }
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
