#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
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
}

void configure_udp_socket(uintptr_t sock_val, bool dscp_qos) {
    SOCKET s = static_cast<SOCKET>(sock_val);
    // Prevent WSAECONNRESET (10054) on recvfrom when a peer's UDP port is temporarily unreachable
    BOOL new_behavior = FALSE;
    DWORD bytes_returned = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &new_behavior, sizeof(new_behavior),
             nullptr, 0, &bytes_returned, nullptr, nullptr);

    int buf_sz = 512 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf_sz), sizeof(buf_sz));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buf_sz), sizeof(buf_sz));

    if (dscp_qos) {
        // DSCP EF (46 << 2 = 0xB8) for realtime voice/input priority
        int tos = 0xB8;
        setsockopt(s, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof(tos));
    }
}

uint64_t compute_peer_tag(const std::string& peer_id) {
    const auto hash = CryptoEngine::sha256(
        reinterpret_cast<const uint8_t*>(peer_id.data()), peer_id.size());
    uint64_t tag = 0;
    std::memcpy(&tag, hash.data(), sizeof(tag));
    return tag;
}

} // namespace desklink
