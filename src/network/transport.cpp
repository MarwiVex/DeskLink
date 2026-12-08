#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <mswsock.h>
#include <windows.h>

#include "network/transport.h"
#include "crypto/crypto_engine.h"

#include <cstring>
#include <mutex>

namespace desklink {

void ensure_winsock() {
    static std::once_flag once;
    std::call_once(once, []() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    });
}

bool send_all_tcp(uintptr_t sock_val, const uint8_t* data, size_t len) {
    SOCKET s = static_cast<SOCKET>(sock_val);
    size_t sent_total = 0;
    while (sent_total < len) {
        const int chunk = static_cast<int>(len - sent_total > 65536 ? 65536 : len - sent_total);
        const int n = send(s, reinterpret_cast<const char*>(data + sent_total), chunk, 0);
        if (n <= 0) {
            return false;
        }
        sent_total += static_cast<size_t>(n);
    }
    return true;
}

bool recv_all_tcp(uintptr_t sock_val, uint8_t* data, size_t len) {
    SOCKET s = static_cast<SOCKET>(sock_val);
    size_t recvd_total = 0;
    while (recvd_total < len) {
        const int chunk = static_cast<int>(len - recvd_total > 65536 ? 65536 : len - recvd_total);
        const int n = recv(s, reinterpret_cast<char*>(data + recvd_total), chunk, 0);
        if (n <= 0) {
            return false;
        }
        recvd_total += static_cast<size_t>(n);
    }
    return true;
}

bool send_tcp_frame(uintptr_t sock, const std::vector<uint8_t>& payload) {
    const uint32_t len = static_cast<uint32_t>(payload.size());
    uint8_t hdr[4]{};
    std::memcpy(hdr, &len, 4);
    if (!send_all_tcp(sock, hdr, 4)) return false;
    if (len > 0 && !send_all_tcp(sock, payload.data(), len)) return false;
    return true;
}

bool recv_tcp_frame(uintptr_t sock, std::vector<uint8_t>& out_payload, size_t max_len) {
    uint8_t hdr[4]{};
    if (!recv_all_tcp(sock, hdr, 4)) return false;
    uint32_t len = 0;
    std::memcpy(&len, hdr, 4);
    if (len > max_len) return false;
    out_payload.resize(len);
    if (len > 0 && !recv_all_tcp(sock, out_payload.data(), len)) return false;
    return true;
}

void configure_tcp_low_latency(uintptr_t sock_val, bool nodelay) {
    SOCKET s = static_cast<SOCKET>(sock_val);
    BOOL flag = nodelay ? TRUE : FALSE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&flag), sizeof(flag));
    BOOL keepalive = TRUE;
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&keepalive), sizeof(keepalive));

    DWORD snd_timeout_ms = 2000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&snd_timeout_ms), sizeof(snd_timeout_ms));

    tcp_keepalive ka{};
    ka.onoff = 1;
    ka.keepalivetime = 5000;
    ka.keepaliveinterval = 1000;
    DWORD bytes_ret = 0;
    WSAIoctl(s, SIO_KEEPALIVE_VALS, &ka, sizeof(ka), nullptr, 0, &bytes_ret, nullptr, nullptr);
}

void set_tcp_recv_timeout(uintptr_t sock_val, uint32_t ms) {
    SOCKET s = static_cast<SOCKET>(sock_val);
    DWORD timeout_ms = static_cast<DWORD>(ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
}

void configure_udp_socket(uintptr_t sock_val, bool dscp_qos, bool is_ipv6) {
    SOCKET s = static_cast<SOCKET>(sock_val);
    BOOL new_behavior = FALSE;
    DWORD bytes_returned = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &new_behavior, sizeof(new_behavior),
             nullptr, 0, &bytes_returned, nullptr, nullptr);

    int buf_sz = 512 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf_sz), sizeof(buf_sz));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buf_sz), sizeof(buf_sz));

    if (dscp_qos) {
        int tos = 0xB8;
        setsockopt(s, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof(tos));
        if (is_ipv6) {
            setsockopt(s, IPPROTO_IPV6, IPV6_TCLASS, reinterpret_cast<const char*>(&tos), sizeof(tos));
        }
    }
}

void try_apply_qwave_udp_flow(uintptr_t sock_val, const sockaddr* dst, int /*dst_len*/, uint32_t& in_out_flow_id) {
    if (sock_val == ~uintptr_t(0) || !dst || in_out_flow_id != 0) return;

    struct QosVersionCompat {
        USHORT MajorVersion;
        USHORT MinorVersion;
    };
    using FnQOSCreateHandle = BOOL(WINAPI*)(const QosVersionCompat* version, PHANDLE qos_handle);
    using FnQOSAddSocketToFlow = BOOL(WINAPI*)(HANDLE qos_handle, SOCKET sock, const sockaddr* dest_addr,
                                               DWORD traffic_type, DWORD flags, PULONG flow_id);

    static std::mutex qwave_mu;
    static bool initialized = false;
    static HANDLE qos_handle = nullptr;
    static FnQOSAddSocketToFlow p_add_flow = nullptr;

    {
        std::lock_guard<std::mutex> lock(qwave_mu);
        if (!initialized) {
            initialized = true;
            HMODULE mod = LoadLibraryW(L"qwave.dll");
            if (mod) {
                auto p_create = reinterpret_cast<FnQOSCreateHandle>(GetProcAddress(mod, "QOSCreateHandle"));
                p_add_flow = reinterpret_cast<FnQOSAddSocketToFlow>(GetProcAddress(mod, "QOSAddSocketToFlow"));
                if (p_create && p_add_flow) {
                    QosVersionCompat ver{1, 0};
                    if (!p_create(&ver, &qos_handle)) {
                        qos_handle = nullptr;
                    }
                }
            }
        }
    }

    if (!qos_handle || !p_add_flow) return;
    ULONG flow_id = 0;
    constexpr DWORD kQOSTrafficTypeAudioVideo = 3;
    constexpr DWORD kQOSNonAdaptiveFlow = 0x00000002;
    if (p_add_flow(qos_handle, static_cast<SOCKET>(sock_val), dst,
                   kQOSTrafficTypeAudioVideo, kQOSNonAdaptiveFlow, &flow_id)) {
        in_out_flow_id = static_cast<uint32_t>(flow_id);
    }
}

uintptr_t create_dualstack_udp_socket(uint16_t port, bool dscp_qos, bool enable_ipv6) {
    if (enable_ipv6) {
        SOCKET s = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (s != INVALID_SOCKET) {
            BOOL v6only = FALSE;
            if (setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6only), sizeof(v6only)) == 0) {
                configure_udp_socket(static_cast<uintptr_t>(s), dscp_qos, true);
                DWORD rcv_to = 100;
                setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_to), sizeof(rcv_to));
                sockaddr_in6 addr6{};
                addr6.sin6_family = AF_INET6;
                addr6.sin6_addr = in6addr_any;
                addr6.sin6_port = htons(port);
                if (bind(s, reinterpret_cast<const sockaddr*>(&addr6), sizeof(addr6)) == 0) {
                    return static_cast<uintptr_t>(s);
                }
            }
            closesocket(s);
        }
    }

    SOCKET s4 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s4 == INVALID_SOCKET) return ~uintptr_t(0);
    configure_udp_socket(static_cast<uintptr_t>(s4), dscp_qos, false);
    DWORD rcv_to = 100;
    setsockopt(s4, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_to), sizeof(rcv_to));
    sockaddr_in addr4{};
    addr4.sin_family = AF_INET;
    addr4.sin_addr.s_addr = INADDR_ANY;
    addr4.sin_port = htons(port);
    if (bind(s4, reinterpret_cast<const sockaddr*>(&addr4), sizeof(addr4)) == SOCKET_ERROR) {
        closesocket(s4);
        return ~uintptr_t(0);
    }
    return static_cast<uintptr_t>(s4);
}

uintptr_t create_dualstack_tcp_listener(uint16_t port, bool enable_ipv6) {
    if (enable_ipv6) {
        SOCKET ls = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
        if (ls != INVALID_SOCKET) {
            BOOL v6only = FALSE;
            BOOL reuse = TRUE;
            setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
            if (setsockopt(ls, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6only), sizeof(v6only)) == 0) {
                sockaddr_in6 addr6{};
                addr6.sin6_family = AF_INET6;
                addr6.sin6_addr = in6addr_any;
                addr6.sin6_port = htons(port);
                if (bind(ls, reinterpret_cast<const sockaddr*>(&addr6), sizeof(addr6)) == 0 &&
                    listen(ls, 16) == 0) {
                    return static_cast<uintptr_t>(ls);
                }
            }
            closesocket(ls);
        }
    }

    SOCKET ls4 = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls4 == INVALID_SOCKET) return ~uintptr_t(0);
    BOOL reuse = TRUE;
    setsockopt(ls4, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    sockaddr_in addr4{};
    addr4.sin_family = AF_INET;
    addr4.sin_addr.s_addr = INADDR_ANY;
    addr4.sin_port = htons(port);
    if (bind(ls4, reinterpret_cast<const sockaddr*>(&addr4), sizeof(addr4)) == SOCKET_ERROR ||
        listen(ls4, 16) == SOCKET_ERROR) {
        closesocket(ls4);
        return ~uintptr_t(0);
    }
    return static_cast<uintptr_t>(ls4);
}

bool resolve_endpoint(const std::string& host_or_ip, uint16_t port,
                      bool prefer_dualstack_v6_socket,
                      sockaddr_storage& out_ss, int& out_len) {
    std::memset(&out_ss, 0, sizeof(out_ss));
    out_len = 0;

    addrinfo hints{};
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_family = AF_UNSPEC;
    const std::string port_str = std::to_string(port);
    addrinfo* res = nullptr;
    if (getaddrinfo(host_or_ip.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        return false;
    }

    const addrinfo* chosen = nullptr;
    if (prefer_dualstack_v6_socket) {
        for (const addrinfo* p = res; p != nullptr; p = p->ai_next) {
            if (p->ai_family == AF_INET6) {
                chosen = p;
                break;
            }
        }
        if (!chosen) {
            for (const addrinfo* p = res; p != nullptr; p = p->ai_next) {
                if (p->ai_family == AF_INET) {
                    chosen = p;
                    break;
                }
            }
        }
    } else {
        for (const addrinfo* p = res; p != nullptr; p = p->ai_next) {
            if (p->ai_family == AF_INET) {
                chosen = p;
                break;
            }
        }
    }

    if (chosen) {
        if (chosen->ai_family == AF_INET && prefer_dualstack_v6_socket) {
            // Map IPv4 -> ::ffff:a.b.c.d for AF_INET6 dual-stack UDP socket
            auto* sin4 = reinterpret_cast<const sockaddr_in*>(chosen->ai_addr);
            auto* sin6 = reinterpret_cast<sockaddr_in6*>(&out_ss);
            sin6->sin6_family = AF_INET6;
            sin6->sin6_port = sin4->sin_port;
            sin6->sin6_addr.u.Byte[10] = 0xFF;
            sin6->sin6_addr.u.Byte[11] = 0xFF;
            std::memcpy(&sin6->sin6_addr.u.Byte[12], &sin4->sin_addr, 4);
            out_len = sizeof(sockaddr_in6);
        } else {
            std::memcpy(&out_ss, chosen->ai_addr, chosen->ai_addrlen);
            out_len = static_cast<int>(chosen->ai_addrlen);
        }
    }

    freeaddrinfo(res);
    return out_len > 0;
}

uintptr_t connect_tcp_endpoint(const std::string& host_or_ip, uint16_t port) {
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_family = AF_UNSPEC;

    const std::string port_str = std::to_string(port);
    addrinfo* res = nullptr;
    if (getaddrinfo(host_or_ip.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        return ~uintptr_t(0);
    }

    uintptr_t connected = ~uintptr_t(0);
    for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
        SOCKET s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;

        u_long nonblock = 1;
        ioctlsocket(s, FIONBIO, &nonblock);

        bool ok = false;
        const int rc = connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen));
        if (rc == 0) {
            ok = true;
        } else {
            const int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS) {
                fd_set write_fds{};
                fd_set except_fds{};
                FD_ZERO(&write_fds);
                FD_ZERO(&except_fds);
                FD_SET(s, &write_fds);
                FD_SET(s, &except_fds);
                timeval tv{};
                tv.tv_sec = 3;
                tv.tv_usec = 0;
                const int sel = select(0, nullptr, &write_fds, &except_fds, &tv);
                if (sel > 0 && FD_ISSET(s, &write_fds) && !FD_ISSET(s, &except_fds)) {
                    int so_err = 0;
                    int optlen = sizeof(so_err);
                    if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &optlen) == 0 &&
                        so_err == 0) {
                        ok = true;
                    }
                }
            }
        }

        if (ok) {
            u_long blocking = 0;
            ioctlsocket(s, FIONBIO, &blocking);
            configure_tcp_low_latency(static_cast<uintptr_t>(s), true);
            connected = static_cast<uintptr_t>(s);
            break;
        }
        closesocket(s);
    }
    freeaddrinfo(res);
    return connected;
}

std::string sockaddr_to_ip(const sockaddr* sa) {
    if (!sa) return {};
    if (sa->sa_family == AF_INET) {
        char buf[INET_ADDRSTRLEN]{};
        auto* sin4 = reinterpret_cast<const sockaddr_in*>(sa);
        if (inet_ntop(AF_INET, &sin4->sin_addr, buf, sizeof(buf))) return buf;
    } else if (sa->sa_family == AF_INET6) {
        auto* sin6 = reinterpret_cast<const sockaddr_in6*>(sa);
        if (IN6_IS_ADDR_V4MAPPED(&sin6->sin6_addr)) {
            char buf[INET_ADDRSTRLEN]{};
            in_addr v4{};
            std::memcpy(&v4, &sin6->sin6_addr.u.Byte[12], 4);
            if (inet_ntop(AF_INET, &v4, buf, sizeof(buf))) return buf;
        }
        char buf[INET6_ADDRSTRLEN]{};
        if (inet_ntop(AF_INET6, &sin6->sin6_addr, buf, sizeof(buf))) {
            std::string ip(buf);
            if (IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr) && sin6->sin6_scope_id != 0) {
                ip += "%" + std::to_string(sin6->sin6_scope_id);
            }
            return ip;
        }
    }
    return {};
}

uint64_t compute_peer_tag(const std::string& peer_id) {
    const auto hash = CryptoEngine::sha256(
        reinterpret_cast<const uint8_t*>(peer_id.data()), peer_id.size());
    uint64_t tag = 0;
    std::memcpy(&tag, hash.data(), sizeof(tag));
    return tag;
}

} // namespace desklink
