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

void PeerTelemetry::record_udp_arrival(UdpStreamKind kind, uint32_t seq, uint64_t remote_ts_us,
                                       uint64_t local_rx_us, size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    snap_.packets_recv++;
    rx_bytes_accum_ += bytes;

    const size_t idx = static_cast<size_t>(kind) < streams_.size() ? static_cast<size_t>(kind) : 0;
    StreamState& st = streams_[idx];

    if (!st.has_last_seq) {
        st.has_last_seq = true;
        st.last_seq = seq;
        expected_packets_ += 1;
        window_expected_ += 1;
    } else {
        const int32_t delta = static_cast<int32_t>(seq - st.last_seq);
        if (delta > 0) {
            const uint32_t gap = static_cast<uint32_t>(delta);
            expected_packets_ += gap;
            window_expected_ += gap;
            if (gap > 1) {
                lost_packets_ += (gap - 1);
                window_lost_ += (gap - 1);
                snap_.packets_lost = lost_packets_;
            }
            st.last_seq = seq;
        } else if (delta < -100) {
            // Peer restarted or sequence wrapped cleanly -> resync without logging huge fake loss
            st.last_seq = seq;
            expected_packets_ += 1;
            window_expected_ += 1;
        }
    }

    if (window_expected_ > 0 && window_expected_ <= 20) {
        const double inst = std::clamp(
            100.0 * static_cast<double>(window_lost_) / static_cast<double>(window_expected_), 0.0, 100.0);
        if (inst > snap_.packet_loss_pct) {
            snap_.packet_loss_pct = inst;
        }
    } else if (expected_packets_ > 0 && last_loss_window_us_ == 0) {
        snap_.packet_loss_pct = std::clamp(
            100.0 * static_cast<double>(lost_packets_) / static_cast<double>(expected_packets_),
            0.0, 100.0);
    }

    if (remote_ts_us > 0) {
        const double transit = static_cast<double>(local_rx_us) - static_cast<double>(remote_ts_us);
        if (st.has_last_transit) {
            const double d = std::abs(transit - st.last_transit_us);
            ewma_jitter_us_ += (d - ewma_jitter_us_) / 16.0;
            snap_.jitter_ms = ewma_jitter_us_ / 1000.0;
        }
        st.last_transit_us = transit;
        st.has_last_transit = true;
    }
}

void PeerTelemetry::record_udp_arrival(UdpStreamKind kind, uint32_t seq, uint64_t packet_bytes, uint64_t now_us) {
    record_udp_arrival(kind, seq, 0, now_us, static_cast<size_t>(packet_bytes));
}

void PeerTelemetry::record_udp_arrival(uint32_t seq, uint64_t remote_ts_us, uint64_t local_rx_us, size_t bytes) {
    record_udp_arrival(UdpStreamKind::Mouse, seq, remote_ts_us, local_rx_us, bytes);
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

void PeerTelemetry::reset_streams() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& st : streams_) {
        st = StreamState{};
    }
    window_expected_ = 0;
    window_lost_ = 0;
    last_loss_window_us_ = 0;
}

void PeerTelemetry::tick(uint64_t now_us) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (last_tick_us_ == 0) {
        last_tick_us_ = now_us;
        last_loss_window_us_ = now_us;
        tx_bytes_accum_ = 0;
        rx_bytes_accum_ = 0;
        return;
    }
    if (last_loss_window_us_ == 0) {
        last_loss_window_us_ = now_us;
    }
    const double loss_dt_s = static_cast<double>(now_us - last_loss_window_us_) / 1'000'000.0;
    if (loss_dt_s >= 1.0) {
        if (window_expected_ > 0) {
            const double inst_loss = std::clamp(
                100.0 * static_cast<double>(window_lost_) / static_cast<double>(window_expected_),
                0.0, 100.0);
            const double alpha = (inst_loss >= snap_.packet_loss_pct) ? 0.5 : 0.25;
            snap_.packet_loss_pct = snap_.packet_loss_pct * (1.0 - alpha) + inst_loss * alpha;
            window_expected_ = 0;
            window_lost_ = 0;
        } else {
            // Smooth decay toward 0 during idle periods
            snap_.packet_loss_pct *= 0.6;
            if (snap_.packet_loss_pct < 0.05) snap_.packet_loss_pct = 0.0;
        }
        last_loss_window_us_ = now_us;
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
