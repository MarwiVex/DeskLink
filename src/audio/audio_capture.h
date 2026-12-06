#pragma once

#include "common/types.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace desklink {

using AudioCapturedCallback = std::function<void(const float* interleaved_stereo, uint16_t frames_per_ch)>;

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

private:
    void capture_thread_proc();

    AudioCaptureSource source_ = AudioCaptureSource::SystemLoopback;
    uint32_t target_pid_ = 0;
    bool exclude_pid_ = false;
    std::atomic<uint32_t> target_sample_rate_{48000};
    std::atomic<uint8_t> target_bit_depth_{16};
    bool exclusive_mode_ = false;
    std::atomic<uint32_t> frame_us_{10000};
    AudioCapturedCallback on_frame_;

    std::atomic<bool> running_{false};
    void* stop_event_ = nullptr;
    std::thread worker_;
};

} // namespace desklink
