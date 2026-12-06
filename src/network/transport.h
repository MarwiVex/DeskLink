#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace desklink {

// Ensures Winsock 2.2 is initialized
void ensure_winsock();

// Low-level socket helpers
bool send_all_tcp(uintptr_t sock, const uint8_t* data, size_t len);
bool recv_all_tcp(uintptr_t sock, uint8_t* data, size_t len);
bool send_tcp_frame(uintptr_t sock, const std::vector<uint8_t>& payload);
bool recv_tcp_frame(uintptr_t sock, std::vector<uint8_t>& out_payload, size_t max_len = 32 * 1024 * 1024);

void configure_tcp_low_latency(uintptr_t sock, bool nodelay);
void configure_udp_socket(uintptr_t sock, bool dscp_qos);

// Deterministic 64-bit peer tag for UDP multiplexing (first 8 bytes of SHA-256(peer_id))
uint64_t compute_peer_tag(const std::string& peer_id);

} // namespace desklink
