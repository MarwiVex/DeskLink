#pragma once

#include "common/types.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace desklink {

using AudioCapturedCallback = std::function<void(const float* interleaved_48k_stereo, uint16_t frames_per_ch)>;

/**
 * Event-driven WASAPI capture engine supporting:
 * - System-wide WASAPI Loopback (eRender + AUDCLNT_STREAMFLAGS_LOOPBACK)
 * - Windows 10/11 Per-Process Loopback (ActivateAudioInterfaceAsync)
 * - Microphone Capture (eCapture)
 * Normalizes captured format to 48 kHz stereo float32 in fixed frame_us slices.
 */
class AudioCapture {
public:
    AudioCapture() = default;
    ~AudioCapture();

    bool start(AudioCaptureSource source,
               uint32_t target_pid,
               bool exclude_pid,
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
    std::atomic<uint32_t> frame_us_{5000};
    AudioCapturedCallback on_frame_;

    std::atomic<bool> running_{false};
    void* stop_event_ = nullptr;
    std::thread worker_;
};

} // namespace desklink
