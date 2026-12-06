#pragma once

#include "common/types.h"

#include <array>
#include <cstdint>
#include <mutex>

namespace desklink {

/**
 * Per-peer real-time network & audio telemetry tracker.
 * Computes RTT, RFC 3550 EWMA jitter, packet loss %, and RX/TX bitrates.
 */
class PeerTelemetry {
public:
    static constexpr size_t kHistorySize = 120;

    void record_ping_rtt(double rtt_ms);
    void record_udp_arrival(uint32_t seq, uint64_t remote_ts_us, uint64_t local_rx_us, size_t bytes);
    void record_tx_bytes(size_t bytes);
    void record_rx_bytes(size_t bytes);
    void set_audio_jitter_depth_ms(double depth_ms);

    // Call periodically (e.g. every 500ms) to update kbps & push chart samples
    void tick(uint64_t now_us);

    TelemetrySnapshot snapshot() const;
    std::array<float, kHistorySize> rtt_history() const;
    std::array<float, kHistorySize> jitter_history() const;

private:
    mutable std::mutex mutex_;
    TelemetrySnapshot snap_;

    // RFC 3550 jitter state
    bool has_last_transit_ = false;
    double last_transit_us_ = 0.0;
    double ewma_jitter_us_ = 0.0;

    // Packet loss tracking
    bool has_last_seq_ = false;
    uint32_t last_seq_ = 0;
    uint64_t expected_packets_ = 0;
    uint64_t lost_packets_ = 0;

    // Bandwidth accumulators
    uint64_t tx_bytes_accum_ = 0;
    uint64_t rx_bytes_accum_ = 0;
    uint64_t last_tick_us_ = 0;

    // Chart history
    std::array<float, kHistorySize> rtt_hist_{};
    std::array<float, kHistorySize> jitter_hist_{};
    size_t hist_idx_ = 0;
};

} // namespace desklink
