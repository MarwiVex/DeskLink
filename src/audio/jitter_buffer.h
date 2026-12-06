#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace desklink {

/**
 * Adaptive jitter buffer with fractional linear resampling for clock-drift compensation.
 * Prevents buffer underruns/overruns and eliminates clicks/pops across independent PC audio clocks.
 */
class AudioJitterBuffer {
public:
    explicit AudioJitterBuffer(uint32_t sample_rate = 48000, uint8_t channels = 2, uint32_t target_ms = 10);

    void set_target_ms(uint32_t target_ms);
    void reset();

    void push_frame(const float* interleaved_samples, size_t frames_per_channel);
    size_t pop_frames(float* out_interleaved, size_t requested_frames);

    double current_depth_ms() const;
    double target_depth_ms() const;
    uint64_t underruns() const;

private:
    mutable std::mutex mutex_;
    uint32_t sample_rate_ = 48000;
    uint8_t channels_ = 2;
    double target_frames_ = 480.0;
    double adaptive_extra_frames_ = 0.0;
    double avg_fill_frames_ = 0.0;
    double read_frac_pos_ = 0.0;

    std::deque<float> samples_; // interleaved
    float last_frame_[8]{};
    bool started_ = false;
    uint64_t underrun_count_ = 0;
};

} // namespace desklink
