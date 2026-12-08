#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace desklink {

/**
 * Adaptive jitter buffer with fractional linear resampling for clock-drift compensation.
 * Pre-allocated circular ring buffer ensures zero heap allocations in Pro Audio callbacks.
 * Prevents buffer underruns/overruns and eliminates clicks/pops across independent PC audio clocks.
 */
class AudioJitterBuffer {
public:
    explicit AudioJitterBuffer(uint32_t sample_rate = 48000, uint8_t channels = 2, uint32_t target_ms = 10);

    void set_target_ms(uint32_t target_ms);
    void reset();
    void notify_dtx_pause();

    void push_frame(const float* interleaved_samples, size_t frames_per_channel);
    size_t pop_frames(float* out_interleaved, size_t requested_frames);

    double current_depth_ms() const;
    double target_depth_ms() const;
    uint64_t underruns() const;
    bool is_started() const;

private:
    void sync_telemetry_unlocked();

    mutable std::mutex mutex_;
    uint32_t sample_rate_ = 48000;
    uint8_t channels_ = 2;
    double target_frames_ = 480.0;
    double adaptive_extra_frames_ = 0.0;
    double avg_fill_frames_ = 0.0;
    double read_frac_pos_ = 0.0;

    std::vector<float> ring_; // Pre-allocated circular ring buffer (capacity_frames_ * channels_)
    size_t capacity_frames_ = 0;
    size_t head_frame_ = 0;
    size_t tail_frame_ = 0;
    size_t size_frames_ = 0;

    std::array<float, 8> last_frame_{};
    size_t fade_out_pos_ = 0;
    size_t fade_in_pos_ = 0;
    bool need_fade_in_ = true;
    bool dtx_draining_ = false;
    size_t empty_stall_frames_ = 0;
    bool started_ = false;
    uint64_t underrun_count_ = 0;

    // Lock-free snapshots for telemetry/UI reads without blocking Pro Audio threads
    std::atomic<size_t> atomic_size_frames_{0};
    std::atomic<double> atomic_target_total_frames_{480.0};
    std::atomic<uint64_t> atomic_underruns_{0};
    std::atomic<bool> atomic_started_{false};
};

} // namespace desklink
