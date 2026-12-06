#include "audio/jitter_buffer.h"

#include <algorithm>
#include <cmath>

namespace desklink {

AudioJitterBuffer::AudioJitterBuffer(uint32_t sample_rate, uint8_t channels, uint32_t target_ms)
    : sample_rate_(sample_rate), channels_(channels) {
    set_target_ms(target_ms);
}

void AudioJitterBuffer::set_target_ms(uint32_t target_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    target_frames_ = static_cast<double>(sample_rate_) * static_cast<double>(std::clamp(target_ms, 5u, 100u)) / 1000.0;
}

void AudioJitterBuffer::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    samples_.clear();
    started_ = false;
    avg_fill_frames_ = 0.0;
    read_frac_pos_ = 0.0;
    adaptive_extra_frames_ = 0.0;
    for (float& f : last_frame_) f = 0.0f;
}

void AudioJitterBuffer::push_frame(const float* interleaved_samples, size_t frames_per_channel) {
    if (!interleaved_samples || frames_per_channel == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);

    const size_t max_frames = static_cast<size_t>(sample_rate_ * 0.25); // 250ms hard cap
    const size_t cur_frames = samples_.size() / channels_;
    if (cur_frames + frames_per_channel > max_frames) {
        const size_t keep_frames = static_cast<size_t>(target_frames_ + adaptive_extra_frames_);
        const size_t drop_frames = (cur_frames + frames_per_channel) > keep_frames
            ? (cur_frames + frames_per_channel - keep_frames)
            : 0;
        const size_t drop_samples = std::min(samples_.size(), drop_frames * channels_);
        samples_.erase(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(drop_samples));
        read_frac_pos_ = 0.0;
    }

    const size_t count = frames_per_channel * channels_;
    samples_.insert(samples_.end(), interleaved_samples, interleaved_samples + count);

    // Pre-roll: wait for target_frames_ + 1 WASAPI period (10ms) before starting playback
    const size_t preroll_frames = static_cast<size_t>(target_frames_ + adaptive_extra_frames_) + (sample_rate_ / 100);
    if (!started_ && (samples_.size() / channels_) >= preroll_frames) {
        started_ = true;
        avg_fill_frames_ = static_cast<double>(samples_.size() / channels_);
    }

    // Slowly relax adaptive buffer growth if stream stays healthy
    adaptive_extra_frames_ = std::max(0.0, adaptive_extra_frames_ * 0.999);
}

size_t AudioJitterBuffer::pop_frames(float* out_interleaved, size_t requested_frames) {
    if (!out_interleaved || requested_frames == 0) return 0;
    std::lock_guard<std::mutex> lock(mutex_);

    const size_t avail_frames = samples_.size() / channels_;
    if (!started_ || avail_frames == 0) {
        std::fill(out_interleaved, out_interleaved + requested_frames * channels_, 0.0f);
        return 0;
    }

    const double desired = target_frames_ + adaptive_extra_frames_ + static_cast<double>(sample_rate_ / 200);
    avg_fill_frames_ = avg_fill_frames_ * 0.98 + static_cast<double>(avail_frames) * 0.02;

    // Gentle clock-drift compensation (±0.15% max pitch-imperceptible rate adjustment)
    const double err = avg_fill_frames_ - desired;
    const double step = std::clamp(1.0 + err / (static_cast<double>(sample_rate_) * 4.0), 0.9985, 1.0015);

    size_t produced = 0;
    for (size_t i = 0; i < requested_frames; ++i) {
        const size_t idx0 = static_cast<size_t>(read_frac_pos_);
        if (idx0 >= avail_frames) {
            // Buffer exhausted mid-callback: smoothly fade tail without wiping buffer state
            underrun_count_++;
            adaptive_extra_frames_ = std::min(static_cast<double>(sample_rate_) * 0.04,
                                              adaptive_extra_frames_ + static_cast<double>(sample_rate_) * 0.005);
            for (size_t rem = i; rem < requested_frames; ++rem) {
                for (uint8_t ch = 0; ch < channels_; ++ch) {
                    last_frame_[ch] *= 0.96f;
                    out_interleaved[rem * channels_ + ch] = last_frame_[ch];
                }
            }
            samples_.clear();
            read_frac_pos_ = 0.0;
            started_ = false;
            return produced;
        }

        const size_t idx1 = std::min(idx0 + 1, avail_frames - 1);
        const float frac = static_cast<float>(read_frac_pos_ - static_cast<double>(idx0));
        for (uint8_t ch = 0; ch < channels_; ++ch) {
            const float s0 = samples_[idx0 * channels_ + ch];
            const float s1 = samples_[idx1 * channels_ + ch];
            const float val = s0 + (s1 - s0) * frac;
            out_interleaved[i * channels_ + ch] = val;
            last_frame_[ch] = val;
        }
        read_frac_pos_ += step;
        produced++;
    }

    const size_t consumed_frames = static_cast<size_t>(read_frac_pos_);
    if (consumed_frames > 0) {
        const size_t erase_samples = std::min(samples_.size(), consumed_frames * channels_);
        samples_.erase(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(erase_samples));
        read_frac_pos_ -= static_cast<double>(consumed_frames);
    }
    return produced;
}

double AudioJitterBuffer::current_depth_ms() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (static_cast<double>(samples_.size() / channels_) * 1000.0) / static_cast<double>(sample_rate_);
}

double AudioJitterBuffer::target_depth_ms() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ((target_frames_ + adaptive_extra_frames_) * 1000.0) / static_cast<double>(sample_rate_);
}

uint64_t AudioJitterBuffer::underruns() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return underrun_count_;
}

} // namespace desklink
