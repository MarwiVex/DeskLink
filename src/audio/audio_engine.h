#pragma once

#include "audio/audio_capture.h"
#include "audio/audio_codec.h"
#include "audio/audio_playback.h"
#include "common/config.h"
#include "protocol/messages.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

namespace desklink {

using AudioPacketSender = std::function<void(const PeerId& target_peer, const AudioFrameMsg& frame)>;

/**
 * Full N x M LAN Audio Matrix coordinator.
 * Supports Hub mode (clients -> main), bidirectional matrix, per-app Process Loopback,
 * dual PCM16 / Opus codecs, per-peer mixer, Auto-Ducking, and Microphone routing.
 */
class AudioEngine {
public:
    AudioEngine() = default;
    ~AudioEngine();

    bool start(const AudioSettings& settings, AudioPacketSender sender);
    void stop();

    void apply_settings(const AudioSettings& settings);
    void set_focused_peer(const PeerId& peer_id);
    void set_mic_ptt_pressed(bool pressed);

    // Called by PeerManager when an AudioFrame arrives over UDP
    void on_remote_audio_frame(const PeerId& from_peer, const AudioFrameMsg& frame);

    PeerAudioPlaybackStats get_peer_stats(const PeerId& peer_id) const;

private:
    struct DecoderState {
        AudioCodec codec;
        AudioCodecType current_type = AudioCodecType::Opus;
        uint32_t last_seq = 0;
        bool has_seq = false;
    };

    void on_local_system_pcm(const float* pcm, uint16_t frames_per_ch);
    void on_local_mic_pcm(const float* pcm, uint16_t frames_per_ch);
    void restart_captures();

    mutable std::mutex mutex_;
    AudioSettings settings_;
    AudioPacketSender sender_;
    PeerId focused_peer_;
    std::atomic<bool> mic_ptt_pressed_{false};
    std::atomic<bool> running_{false};

    AudioCapture sys_capture_;
    AudioCapture mic_capture_;
    AudioPlayback main_playback_;
    AudioPlayback mic_playback_;

    // Shared encoders for system stream & mic stream
    AudioCodec sys_enc_opus_;
    AudioCodec sys_enc_pcm_;
    AudioCodec mic_enc_opus_;
    std::atomic<uint32_t> sys_seq_{1};
    std::atomic<uint32_t> mic_seq_{1};

    // Per-(peer, stream_id) decoders
    std::mutex dec_mutex_;
    std::map<std::string, std::unique_ptr<DecoderState>> decoders_;
};

} // namespace desklink
