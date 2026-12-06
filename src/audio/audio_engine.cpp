#include "audio/audio_engine.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <algorithm>

namespace desklink {

AudioEngine::~AudioEngine() {
    stop();
}

bool AudioEngine::start(const AudioSettings& settings, AudioPacketSender sender) {
    stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        settings_ = settings;
        sender_ = std::move(sender);
    }

    sys_enc_opus_.init(AudioCodecType::Opus, kAudioSampleRate, kAudioChannels, settings.opus_bitrate_kbps);
    sys_enc_pcm_.init(AudioCodecType::PCM16, kAudioSampleRate, kAudioChannels, 0);
    mic_enc_opus_.init(AudioCodecType::Opus, kAudioSampleRate, kAudioChannels, 64);

    running_.store(true, std::memory_order_release);

    if (settings.enabled) {
        main_playback_.set_initial_jitter_ms(settings.initial_jitter_ms);
        main_playback_.set_auto_ducking(settings.auto_ducking_follow_focus, settings.ducking_factor);
        main_playback_.start(settings.output_device_id);

        if (!settings.mic_output_device_id.empty()) {
            mic_playback_.set_initial_jitter_ms(settings.initial_jitter_ms);
            mic_playback_.start(settings.mic_output_device_id);
        }

        for (const auto& [pid, rc] : settings.peer_routes) {
            main_playback_.set_peer_mix(pid, rc.gain, rc.muted || !rc.receive_from_peer);
        }

        restart_captures();
    }
    return true;
}

void AudioEngine::stop() {
    running_.store(false, std::memory_order_release);
    sys_capture_.stop();
    mic_capture_.stop();
    main_playback_.stop();
    mic_playback_.stop();
    std::lock_guard<std::mutex> lock(dec_mutex_);
    decoders_.clear();
}

void AudioEngine::restart_captures() {
    AudioSettings s;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = settings_;
    }

    sys_capture_.stop();
    mic_capture_.stop();
    if (!s.enabled || !running_.load(std::memory_order_acquire)) return;

    // Determine if at least one peer wants system audio
    bool any_send = false;
    for (const auto& [pid, rc] : s.peer_routes) {
        if (rc.send_to_peer) {
            any_send = true;
            break;
        }
    }
    if (any_send) {
        sys_capture_.start(s.capture_source, s.target_process_pid, s.process_loopback_exclude,
                           s.frame_us, [this](const float* pcm, uint16_t f) { on_local_system_pcm(pcm, f); });
    }
    if (s.mic_enabled) {
        mic_capture_.start(AudioCaptureSource::Microphone, 0, false,
                           s.frame_us, [this](const float* pcm, uint16_t f) { on_local_mic_pcm(pcm, f); });
    }
}

void AudioEngine::apply_settings(const AudioSettings& settings) {
    bool need_restart_cap = false;
    bool need_restart_play = false;
    bool need_restart_mic_play = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        need_restart_cap = (settings_.enabled != settings.enabled) ||
                           (settings_.capture_source != settings.capture_source) ||
                           (settings_.target_process_pid != settings.target_process_pid) ||
                           (settings_.process_loopback_exclude != settings.process_loopback_exclude) ||
                           (settings_.mic_enabled != settings.mic_enabled) ||
                           (settings_.peer_routes.size() != settings.peer_routes.size());
        if (!need_restart_cap) {
            for (const auto& [pid, rc] : settings.peer_routes) {
                auto it = settings_.peer_routes.find(pid);
                if (it == settings_.peer_routes.end() || it->second.send_to_peer != rc.send_to_peer) {
                    need_restart_cap = true;
                    break;
                }
            }
        }
        need_restart_play = (settings_.output_device_id != settings.output_device_id) ||
                            (settings_.enabled != settings.enabled);
        need_restart_mic_play = (settings_.mic_output_device_id != settings.mic_output_device_id) ||
                                (settings_.enabled != settings.enabled);
        settings_ = settings;
    }

    sys_enc_opus_.set_opus_bitrate(settings.opus_bitrate_kbps);
    sys_capture_.set_frame_us(settings.frame_us);
    mic_capture_.set_frame_us(settings.frame_us);

    main_playback_.set_initial_jitter_ms(settings.initial_jitter_ms);
    main_playback_.set_auto_ducking(settings.auto_ducking_follow_focus, settings.ducking_factor);
    for (const auto& [pid, rc] : settings.peer_routes) {
        main_playback_.set_peer_mix(pid, rc.gain, rc.muted || !rc.receive_from_peer);
    }

    if (need_restart_play) {
        if (settings.enabled) main_playback_.start(settings.output_device_id);
        else main_playback_.stop();
    }
    if (need_restart_mic_play) {
        if (settings.enabled && !settings.mic_output_device_id.empty()) {
            mic_playback_.set_initial_jitter_ms(settings.initial_jitter_ms);
            mic_playback_.start(settings.mic_output_device_id);
        } else {
            mic_playback_.stop();
        }
    }
    if (need_restart_cap) {
        restart_captures();
    }
}

void AudioEngine::set_focused_peer(const PeerId& peer_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        focused_peer_ = peer_id;
    }
    main_playback_.set_focused_peer(peer_id);
}

void AudioEngine::set_mic_ptt_pressed(bool pressed) {
    mic_ptt_pressed_.store(pressed, std::memory_order_release);
}

void AudioEngine::on_local_system_pcm(const float* pcm, uint16_t frames_per_ch) {
    if (!running_.load(std::memory_order_acquire) || !sender_) return;

    AudioSettings s;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = settings_;
    }

    std::vector<uint8_t> opus_payload;
    std::vector<uint8_t> pcm_payload;
    bool has_opus = false;
    bool has_pcm = false;
    const uint32_t seq = sys_seq_.fetch_add(1, std::memory_order_relaxed);
    const uint64_t ts = qpc_now_us();

    for (const auto& [pid, rc] : s.peer_routes) {
        if (!rc.send_to_peer) continue;

        AudioFrameMsg msg;
        msg.stream_id = 0;
        msg.codec = rc.codec;
        msg.seq = seq;
        msg.sample_rate = kAudioSampleRate;
        msg.channels = kAudioChannels;
        msg.frame_samples = frames_per_ch;
        msg.timestamp_us = ts;

        if (rc.codec == AudioCodecType::PCM16) {
            if (!has_pcm) {
                has_pcm = sys_enc_pcm_.encode(pcm, frames_per_ch, pcm_payload);
            }
            if (!has_pcm) continue;
            msg.payload = pcm_payload;
        } else {
            if (!has_opus) {
                has_opus = sys_enc_opus_.encode(pcm, frames_per_ch, opus_payload);
            }
            if (!has_opus) continue;
            msg.payload = opus_payload;
        }
        sender_(pid, msg);
    }
}

void AudioEngine::on_local_mic_pcm(const float* pcm, uint16_t frames_per_ch) {
    if (!running_.load(std::memory_order_acquire) || !sender_) return;

    AudioSettings s;
    PeerId focus;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = settings_;
        focus = focused_peer_;
    }
    if (!s.mic_enabled) return;
    if (s.mic_ptt_only && !mic_ptt_pressed_.load(std::memory_order_acquire)) return;

    std::vector<uint8_t> payload;
    if (!mic_enc_opus_.encode(pcm, frames_per_ch, payload)) return;

    AudioFrameMsg msg;
    msg.stream_id = 1;
    msg.codec = AudioCodecType::Opus;
    msg.seq = mic_seq_.fetch_add(1, std::memory_order_relaxed);
    msg.sample_rate = kAudioSampleRate;
    msg.channels = kAudioChannels;
    msg.frame_samples = frames_per_ch;
    msg.timestamp_us = qpc_now_us();
    msg.payload = std::move(payload);

    if (s.mic_follow_focus) {
        if (!focus.empty()) {
            sender_(focus, msg);
        }
    } else {
        for (const auto& [pid, rc] : s.peer_routes) {
            if (rc.send_to_peer) sender_(pid, msg);
        }
    }
}

void AudioEngine::on_remote_audio_frame(const PeerId& from_peer, const AudioFrameMsg& frame) {
    if (!running_.load(std::memory_order_acquire)) return;

    bool allow_rx = true;
    bool route_mic_to_cable = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!settings_.enabled) return;
        auto it = settings_.peer_routes.find(from_peer);
        if (it != settings_.peer_routes.end()) {
            allow_rx = it->second.receive_from_peer && !it->second.muted;
        } else {
            allow_rx = settings_.hub_mode;
        }
        route_mic_to_cable = !settings_.mic_output_device_id.empty();
    }
    if (frame.stream_id == 0 && !allow_rx) return;

    const std::string key = from_peer + ":" + std::to_string(frame.stream_id);
    std::vector<float> pcm;
    std::vector<std::vector<float>> plc_frames;

    {
        std::lock_guard<std::mutex> dlock(dec_mutex_);
        auto& dec = decoders_[key];
        if (!dec || dec->current_type != frame.codec) {
            dec = std::make_unique<DecoderState>();
            dec->current_type = frame.codec;
            dec->codec.init(frame.codec, frame.sample_rate, frame.channels, 128);
        }

        // Drop stale out-of-order audio frames if we already moved past them
        if (dec->has_seq && frame.seq <= dec->last_seq) {
            return;
        }
        // Packet Loss Concealment on small gaps (1..3 lost UDP frames)
        if (dec->has_seq && frame.seq > dec->last_seq + 1) {
            const uint32_t lost = std::min<uint32_t>(3, frame.seq - dec->last_seq - 1);
            for (uint32_t i = 0; i < lost; ++i) {
                std::vector<float> plc;
                if (dec->codec.decode_plc(frame.frame_samples, plc)) {
                    plc_frames.push_back(std::move(plc));
                }
            }
        }
        dec->last_seq = frame.seq;
        dec->has_seq = true;

        if (!dec->codec.decode(frame.payload.data(), frame.payload.size(), frame.frame_samples, pcm)) {
            return;
        }
    }

    AudioPlayback& target_pb = (frame.stream_id == 1 && route_mic_to_cable) ? mic_playback_ : main_playback_;
    for (const auto& plc : plc_frames) {
        target_pb.push_peer_pcm(from_peer, plc.data(), plc.size() / kAudioChannels);
    }
    target_pb.push_peer_pcm(from_peer, pcm.data(), pcm.size() / kAudioChannels);
}

PeerAudioPlaybackStats AudioEngine::get_peer_stats(const PeerId& peer_id) const {
    return main_playback_.get_peer_stats(peer_id);
}

} // namespace desklink
