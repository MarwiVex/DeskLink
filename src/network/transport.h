#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct sockaddr;
struct sockaddr_storage;

namespace desklink {

// Ensures Winsock 2.2 is initialized
void ensure_winsock();

// Low-level socket helpers
bool send_all_tcp(uintptr_t sock, const uint8_t* data, size_t len);
bool recv_all_tcp(uintptr_t sock, uint8_t* data, size_t len);
bool send_tcp_frame(uintptr_t sock, const std::vector<uint8_t>& payload);
bool recv_tcp_frame(uintptr_t sock, std::vector<uint8_t>& out_payload, size_t max_len = 32 * 1024 * 1024);

void configure_tcp_low_latency(uintptr_t sock, bool nodelay);
void set_tcp_recv_timeout(uintptr_t sock, uint32_t ms);
void configure_udp_socket(uintptr_t sock, bool dscp_qos, bool is_ipv6);
void try_apply_qwave_udp_flow(uintptr_t sock, const sockaddr* dst, int dst_len, uint32_t& in_out_flow_id);

// Dual-Stack IPv4/IPv6 helpers (AF_INET6 with IPV6_V6ONLY=0 when enable_ipv6 is true)
uintptr_t create_dualstack_udp_socket(uint16_t port, bool dscp_qos, bool enable_ipv6);
uintptr_t create_dualstack_tcp_listener(uint16_t port, bool enable_ipv6);
bool resolve_endpoint(const std::string& host_or_ip, uint16_t port,
                      bool prefer_dualstack_v6_socket,
                      sockaddr_storage& out_ss, int& out_len);
uintptr_t connect_tcp_endpoint(const std::string& host_or_ip, uint16_t port);
std::string sockaddr_to_ip(const sockaddr* sa);

// Deterministic 64-bit peer tag for UDP multiplexing (first 8 bytes of SHA-256(peer_id))
uint64_t compute_peer_tag(const std::string& peer_id);

} // namespace desklink
