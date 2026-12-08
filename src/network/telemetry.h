#pragma once

#include "common/types.h"

#include <array>
#include <cstdint>
#include <mutex>

namespace desklink {

enum class UdpStreamKind : uint8_t {
    Mouse = 0,
    AudioSys = 1,
    AudioMic = 2
};

class PeerTelemetry {
public:
    static constexpr size_t kHistorySize = 120;

    void record_ping_rtt(double rtt_ms);
    void record_udp_arrival(UdpStreamKind kind, uint32_t seq, uint64_t remote_ts_us, uint64_t local_rx_us, size_t bytes);
    void record_udp_arrival(UdpStreamKind kind, uint32_t seq, uint64_t packet_bytes, uint64_t now_us);
    void record_udp_arrival(uint32_t seq, uint64_t remote_ts_us, uint64_t local_rx_us, size_t bytes);
    void record_tx_bytes(size_t bytes);
    void record_rx_bytes(size_t bytes);
    void record_fec_recovery();
    void set_audio_metrics(double jitter_depth_ms, double e2e_latency_ms);
    void reset_streams();

    void tick(uint64_t now_us);

    TelemetrySnapshot snapshot() const;
    std::array<float, kHistorySize> rtt_history() const;
    std::array<float, kHistorySize> jitter_history() const;

private:
    struct StreamState {
        bool has_last_seq = false;
        uint32_t last_seq = 0;
        bool has_last_transit = false;
        double last_transit_us = 0.0;
    };

    mutable std::mutex mutex_;
    TelemetrySnapshot snap_;

    double ewma_jitter_us_ = 0.0;
    std::array<StreamState, 3> streams_{};

    uint64_t expected_packets_ = 0;
    uint64_t lost_packets_ = 0;
    uint64_t window_expected_ = 0;
    uint64_t window_lost_ = 0;
    uint64_t last_loss_window_us_ = 0;

    uint64_t tx_bytes_accum_ = 0;
    uint64_t rx_bytes_accum_ = 0;
    uint64_t last_tick_us_ = 0;

    std::array<float, kHistorySize> rtt_hist_{};
    std::array<float, kHistorySize> jitter_hist_{};
    size_t hist_idx_ = 0;
};

} // namespace desklink
