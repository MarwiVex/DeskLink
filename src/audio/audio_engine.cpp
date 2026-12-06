#include "audio/audio_engine.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <algorithm>
#include <cmath>

namespace desklink {

AudioEngine::~AudioEngine() {
    stop();
}

float AudioEngine::compute_rms_dbfs(const float* interleaved, uint16_t frames_per_ch, uint8_t channels) {
    if (!interleaved || frames_per_ch == 0 || channels == 0) return -120.0f;
    const size_t n = static_cast<size_t>(frames_per_ch) * channels;
    double sum_sq = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double v = static_cast<double>(interleaved[i]);
        sum_sq += v * v;
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(n));
    if (rms <= 1e-6) return -120.0f;
    return static_cast<float>(20.0 * std::log10(rms));
}

bool AudioEngine::start(const AudioSettings& settings,
                        AudioPacketSender sender,
                        FecRecoveredCallback on_fec) {
    stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        settings_ = settings;
        sender_ = std::move(sender);
        on_fec_ = std::move(on_fec);
    }

    const uint32_t pcm_rate = (settings.sample_rate == 96000) ? 96000 : 48000;
    sys_enc_opus_.init(AudioCodecType::Opus, 48000, kAudioChannels, settings.opus_bitrate_kbps);
    sys_enc_pcm16_.init(AudioCodecType::PCM16, pcm_rate, kAudioChannels, 0);
    sys_enc_pcm24_.init(AudioCodecType::PCM24, pcm_rate, kAudioChannels, 0);
    mic_enc_opus_.init(AudioCodecType::Opus, 48000, kAudioChannels, 64);

    last_voice_us_ = qpc_now_us();
    vad_gated_ = false;
    running_.store(true, std::memory_order_release);

    if (settings.enabled) {
        main_playback_.set_initial_jitter_ms(settings.initial_jitter_ms);
        main_playback_.set_auto_ducking(settings.auto_ducking_follow_focus, settings.ducking_factor);
        main_playback_.start(settings.output_device_id, pcm_rate, settings.bit_depth, settings.exclusive_mode);

        if (!settings.mic_output_device_id.empty()) {
            mic_playback_.set_initial_jitter_ms(settings.initial_jitter_ms);
            mic_playback_.start(settings.mic_output_device_id, 48000, 16, false);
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

    bool any_send = false;
    bool any_96k = false;
    for (const auto& [pid, rc] : s.peer_routes) {
        if (rc.send_to_peer) {
            any_send = true;
            if (rc.codec != AudioCodecType::Opus && s.sample_rate == 96000) {
                any_96k = true;
            }
        }
    }
    if (any_send) {
        const uint32_t cap_rate = any_96k ? 96000 : 48000;
        sys_capture_.start(s.capture_source, s.target_process_pid, s.process_loopback_exclude,
                           cap_rate, s.bit_depth, s.exclusive_mode, s.frame_us,
                           [this](const float* pcm, uint16_t f) { on_local_system_pcm(pcm, f); });
    }
    if (s.mic_enabled) {
        mic_capture_.start(AudioCaptureSource::Microphone, 0, false,
                           48000, s.bit_depth, s.exclusive_mode, s.frame_us,
                           [this](const float* pcm, uint16_t f) { on_local_mic_pcm(pcm, f); });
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
                           (settings_.sample_rate != settings.sample_rate) ||
                           (settings_.bit_depth != settings.bit_depth) ||
                           (settings_.exclusive_mode != settings.exclusive_mode) ||
                           (settings_.peer_routes.size() != settings.peer_routes.size());
        if (!need_restart_cap) {
            for (const auto& [pid, rc] : settings.peer_routes) {
                auto it = settings_.peer_routes.find(pid);
                if (it == settings_.peer_routes.end() ||
                    it->second.send_to_peer != rc.send_to_peer ||
                    it->second.codec != rc.codec) {
                    need_restart_cap = true;
                    break;
                }
            }
        }
        need_restart_play = (settings_.output_device_id != settings.output_device_id) ||
                            (settings_.enabled != settings.enabled) ||
                            (settings_.sample_rate != settings.sample_rate) ||
                            (settings_.bit_depth != settings.bit_depth) ||
                            (settings_.exclusive_mode != settings.exclusive_mode);
        need_restart_mic_play = (settings_.mic_output_device_id != settings.mic_output_device_id) ||
                                (settings_.enabled != settings.enabled);
        settings_ = settings;
    }

    const uint32_t pcm_rate = (settings.sample_rate == 96000) ? 96000 : 48000;
    sys_enc_pcm16_.init(AudioCodecType::PCM16, pcm_rate, kAudioChannels, 0);
    sys_enc_pcm24_.init(AudioCodecType::PCM24, pcm_rate, kAudioChannels, 0);
    sys_enc_opus_.set_opus_bitrate(settings.opus_bitrate_kbps);
    sys_capture_.set_frame_us(settings.frame_us);
    mic_capture_.set_frame_us(settings.frame_us);

    main_playback_.set_initial_jitter_ms(settings.initial_jitter_ms);
    main_playback_.set_auto_ducking(settings.auto_ducking_follow_focus, settings.ducking_factor);
    for (const auto& [pid, rc] : settings.peer_routes) {
        main_playback_.set_peer_mix(pid, rc.gain, rc.muted || !rc.receive_from_peer);
    }

    if (need_restart_play) {
        if (settings.enabled) main_playback_.start(settings.output_device_id, pcm_rate, settings.bit_depth, settings.exclusive_mode);
        else main_playback_.stop();
    }
    if (need_restart_mic_play) {
        if (settings.enabled && !settings.mic_output_device_id.empty()) {
            mic_playback_.set_initial_jitter_ms(settings.initial_jitter_ms);
            mic_playback_.start(settings.mic_output_device_id, 48000, 16, false);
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

    const uint64_t now_us = qpc_now_us();

    // VAD / DTX gating (-70 dBFS threshold, 200 ms hold window, subtle comfort noise)
    std::vector<float> work_buf;
    const float* send_pcm = pcm;
    if (s.vad_enabled) {
        const float dbfs = compute_rms_dbfs(pcm, frames_per_ch, kAudioChannels);
        if (dbfs >= s.vad_threshold_dbfs) {
            last_voice_us_ = now_us;
            if (vad_gated_) {
                vad_gated_ = false;
                // 3 ms soft fade-in on resume to eliminate gate click
                const size_t ramp_frames = std::min<size_t>(frames_per_ch, (s.sample_rate * 3) / 1000);
                work_buf.assign(pcm, pcm + static_cast<size_t>(frames_per_ch) * kAudioChannels);
                for (size_t i = 0; i < ramp_frames; ++i) {
                    const float g = static_cast<float>(i) / static_cast<float>(std::max<size_t>(1, ramp_frames));
                    work_buf[i * 2] *= g;
                    work_buf[i * 2 + 1] *= g;
                }
                send_pcm = work_buf.data();
            }
        } else {
            const uint64_t silent_ms = (now_us >= last_voice_us_) ? ((now_us - last_voice_us_) / 1000ULL) : 0ULL;
            if (silent_ms > s.vad_hold_ms) {
                vad_gated_ = true;
                return; // Pause UDP transmission while silent
            }
            if (s.comfort_noise_enabled) {
                // Inject ultra-quiet -85 dBFS dithered comfort noise while holding tail
                work_buf.assign(pcm, pcm + static_cast<size_t>(frames_per_ch) * kAudioChannels);
                constexpr float kNoiseAmp = 0.000056f; // ~-85 dBFS
                for (float& sample : work_buf) {
                    cng_lfsr_ = cng_lfsr_ * 1664525u + 1013904223u;
                    const float n = (static_cast<float>((cng_lfsr_ >> 16) & 0xFFFF) / 32768.0f) - 1.0f;
                    sample += n * kNoiseAmp;
                }
                send_pcm = work_buf.data();
            }
        }
    }

    std::vector<uint8_t> opus_payload;
    std::vector<uint8_t> pcm16_payload;
    std::vector<uint8_t> pcm24_payload;
    bool has_opus = false;
    bool has_pcm16 = false;
    bool has_pcm24 = false;
    const uint32_t seq = sys_seq_.fetch_add(1, std::memory_order_relaxed);

    for (const auto& [pid, rc] : s.peer_routes) {
        if (!rc.send_to_peer) continue;

        AudioFrameMsg msg;
        msg.stream_id = 0;
        msg.codec = rc.codec;
        msg.seq = seq;
        msg.sample_rate = (rc.codec == AudioCodecType::Opus) ? 48000 : ((s.sample_rate == 96000) ? 96000 : 48000);
        msg.channels = kAudioChannels;
        msg.frame_samples = frames_per_ch;
        msg.timestamp_us = now_us;

        if (rc.codec == AudioCodecType::PCM24) {
            if (!has_pcm24) has_pcm24 = sys_enc_pcm24_.encode(send_pcm, frames_per_ch, pcm24_payload);
            if (!has_pcm24) continue;
            msg.payload = pcm24_payload;
        } else if (rc.codec == AudioCodecType::PCM16) {
            if (!has_pcm16) has_pcm16 = sys_enc_pcm16_.encode(send_pcm, frames_per_ch, pcm16_payload);
            if (!has_pcm16) continue;
            msg.payload = pcm16_payload;
        } else {
            if (!has_opus) has_opus = sys_enc_opus_.encode(send_pcm, frames_per_ch, opus_payload);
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
    msg.sample_rate = 48000;
    msg.channels = kAudioChannels;
    msg.frame_samples = frames_per_ch;
    msg.timestamp_us = qpc_now_us();
    msg.payload = std::move(payload);

    if (s.mic_follow_focus) {
        if (!focus.empty()) sender_(focus, msg);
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
    std::vector<std::vector<float>> recovered_frames;
    bool fec_used = false;

    {
        std::lock_guard<std::mutex> dlock(dec_mutex_);
        auto& dec = decoders_[key];
        if (!dec || dec->current_type != frame.codec || dec->current_rate != frame.sample_rate) {
            dec = std::make_unique<DecoderState>();
            dec->current_type = frame.codec;
            dec->current_rate = frame.sample_rate;
            dec->codec.init(frame.codec, frame.sample_rate, frame.channels, 256);
        }

        if (dec->has_seq && frame.seq <= dec->last_seq) {
            return; // Ignore stale duplicate/late UDP frame
        }

        if (dec->has_seq && frame.seq > dec->last_seq + 1) {
            const uint32_t lost_total = frame.seq - dec->last_seq - 1;
            if (lost_total <= 4) {
                // Earlier lost frames -> PLC
                for (uint32_t i = 0; i + 1 < lost_total; ++i) {
                    std::vector<float> plc;
                    if (dec->codec.decode_plc(frame.frame_samples, plc)) {
                        recovered_frames.push_back(std::move(plc));
                    }
                }
                // Immediately preceding lost frame (N-1) -> Real In-Band FEC from current packet N!
                if (frame.codec == AudioCodecType::Opus) {
                    std::vector<float> fec;
                    if (dec->codec.decode_fec(frame.payload.data(), frame.payload.size(), frame.frame_samples, fec)) {
                        recovered_frames.push_back(std::move(fec));
                        fec_used = true;
                    } else {
                        std::vector<float> plc;
                        if (dec->codec.decode_plc(frame.frame_samples, plc)) {
                            recovered_frames.push_back(std::move(plc));
                        }
                    }
                }
            }
        }
        dec->last_seq = frame.seq;
        dec->has_seq = true;

        if (!dec->codec.decode(frame.payload.data(), frame.payload.size(), frame.frame_samples, pcm)) {
            return;
        }
    }

    if (fec_used && on_fec_) {
        on_fec_(from_peer);
    }

    AudioPlayback& target_pb = (frame.stream_id == 1 && route_mic_to_cable) ? mic_playback_ : main_playback_;
    for (const auto& rf : recovered_frames) {
        target_pb.push_peer_pcm(from_peer, rf.data(), rf.size() / kAudioChannels, frame.sample_rate);
    }
    target_pb.push_peer_pcm(from_peer, pcm.data(), pcm.size() / kAudioChannels, frame.sample_rate);
}

PeerAudioPlaybackStats AudioEngine::get_peer_stats(const PeerId& peer_id) const {
    return main_playback_.get_peer_stats(peer_id);
}

} // namespace desklink
