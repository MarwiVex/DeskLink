#pragma once

#include "audio/audio_codec.h"
#include "audio/jitter_buffer.h"
#include "common/types.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace desklink {

struct PeerAudioPlaybackStats {
    float vu_left = 0.0f;
    float vu_right = 0.0f;
    double jitter_depth_ms = 0.0;
    uint64_t underruns = 0;
};

/**
 * Event-driven WASAPI multi-peer audio mixer & renderer.
 * Supports per-peer gain, mute, live VU meters, Auto-Ducking (Follow-Focus),
 * and device selection (including VB-Cable virtual audio devices for remote mic).
 */
class AudioPlayback {
public:
    AudioPlayback() = default;
    ~AudioPlayback();

    static std::vector<AudioDeviceItem> enumerate_render_devices();

    bool start(const std::string& device_id = "");
    void stop();

    void set_device(const std::string& device_id);
    void set_initial_jitter_ms(uint32_t ms);
    void set_auto_ducking(bool enabled, float factor);
    void set_focused_peer(const PeerId& peer_id);

    void set_peer_mix(const PeerId& peer_id, float gain, bool muted);
    void push_peer_pcm(const PeerId& peer_id, const float* interleaved_48k_stereo, size_t frames_per_ch);
    void remove_peer(const PeerId& peer_id);

    PeerAudioPlaybackStats get_peer_stats(const PeerId& peer_id) const;

private:
    struct PeerChannel {
        AudioJitterBuffer jitter;
        float gain = 1.0f;
        bool muted = false;
        float vu_l = 0.0f;
        float vu_r = 0.0f;
        explicit PeerChannel(uint32_t j_ms) : jitter(kAudioSampleRate, kAudioChannels, j_ms) {}
    };

    void playback_thread_proc();
    std::shared_ptr<PeerChannel> get_or_create_channel(const PeerId& peer_id);

    std::string device_id_;
    std::atomic<uint32_t> initial_jitter_ms_{10};
    std::atomic<bool> auto_ducking_{false};
    std::atomic<float> ducking_factor_{0.25f};

    mutable std::mutex focus_mutex_;
    PeerId focused_peer_;

    mutable std::mutex channels_mutex_;
    std::map<PeerId, std::shared_ptr<PeerChannel>> channels_;

    std::atomic<bool> running_{false};
    void* stop_event_ = nullptr;
    std::thread worker_;
};

} // namespace desklink
