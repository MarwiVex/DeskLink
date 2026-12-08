#pragma once

#include "audio/audio_capture.h"
#include "audio/audio_codec.h"
#include "audio/audio_playback.h"
#include "common/config.h"
#include "protocol/messages.h"

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace desklink {

using AudioPacketSender = std::function<void(const PeerId& target_peer, const AudioFrameMsg& frame)>;
using FecRecoveredCallback = std::function<void(const PeerId& from_peer)>;

/**
 * Full N x M LAN Audio Matrix coordinator:
 * - Opus In-Band FEC real recovery (decode_fec=1 on packet N+1) + PLC
 * - WASAPI Exclusive / 24-bit / 96 kHz optional support with 96->48 kHz anti-aliased decimation for Opus
 * - Configurable VAD / DTX (-70 dBFS, 200 ms hold) with subtle -85 dBFS comfort noise & wire DTX/EOS tail
 * - Packet reorder window, MTU-safe PCM sub-framing, and automatic peer reconnect self-healing
 */
class AudioEngine {
public:
    AudioEngine() = default;
    ~AudioEngine();

    bool start(const AudioSettings& settings,
               AudioPacketSender sender,
               FecRecoveredCallback on_fec = nullptr);
    void stop();

    void apply_settings(const AudioSettings& settings);
    void set_local_peer_id(const PeerId& peer_id);
    void set_focused_peer(const PeerId& peer_id);
    void set_mic_ptt_pressed(bool pressed);
    void update_peer_packet_loss(const PeerId& peer_id, float loss_pct);
    void on_peer_disconnected(const PeerId& peer_id);

    void on_remote_audio_frame(const PeerId& from_peer, const AudioFrameMsg& frame);

    PeerAudioPlaybackStats get_peer_stats(const PeerId& peer_id) const;
    uint32_t actual_cap_rate() const { return actual_cap_rate_.load(std::memory_order_acquire); }
    uint32_t actual_mic_rate() const { return actual_mic_rate_.load(std::memory_order_acquire); }
    static float compute_rms_dbfs(const float* interleaved, uint16_t frames_per_ch, uint8_t channels);

private:
    struct PendingAudioFrame {
        AudioFrameMsg frame;
        uint64_t rx_us = 0;
    };

    struct DecoderState {
        AudioCodec codec;
        AudioCodecType current_type = AudioCodecType::Opus;
        uint32_t current_rate = 48000;
        uint32_t last_seq = 0;
        bool has_seq = false;
        bool need_fade_in = false;
        std::vector<float> last_pcm;
        std::map<uint32_t, PendingAudioFrame> reorder_buf;
    };

    struct DecodedOutputChunk {
        std::vector<float> pcm;
        bool dtx_end = false;
    };

    void decode_ordered_frame_unlocked(DecoderState& dec,
                                       const AudioFrameMsg& frame,
                                       std::vector<DecodedOutputChunk>& out_chunks,
                                       bool& out_fec_used);
    void on_local_system_pcm(const float* pcm, uint16_t frames_per_ch);
    void on_local_mic_pcm(const float* pcm, uint16_t frames_per_ch);
    void restart_captures();
    int compute_effective_loss_perc_locked() const;

    mutable std::mutex mutex_;
    AudioSettings settings_;
    AudioPacketSender sender_;
    FecRecoveredCallback on_fec_;
    PeerId local_peer_id_;
    PeerId focused_peer_;
    std::map<PeerId, float> peer_loss_pct_;
    std::atomic<bool> mic_ptt_pressed_{false};
    std::atomic<bool> running_{false};
    std::atomic<uint32_t> actual_cap_rate_{48000};
    std::atomic<uint32_t> actual_mic_rate_{48000};

    AudioCapture sys_capture_;
    AudioCapture mic_capture_;
    AudioPlayback main_playback_;
    AudioPlayback mic_playback_;

    std::mutex sys_enc_mutex_;
    std::mutex mic_enc_mutex_;
    AudioCodec sys_enc_opus_;
    AudioCodec sys_enc_pcm16_;
    AudioCodec sys_enc_pcm24_;
    AudioCodec mic_enc_opus_;
    StereoDecimator2x sys_decimator_;
    std::map<PeerId, uint32_t> peer_sys_seq_;
    std::map<PeerId, uint32_t> peer_mic_seq_;

    // Pre-allocated scratch buffers for zero steady-state allocations on audio threads
    std::vector<float> sys_work_buf_;
    std::vector<float> sys_opus_48k_buf_;
    std::vector<uint8_t> sys_opus_payload_;
    std::vector<uint8_t> sys_pcm16_payload_;
    std::vector<uint8_t> sys_pcm24_payload_;
    std::vector<uint8_t> mic_payload_;

    // VAD / DTX state
    uint64_t last_voice_us_ = 0;
    bool vad_gated_ = false;
    uint32_t cng_lfsr_ = 0xACE1u;

    std::mutex dec_mutex_;
    std::map<std::string, std::unique_ptr<DecoderState>> decoders_;
};

} // namespace desklink
