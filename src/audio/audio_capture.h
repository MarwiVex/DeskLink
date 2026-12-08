#pragma once

#include "common/types.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace desklink {

using AudioCapturedCallback = std::function<void(const float* interleaved_stereo, uint16_t frames_per_ch)>;

/**
 * Stateful 2:1 anti-aliased stereo decimator (96 kHz -> 48 kHz) using a
 * 31-tap Blackman-windowed sinc linear-phase low-pass FIR filter.
 */
class StereoDecimator2x {
public:
    static constexpr size_t kNumTaps = 31;

    StereoDecimator2x();
    void reset();
    void process(const float* in_96k_stereo, size_t in_frames, std::vector<float>& out_48k_stereo);

private:
    std::array<float, kNumTaps> coeffs_{};
    std::vector<float> hist_; // Unprocessed tail frames in stereo interleaved layout
};

/**
 * Stateful continuous stereo resampler with Catmull-Rom cubic Hermite interpolation.
 * Preserves fractional sample phase across callbacks with zero sample loss.
 */
class StereoResampler {
public:
    StereoResampler();

    void reset();
    size_t required_input_frames(size_t out_frames, uint32_t src_rate, uint32_t dst_rate) const;

    void process(const float* interleaved_stereo,
                 size_t in_frames,
                 uint32_t src_rate,
                 uint32_t dst_rate,
                 std::vector<float>& out_stereo,
                 size_t max_out_frames = SIZE_MAX);

    void process_silence(size_t in_frames,
                         uint32_t src_rate,
                         uint32_t dst_rate,
                         std::vector<float>& out_stereo,
                         size_t max_out_frames = SIZE_MAX);

    double phase() const { return phase_; }

private:
    void run_cubic_loop(uint32_t src_rate, uint32_t dst_rate, std::vector<float>& out_stereo, size_t max_out_frames);

    std::vector<float> buf_;
    double phase_ = 1.0;
    bool seeded_ = false;
    uint32_t last_src_rate_ = 0;
    uint32_t last_dst_rate_ = 0;
};

/**
 * Event-driven WASAPI capture engine supporting:
 * - System-wide WASAPI Loopback
 * - Windows 10/11 Per-Process Loopback (ActivateAudioInterfaceAsync)
 * - Microphone Capture (eCapture) with optional WASAPI Exclusive Mode (24-bit/96kHz)
 */
class AudioCapture {
public:
    AudioCapture() = default;
    ~AudioCapture();

    bool start(AudioCaptureSource source,
               uint32_t target_pid,
               bool exclude_pid,
               uint32_t target_sample_rate,
               uint8_t target_bit_depth,
               bool exclusive_mode,
               uint32_t frame_us,
               AudioCapturedCallback on_frame);
    void stop();

    void set_frame_us(uint32_t frame_us);
    bool is_running() const { return running_.load(std::memory_order_acquire); }
    uint32_t actual_sample_rate() const { return actual_sample_rate_.load(std::memory_order_acquire); }

    static void downmix_to_stereo(const float* interleaved_src,
                                  size_t num_frames,
                                  uint16_t src_channels,
                                  uint32_t channel_mask,
                                  std::vector<float>& out_stereo);

private:
    void capture_thread_proc();

    AudioCaptureSource source_ = AudioCaptureSource::SystemLoopback;
    uint32_t target_pid_ = 0;
    bool exclude_pid_ = false;
    std::atomic<uint32_t> target_sample_rate_{48000};
    std::atomic<uint32_t> actual_sample_rate_{48000};
    std::atomic<uint8_t> target_bit_depth_{16};
    bool exclusive_mode_ = false;
    std::atomic<uint32_t> frame_us_{10000};
    AudioCapturedCallback on_frame_;

    std::atomic<bool> running_{false};
    void* stop_event_ = nullptr;
    std::thread worker_;
};

} // namespace desklink
