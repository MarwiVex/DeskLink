#pragma once

#include "audio/audio_capture.h"
#include "audio/audio_codec.h"
#include "audio/jitter_buffer.h"
#include "common/types.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace desklink {

struct PeerAudioPlaybackStats {
    float vu_left = 0.0f;
    float vu_right = 0.0f;
    double jitter_depth_ms = 0.0;
    double wasapi_period_ms = 10.0;
    uint64_t underruns = 0;
};

/**
 * Event-driven WASAPI multi-peer audio mixer & renderer:
 * - Supports Shared and Exclusive mode (with Shared fallback)
 * - Supports 48 / 96 kHz and 16 / 24-bit (in-32 or packed) output
 * - Distinct per-peer, per-stream jitter buffers and continuous cubic resampling
 * - Per-peer gain, mute, VU meters, Auto-Ducking, and VB-Cable detection
 */
class AudioPlayback {
public:
    AudioPlayback() = default;
    ~AudioPlayback();

    static std::vector<AudioDeviceItem> enumerate_render_devices();

    bool start(const std::string& device_id = "",
               uint32_t sample_rate = 48000,
               uint8_t bit_depth = 16,
               bool exclusive_mode = false);
    void stop();

    void set_initial_jitter_ms(uint32_t ms);
    void set_auto_ducking(bool enabled, float factor);
    void set_focused_peer(const PeerId& peer_id);

    void set_peer_mix(const PeerId& peer_id, float gain, bool muted);
    void push_peer_pcm(const PeerId& peer_id, const float* interleaved_stereo,
                       size_t frames_per_ch, uint32_t stream_sample_rate = 48000);
    void push_peer_pcm(const PeerId& peer_id, uint8_t stream_id, const float* interleaved_stereo,
                       size_t frames_per_ch, uint32_t stream_sample_rate = 48000);
    void notify_peer_dtx_pause(const PeerId& peer_id, uint8_t stream_id);
    void remove_peer(const PeerId& peer_id);

    PeerAudioPlaybackStats get_peer_stats(const PeerId& peer_id) const;
    double wasapi_period_ms() const { return wasapi_period_ms_.load(std::memory_order_relaxed); }

    static float soft_clip(float x) noexcept;

private:
    using ChannelKey = std::pair<PeerId, uint8_t>;

    struct PeerMixConfig {
        float gain = 1.0f;
        bool muted = false;
    };

    struct PeerChannel {
        AudioJitterBuffer jitter;
        StereoDecimator2x decimator;
        StereoResampler resampler;
        uint32_t rate = 48000;
        std::atomic<float> gain{1.0f};
        std::atomic<bool> muted{false};
        std::atomic<float> vu_l{0.0f};
        std::atomic<float> vu_r{0.0f};
        float smoothed_gain = 1.0f;
        PeerChannel(uint32_t sr, uint32_t j_ms, float init_gain = 1.0f, bool init_muted = false)
            : jitter(sr, kAudioChannels, j_ms),
              rate(sr),
              gain(init_gain),
              muted(init_muted),
              smoothed_gain(init_muted ? 0.0f : init_gain) {}
    };

    void playback_thread_proc();
    std::shared_ptr<PeerChannel> get_or_create_channel(const PeerId& peer_id, uint8_t stream_id, uint32_t stream_rate);

    std::string device_id_;
    uint32_t target_sample_rate_ = 48000;
    uint8_t target_bit_depth_ = 16;
    bool exclusive_mode_ = false;
    std::atomic<uint32_t> initial_jitter_ms_{20};
    std::atomic<bool> auto_ducking_{false};
    std::atomic<float> ducking_factor_{0.25f};
    std::atomic<double> wasapi_period_ms_{10.0};

    mutable std::mutex focus_mutex_;
    PeerId focused_peer_;

    mutable std::mutex channels_mutex_;
    std::map<PeerId, PeerMixConfig> peer_mix_;
    std::map<ChannelKey, std::shared_ptr<PeerChannel>> channels_;

    std::atomic<bool> running_{false};
    void* stop_event_ = nullptr;
    std::thread worker_;
};

} // namespace desklink
