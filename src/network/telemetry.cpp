#include "network/telemetry.h"

#include <algorithm>
#include <cmath>

namespace desklink {

void PeerTelemetry::record_ping_rtt(double rtt_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (snap_.rtt_ms <= 0.0) {
        snap_.rtt_ms = rtt_ms;
    } else {
        snap_.rtt_ms = snap_.rtt_ms * 0.8 + rtt_ms * 0.2;
    }
}

void PeerTelemetry::record_udp_arrival(uint32_t seq, uint64_t remote_ts_us, uint64_t local_rx_us, size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    snap_.packets_recv++;
    rx_bytes_accum_ += bytes;

    if (!has_last_seq_) {
        has_last_seq_ = true;
        last_seq_ = seq;
        expected_packets_ = 1;
    } else if (seq > last_seq_) {
        const uint32_t gap = seq - last_seq_;
        expected_packets_ += gap;
        if (gap > 1) {
            lost_packets_ += (gap - 1);
            snap_.packets_lost = lost_packets_;
        }
        last_seq_ = seq;
    }

    if (expected_packets_ > 0) {
        snap_.packet_loss_pct = std::clamp(
            100.0 * static_cast<double>(lost_packets_) / static_cast<double>(expected_packets_),
            0.0, 100.0);
    }

    if (remote_ts_us > 0) {
        const double transit = static_cast<double>(local_rx_us) - static_cast<double>(remote_ts_us);
        if (has_last_transit_) {
            const double d = std::abs(transit - last_transit_us_);
            ewma_jitter_us_ += (d - ewma_jitter_us_) / 16.0;
            snap_.jitter_ms = ewma_jitter_us_ / 1000.0;
        }
        last_transit_us_ = transit;
        has_last_transit_ = true;
    }
}

void PeerTelemetry::record_tx_bytes(size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    snap_.packets_sent++;
    tx_bytes_accum_ += bytes;
}

void PeerTelemetry::record_rx_bytes(size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    rx_bytes_accum_ += bytes;
}

void PeerTelemetry::record_fec_recovery() {
    std::lock_guard<std::mutex> lock(mutex_);
    snap_.fec_recovered++;
}

void PeerTelemetry::set_audio_metrics(double jitter_depth_ms, double e2e_latency_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    snap_.audio_jitter_depth_ms = jitter_depth_ms;
    snap_.audio_e2e_latency_ms = e2e_latency_ms;
}

void PeerTelemetry::tick(uint64_t now_us) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (last_tick_us_ == 0) {
        last_tick_us_ = now_us;
        tx_bytes_accum_ = 0;
        rx_bytes_accum_ = 0;
        return;
    }
    const double dt_s = static_cast<double>(now_us - last_tick_us_) / 1'000'000.0;
    if (dt_s >= 0.25) {
        snap_.tx_kbps = (static_cast<double>(tx_bytes_accum_) * 8.0) / (dt_s * 1000.0);
        snap_.rx_kbps = (static_cast<double>(rx_bytes_accum_) * 8.0) / (dt_s * 1000.0);
        tx_bytes_accum_ = 0;
        rx_bytes_accum_ = 0;
        last_tick_us_ = now_us;

        rtt_hist_[hist_idx_] = static_cast<float>(snap_.rtt_ms);
        jitter_hist_[hist_idx_] = static_cast<float>(snap_.jitter_ms);
        hist_idx_ = (hist_idx_ + 1) % kHistorySize;
    }
}

TelemetrySnapshot PeerTelemetry::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snap_;
}

std::array<float, PeerTelemetry::kHistorySize> PeerTelemetry::rtt_history() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::array<float, kHistorySize> ordered{};
    for (size_t i = 0; i < kHistorySize; ++i) {
        ordered[i] = rtt_hist_[(hist_idx_ + i) % kHistorySize];
    }
    return ordered;
}

std::array<float, PeerTelemetry::kHistorySize> PeerTelemetry::jitter_history() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::array<float, kHistorySize> ordered{};
    for (size_t i = 0; i < kHistorySize; ++i) {
        ordered[i] = jitter_hist_[(hist_idx_ + i) % kHistorySize];
    }
    return ordered;
}

} // namespace desklink
