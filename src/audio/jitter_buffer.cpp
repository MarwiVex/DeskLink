#include "audio/jitter_buffer.h"

#include <algorithm>
#include <cmath>

namespace desklink {

AudioJitterBuffer::AudioJitterBuffer(uint32_t sample_rate, uint8_t channels, uint32_t target_ms)
    : sample_rate_(std::max<uint32_t>(8000, sample_rate)),
      channels_(std::clamp<uint8_t>(channels, 1, 8)) {
    capacity_frames_ = std::max<size_t>(256, static_cast<size_t>(static_cast<double>(sample_rate_) * 0.25)); // 250ms hard cap
    ring_.assign(capacity_frames_ * channels_, 0.0f);
    set_target_ms(target_ms);
}

void AudioJitterBuffer::sync_telemetry_unlocked() {
    atomic_size_frames_.store(size_frames_, std::memory_order_relaxed);
    atomic_target_total_frames_.store(target_frames_ + adaptive_extra_frames_, std::memory_order_relaxed);
    atomic_underruns_.store(underrun_count_, std::memory_order_relaxed);
    atomic_started_.store(started_, std::memory_order_relaxed);
}

void AudioJitterBuffer::set_target_ms(uint32_t target_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    target_frames_ = static_cast<double>(sample_rate_) * static_cast<double>(std::clamp(target_ms, 2u, 100u)) / 1000.0;
    sync_telemetry_unlocked();
}

void AudioJitterBuffer::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    head_frame_ = 0;
    tail_frame_ = 0;
    size_frames_ = 0;
    started_ = false;
    dtx_draining_ = false;
    need_fade_in_ = true;
    fade_in_pos_ = 0;
    avg_fill_frames_ = 0.0;
    read_frac_pos_ = 0.0;
    adaptive_extra_frames_ = 0.0;
    fade_out_pos_ = 0;
    empty_stall_frames_ = 0;
    last_frame_.fill(0.0f);
    sync_telemetry_unlocked();
}

void AudioJitterBuffer::notify_dtx_pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    dtx_draining_ = true;
}

void AudioJitterBuffer::push_frame(const float* interleaved_samples, size_t frames_per_channel) {
    if (!interleaved_samples || frames_per_channel == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);

    dtx_draining_ = false;
    if (frames_per_channel > capacity_frames_) {
        interleaved_samples += (frames_per_channel - capacity_frames_) * channels_;
        frames_per_channel = capacity_frames_;
    }

    if (size_frames_ + frames_per_channel > capacity_frames_) {
        const size_t desired_keep = static_cast<size_t>(target_frames_ + adaptive_extra_frames_);
        const size_t max_keep = capacity_frames_ - frames_per_channel;
        const size_t keep_existing = std::min(desired_keep, max_keep);
        const size_t drop_frames = (size_frames_ > keep_existing) ? (size_frames_ - keep_existing) : 0;

        if (started_ && drop_frames > 0 && size_frames_ > drop_frames) {
            // Apply a smooth 2 ms crossfade at the splice point instead of an abrupt jump
            const size_t xfade_target = std::max<size_t>(1, (sample_rate_ * 2) / 1000);
            const size_t xfade = std::min<size_t>({xfade_target, size_frames_ - drop_frames, drop_frames});
            for (size_t k = 0; k < xfade; ++k) {
                const float alpha = static_cast<float>(k + 1) / static_cast<float>(xfade + 1);
                const size_t old_slot = ((head_frame_ + k) % capacity_frames_) * channels_;
                const size_t new_slot = ((head_frame_ + drop_frames + k) % capacity_frames_) * channels_;
                for (uint8_t ch = 0; ch < channels_; ++ch) {
                    ring_[new_slot + ch] = ring_[old_slot + ch] * (1.0f - alpha) + ring_[new_slot + ch] * alpha;
                }
            }
        }
        head_frame_ = (head_frame_ + drop_frames) % capacity_frames_;
        size_frames_ -= drop_frames;
        avg_fill_frames_ = static_cast<double>(size_frames_);
        // Preserve fractional read phase (keep within [0, 1))
        if (read_frac_pos_ >= 1.0) {
            read_frac_pos_ -= std::floor(read_frac_pos_);
        }
    }

    // Write incoming frames into circular ring buffer without any heap allocation
    const size_t first_frames = std::min(frames_per_channel, capacity_frames_ - tail_frame_);
    std::copy_n(interleaved_samples, first_frames * channels_, ring_.data() + tail_frame_ * channels_);
    const size_t rem_frames = frames_per_channel - first_frames;
    if (rem_frames > 0) {
        std::copy_n(interleaved_samples + first_frames * channels_, rem_frames * channels_, ring_.data());
    }
    tail_frame_ = (tail_frame_ + frames_per_channel) % capacity_frames_;
    size_frames_ += frames_per_channel;
    empty_stall_frames_ = 0;

    // Pre-roll: wait for target_frames_ + half WASAPI period (5 ms) before starting playback
    const size_t preroll_frames = static_cast<size_t>(target_frames_ + adaptive_extra_frames_) + (sample_rate_ / 200);
    if (!started_ && size_frames_ >= preroll_frames) {
        started_ = true;
        need_fade_in_ = true;
        fade_in_pos_ = 0;
        avg_fill_frames_ = static_cast<double>(size_frames_);
    }

    // Slowly relax adaptive buffer growth if stream stays healthy
    adaptive_extra_frames_ = std::max(0.0, adaptive_extra_frames_ * 0.999);
    sync_telemetry_unlocked();
}

size_t AudioJitterBuffer::pop_frames(float* out_interleaved, size_t requested_frames) {
    if (!out_interleaved || requested_frames == 0) return 0;
    std::lock_guard<std::mutex> lock(mutex_);

    if (!started_) {
        std::fill_n(out_interleaved, requested_frames * channels_, 0.0f);
        return 0;
    }

    const size_t fade_len = std::max<size_t>(1, (sample_rate_ * 2) / 1000);
    const size_t max_stall_frames = (sample_rate_ * 50) / 1000; // Re-preroll only after > 50 ms empty stall

    auto write_fade_tail = [&](size_t start_frame) {
        for (size_t rem = start_frame; rem < requested_frames; ++rem) {
            if (fade_out_pos_ < fade_len) {
                ++fade_out_pos_;
                const float g = 1.0f - static_cast<float>(fade_out_pos_) / static_cast<float>(fade_len);
                for (uint8_t ch = 0; ch < channels_; ++ch) {
                    out_interleaved[rem * channels_ + ch] = last_frame_[ch] * g;
                }
                if (fade_out_pos_ >= fade_len) {
                    last_frame_.fill(0.0f);
                }
            } else {
                for (uint8_t ch = 0; ch < channels_; ++ch) {
                    out_interleaved[rem * channels_ + ch] = 0.0f;
                }
            }
        }
    };

    if (size_frames_ == 0) {
        read_frac_pos_ = 0.0;
        write_fade_tail(0);
        if (dtx_draining_) {
            // Intentional VAD/DTX pause: settle cleanly without inflating latency or counting underruns
            started_ = false;
            dtx_draining_ = false;
            need_fade_in_ = true;
            fade_in_pos_ = 0;
            empty_stall_frames_ = 0;
            sync_telemetry_unlocked();
            return 0;
        }
        underrun_count_++;
        adaptive_extra_frames_ = std::min(static_cast<double>(sample_rate_) * 0.04,
                                          adaptive_extra_frames_ + static_cast<double>(sample_rate_) * 0.005);
        need_fade_in_ = true;
        fade_in_pos_ = 0;
        empty_stall_frames_ += requested_frames;
        if (empty_stall_frames_ > max_stall_frames) {
            started_ = false;
            empty_stall_frames_ = 0;
        }
        sync_telemetry_unlocked();
        return 0;
    }

    fade_out_pos_ = 0;
    empty_stall_frames_ = 0;

    const double desired = target_frames_ + adaptive_extra_frames_ + static_cast<double>(sample_rate_ / 200);
    avg_fill_frames_ = avg_fill_frames_ * 0.98 + static_cast<double>(size_frames_) * 0.02;

    // Dual-slope clock-drift compensation: imperceptible +/-0.15% near target, faster catch-up up to +0.5% on Wi-Fi bursts
    const double err = avg_fill_frames_ - desired;
    const double burst_thresh = std::max(desired, static_cast<double>(sample_rate_) * 0.025);
    const double max_step = (err > burst_thresh) ? 1.005 : 1.0015;
    const double denom = (err > burst_thresh) ? (static_cast<double>(sample_rate_) * 1.5) : (static_cast<double>(sample_rate_) * 4.0);
    const double step = std::clamp(1.0 + err / denom, 0.9985, max_step);

    size_t produced = 0;
    for (size_t i = 0; i < requested_frames; ++i) {
        const size_t idx0 = static_cast<size_t>(read_frac_pos_);
        if (idx0 >= size_frames_) {
            head_frame_ = (head_frame_ + size_frames_) % capacity_frames_;
            size_frames_ = 0;
            read_frac_pos_ = 0.0;
            write_fade_tail(i);
            if (dtx_draining_) {
                started_ = false;
                dtx_draining_ = false;
                need_fade_in_ = true;
                fade_in_pos_ = 0;
                empty_stall_frames_ = 0;
                sync_telemetry_unlocked();
                return produced;
            }
            underrun_count_++;
            adaptive_extra_frames_ = std::min(static_cast<double>(sample_rate_) * 0.04,
                                              adaptive_extra_frames_ + static_cast<double>(sample_rate_) * 0.005);
            need_fade_in_ = true;
            fade_in_pos_ = 0;
            empty_stall_frames_ += (requested_frames - i);
            if (empty_stall_frames_ > max_stall_frames) {
                started_ = false;
                empty_stall_frames_ = 0;
            }
            sync_telemetry_unlocked();
            return produced;
        }

        float fade_in_gain = 1.0f;
        if (need_fade_in_) {
            ++fade_in_pos_;
            fade_in_gain = static_cast<float>(fade_in_pos_) / static_cast<float>(fade_len);
            if (fade_in_pos_ >= fade_len) {
                need_fade_in_ = false;
                fade_in_pos_ = 0;
            }
        }

        const size_t idx1 = std::min(idx0 + 1, size_frames_ - 1);
        const float frac = static_cast<float>(read_frac_pos_ - static_cast<double>(idx0));
        const size_t slot0 = ((head_frame_ + idx0) % capacity_frames_) * channels_;
        const size_t slot1 = ((head_frame_ + idx1) % capacity_frames_) * channels_;
        for (uint8_t ch = 0; ch < channels_; ++ch) {
            const float s0 = ring_[slot0 + ch];
            const float s1 = ring_[slot1 + ch];
            const float val = (s0 + (s1 - s0) * frac) * fade_in_gain;
            out_interleaved[i * channels_ + ch] = val;
            last_frame_[ch] = val;
        }
        read_frac_pos_ += step;
        produced++;
    }

    const size_t consumed_frames = std::min(size_frames_, static_cast<size_t>(read_frac_pos_));
    if (consumed_frames > 0) {
        head_frame_ = (head_frame_ + consumed_frames) % capacity_frames_;
        size_frames_ -= consumed_frames;
        read_frac_pos_ -= static_cast<double>(consumed_frames);
    }
    sync_telemetry_unlocked();
    return produced;
}

double AudioJitterBuffer::current_depth_ms() const {
    return (static_cast<double>(atomic_size_frames_.load(std::memory_order_relaxed)) * 1000.0) /
           static_cast<double>(sample_rate_);
}

double AudioJitterBuffer::target_depth_ms() const {
    return (atomic_target_total_frames_.load(std::memory_order_relaxed) * 1000.0) /
           static_cast<double>(sample_rate_);
}

uint64_t AudioJitterBuffer::underruns() const {
    return atomic_underruns_.load(std::memory_order_relaxed);
}

bool AudioJitterBuffer::is_started() const {
    return atomic_started_.load(std::memory_order_relaxed);
}

} // namespace desklink
