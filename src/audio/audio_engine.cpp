#include "audio/audio_engine.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace desklink {

namespace {
std::vector<float> make_fade_out_frame(const std::vector<float>& prev_pcm,
                                       uint16_t frame_samples,
                                       uint8_t channels,
                                       uint32_t sample_rate) {
    const size_t ch = std::max<size_t>(1, channels);
    std::vector<float> out(static_cast<size_t>(frame_samples) * ch, 0.0f);
    if (prev_pcm.size() < ch || frame_samples == 0) {
        return out;
    }
    const size_t fade_len = std::min<size_t>(
        frame_samples,
        std::max<size_t>(1, (static_cast<size_t>(std::max<uint32_t>(8000, sample_rate)) * 2) / 1000));
    const size_t tail_base = prev_pcm.size() - ch;
    for (size_t i = 0; i < fade_len; ++i) {
        const float g = 1.0f - static_cast<float>(i + 1) / static_cast<float>(fade_len);
        for (size_t c = 0; c < ch; ++c) {
            out[i * ch + c] = prev_pcm[tail_base + c] * g;
        }
    }
    return out;
}
void apply_fade_in_inplace(std::vector<float>& pcm, uint8_t channels, uint32_t sample_rate) {
    const size_t ch = std::max<size_t>(1, channels);
    const size_t total_frames = pcm.size() / ch;
    if (total_frames == 0) return;
    const size_t ramp = std::min<size_t>(
        total_frames,
        std::max<size_t>(1, (static_cast<size_t>(std::max<uint32_t>(8000, sample_rate)) * 2) / 1000));
    for (size_t i = 0; i < ramp; ++i) {
        const float g = static_cast<float>(i + 1) / static_cast<float>(ramp + 1);
        for (size_t c = 0; c < ch; ++c) {
            pcm[i * ch + c] *= g;
        }
    }
}
} // namespace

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
        peer_loss_pct_.clear();
    }

    const uint32_t pcm_rate = (settings.sample_rate == 96000) ? 96000 : 48000;
    {
        std::lock_guard<std::mutex> sl(sys_enc_mutex_);
        sys_enc_opus_.init(AudioCodecType::Opus, 48000, kAudioChannels, settings.opus_bitrate_kbps, settings.frame_us, false);
        sys_enc_pcm16_.init(AudioCodecType::PCM16, pcm_rate, kAudioChannels, 0, settings.frame_us, false);
        sys_enc_pcm24_.init(AudioCodecType::PCM24, pcm_rate, kAudioChannels, 0, settings.frame_us, false);
        sys_decimator_.reset();
        peer_sys_seq_.clear();
        sys_work_buf_.reserve(4096);
        sys_opus_48k_buf_.reserve(4096);
        sys_opus_payload_.reserve(4096);
        sys_pcm16_payload_.reserve(2048);
        sys_pcm24_payload_.reserve(2048);
    }
    {
        std::lock_guard<std::mutex> ml(mic_enc_mutex_);
        mic_enc_opus_.init(AudioCodecType::Opus, 48000, kAudioChannels, 64, settings.frame_us, true);
        peer_mic_seq_.clear();
        mic_payload_.reserve(4096);
    }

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
        {
            std::lock_guard<std::mutex> sl(sys_enc_mutex_);
            sys_decimator_.reset();
        }
        sys_capture_.start(s.capture_source, s.target_process_pid, s.process_loopback_exclude,
                           cap_rate, s.bit_depth, s.exclusive_mode, s.frame_us,
                           [this](const float* pcm, uint16_t f) { on_local_system_pcm(pcm, f); });
        actual_cap_rate_.store(sys_capture_.actual_sample_rate(), std::memory_order_release);
    } else {
        actual_cap_rate_.store(48000, std::memory_order_release);
    }
    if (s.mic_enabled) {
        mic_capture_.start(AudioCaptureSource::Microphone, 0, false,
                           48000, s.bit_depth, s.exclusive_mode, s.frame_us,
                           [this](const float* pcm, uint16_t f) { on_local_mic_pcm(pcm, f); });
        actual_mic_rate_.store(mic_capture_.actual_sample_rate(), std::memory_order_release);
    } else {
        actual_mic_rate_.store(48000, std::memory_order_release);
    }
}

int AudioEngine::compute_effective_loss_perc_locked() const {
    float max_loss = 5.0f;
    bool found_active = false;
    for (const auto& [pid, rc] : settings_.peer_routes) {
        if (!rc.send_to_peer) continue;
        auto it = peer_loss_pct_.find(pid);
        if (it != peer_loss_pct_.end()) {
            max_loss = found_active ? std::max(max_loss, it->second) : it->second;
            found_active = true;
        }
    }
    if (!found_active) {
        for (const auto& [pid, loss] : peer_loss_pct_) {
            (void)pid;
            max_loss = found_active ? std::max(max_loss, loss) : loss;
            found_active = true;
        }
    }
    return std::clamp(static_cast<int>(std::lround(max_loss)), 0, 100);
}

void AudioEngine::update_peer_packet_loss(const PeerId& peer_id, float loss_pct) {
    int eff_pct = 5;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        peer_loss_pct_[peer_id] = std::clamp(loss_pct, 0.0f, 100.0f);
        eff_pct = compute_effective_loss_perc_locked();
    }
    {
        std::lock_guard<std::mutex> sl(sys_enc_mutex_);
        sys_enc_opus_.set_packet_loss_perc(eff_pct);
    }
    {
        std::lock_guard<std::mutex> ml(mic_enc_mutex_);
        mic_enc_opus_.set_packet_loss_perc(eff_pct);
    }
}

void AudioEngine::apply_settings(const AudioSettings& settings) {
    bool need_restart_cap = false;
    bool need_restart_play = false;
    bool need_restart_mic_play = false;
    bool frame_us_changed = false;
    int eff_loss_pct = 5;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        frame_us_changed = (settings_.frame_us != settings.frame_us);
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
        eff_loss_pct = compute_effective_loss_perc_locked();
    }

    const uint32_t pcm_rate = (settings.sample_rate == 96000) ? 96000 : 48000;
    {
        std::lock_guard<std::mutex> sl(sys_enc_mutex_);
        sys_enc_pcm16_.init(AudioCodecType::PCM16, pcm_rate, kAudioChannels, 0, settings.frame_us);
        sys_enc_pcm24_.init(AudioCodecType::PCM24, pcm_rate, kAudioChannels, 0, settings.frame_us);
        if (frame_us_changed) {
            sys_enc_opus_.init(AudioCodecType::Opus, 48000, kAudioChannels, settings.opus_bitrate_kbps, settings.frame_us);
            sys_enc_opus_.set_packet_loss_perc(eff_loss_pct);
        } else {
            sys_enc_opus_.set_opus_bitrate(settings.opus_bitrate_kbps);
        }
    }
    if (frame_us_changed) {
        std::lock_guard<std::mutex> ml(mic_enc_mutex_);
        mic_enc_opus_.init(AudioCodecType::Opus, 48000, kAudioChannels, 64, settings.frame_us, true);
        mic_enc_opus_.set_packet_loss_perc(eff_loss_pct);
    }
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

void AudioEngine::set_local_peer_id(const PeerId& peer_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    local_peer_id_ = peer_id;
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

void AudioEngine::on_peer_disconnected(const PeerId& peer_id) {
    if (peer_id.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        peer_loss_pct_.erase(peer_id);
    }
    {
        std::lock_guard<std::mutex> sl(sys_enc_mutex_);
        peer_sys_seq_.erase(peer_id);
    }
    {
        std::lock_guard<std::mutex> ml(mic_enc_mutex_);
        peer_mic_seq_.erase(peer_id);
    }
    {
        std::lock_guard<std::mutex> dlock(dec_mutex_);
        const std::string prefix = peer_id + ":";
        for (auto it = decoders_.begin(); it != decoders_.end();) {
            if (it->first.compare(0, prefix.size(), prefix) == 0) {
                it = decoders_.erase(it);
            } else {
                ++it;
            }
        }
    }
    main_playback_.remove_peer(peer_id);
    mic_playback_.remove_peer(peer_id);
}

void AudioEngine::on_local_system_pcm(const float* pcm, uint16_t frames_per_ch) {
    if (!running_.load(std::memory_order_acquire) || !sender_ || !pcm || frames_per_ch == 0) return;

    AudioSettings s;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = settings_;
    }

    const uint32_t cap_rate = actual_cap_rate_.load(std::memory_order_acquire);
    const uint64_t now_us = qpc_now_us();

    std::lock_guard<std::mutex> sl(sys_enc_mutex_);

    const float* send_pcm = pcm;
    bool dtx_end = false;
    if (s.vad_enabled) {
        const float dbfs = compute_rms_dbfs(pcm, frames_per_ch, kAudioChannels);
        if (dbfs >= s.vad_threshold_dbfs) {
            last_voice_us_ = now_us;
            if (vad_gated_) {
                vad_gated_ = false;
                const size_t ramp_frames = std::min<size_t>(
                    frames_per_ch,
                    std::max<size_t>(1, (static_cast<size_t>(cap_rate) * 3) / 1000));
                sys_work_buf_.assign(pcm, pcm + static_cast<size_t>(frames_per_ch) * kAudioChannels);
                for (size_t i = 0; i < ramp_frames; ++i) {
                    const float g = static_cast<float>(i + 1) / static_cast<float>(ramp_frames + 1);
                    sys_work_buf_[i * 2] *= g;
                    sys_work_buf_[i * 2 + 1] *= g;
                }
                send_pcm = sys_work_buf_.data();
            }
        } else {
            const uint64_t silent_ms = (now_us >= last_voice_us_) ? ((now_us - last_voice_us_) / 1000ULL) : 0ULL;
            if (silent_ms > s.vad_hold_ms) {
                if (vad_gated_) {
                    return; // Already paused
                }
                // Fade out smoothly on the final DTX tail frame before pausing UDP stream
                vad_gated_ = true;
                dtx_end = true;
                const size_t ramp_frames = std::min<size_t>(
                    frames_per_ch,
                    std::max<size_t>(1, (static_cast<size_t>(cap_rate) * 3) / 1000));
                sys_work_buf_.assign(pcm, pcm + static_cast<size_t>(frames_per_ch) * kAudioChannels);
                for (size_t i = 0; i < ramp_frames; ++i) {
                    const float g = 1.0f - static_cast<float>(i + 1) / static_cast<float>(ramp_frames + 1);
                    sys_work_buf_[i * 2] *= g;
                    sys_work_buf_[i * 2 + 1] *= g;
                }
                for (size_t i = ramp_frames; i < frames_per_ch; ++i) {
                    sys_work_buf_[i * 2] = 0.0f;
                    sys_work_buf_[i * 2 + 1] = 0.0f;
                }
                send_pcm = sys_work_buf_.data();
            } else if (s.comfort_noise_enabled) {
                sys_work_buf_.assign(pcm, pcm + static_cast<size_t>(frames_per_ch) * kAudioChannels);
                constexpr float kNoiseAmp = 0.000056f; // ~-85 dBFS
                for (float& sample : sys_work_buf_) {
                    cng_lfsr_ = cng_lfsr_ * 1664525u + 1013904223u;
                    const float n = (static_cast<float>((cng_lfsr_ >> 16) & 0xFFFF) / 32768.0f) - 1.0f;
                    sample += n * kNoiseAmp;
                }
                send_pcm = sys_work_buf_.data();
            }
        }
    }

    bool has_opus = false;
    uint16_t opus_frames_per_ch = frames_per_ch;
    constexpr uint16_t kMaxPcmChunkFrames = 192; // <= 1152 B @ PCM24 / 768 B @ PCM16 -> zero IP fragmentation

    for (const auto& [pid, rc] : s.peer_routes) {
        if (!rc.send_to_peer) continue;

        if (rc.codec == AudioCodecType::PCM16 || rc.codec == AudioCodecType::PCM24) {
            AudioCodec& enc = (rc.codec == AudioCodecType::PCM24) ? sys_enc_pcm24_ : sys_enc_pcm16_;
            std::vector<uint8_t>& buf = (rc.codec == AudioCodecType::PCM24) ? sys_pcm24_payload_ : sys_pcm16_payload_;
            uint16_t off = 0;
            while (off < frames_per_ch) {
                const uint16_t chunk_f = std::min<uint16_t>(kMaxPcmChunkFrames, frames_per_ch - off);
                const bool is_last = (off + chunk_f >= frames_per_ch);
                if (!enc.encode(send_pcm + static_cast<size_t>(off) * kAudioChannels, chunk_f, buf)) {
                    break;
                }
                AudioFrameMsg msg;
                msg.stream_id = (is_last && dtx_end) ? kAudioStreamFlagDtxEnd : 0;
                msg.codec = rc.codec;
                uint32_t& pseq = peer_sys_seq_[pid];
                if (pseq == 0) pseq = 1;
                msg.seq = pseq++;
                msg.sample_rate = cap_rate;
                msg.channels = kAudioChannels;
                msg.frame_samples = chunk_f;
                msg.timestamp_us = now_us + (static_cast<uint64_t>(off) * 1'000'000ULL) / std::max<uint32_t>(1, cap_rate);
                msg.payload = buf;
                sender_(pid, msg);
                off = static_cast<uint16_t>(off + chunk_f);
            }
            continue;
        }

        if (!has_opus) {
            if (cap_rate == 96000) {
                sys_decimator_.process(send_pcm, frames_per_ch, sys_opus_48k_buf_);
                opus_frames_per_ch = static_cast<uint16_t>(sys_opus_48k_buf_.size() / kAudioChannels);
                if (opus_frames_per_ch > 0) {
                    has_opus = sys_enc_opus_.encode(sys_opus_48k_buf_.data(), opus_frames_per_ch, sys_opus_payload_);
                }
            } else {
                opus_frames_per_ch = frames_per_ch;
                has_opus = sys_enc_opus_.encode(send_pcm, frames_per_ch, sys_opus_payload_);
            }
        }
        if (!has_opus) continue;

        AudioFrameMsg msg;
        msg.stream_id = dtx_end ? kAudioStreamFlagDtxEnd : 0;
        msg.codec = AudioCodecType::Opus;
        uint32_t& pseq = peer_sys_seq_[pid];
        if (pseq == 0) pseq = 1;
        msg.seq = pseq++;
        msg.sample_rate = 48000;
        msg.channels = kAudioChannels;
        msg.frame_samples = opus_frames_per_ch;
        msg.timestamp_us = now_us;
        msg.payload = sys_opus_payload_;
        sender_(pid, msg);
    }
}

void AudioEngine::on_local_mic_pcm(const float* pcm, uint16_t frames_per_ch) {
    if (!running_.load(std::memory_order_acquire) || !sender_ || !pcm || frames_per_ch == 0) return;

    AudioSettings s;
    PeerId focus;
    PeerId local_id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = settings_;
        focus = focused_peer_;
        local_id = local_peer_id_;
    }
    if (!s.mic_enabled) return;
    if (s.mic_ptt_only && !mic_ptt_pressed_.load(std::memory_order_acquire)) return;
    if (s.mic_follow_focus && (focus.empty() || focus == local_id)) return;

    std::lock_guard<std::mutex> ml(mic_enc_mutex_);
    if (!mic_enc_opus_.encode(pcm, frames_per_ch, mic_payload_)) return;

    const uint64_t now_us = qpc_now_us();
    auto send_to = [&](const PeerId& target) {
        AudioFrameMsg msg;
        msg.stream_id = 1;
        msg.codec = AudioCodecType::Opus;
        uint32_t& pseq = peer_mic_seq_[target];
        if (pseq == 0) pseq = 1;
        msg.seq = pseq++;
        msg.sample_rate = 48000;
        msg.channels = kAudioChannels;
        msg.frame_samples = frames_per_ch;
        msg.timestamp_us = now_us;
        msg.payload = mic_payload_;
        sender_(target, msg);
    };

    if (s.mic_follow_focus) {
        send_to(focus);
    } else {
        for (const auto& [pid, rc] : s.peer_routes) {
            if (rc.send_to_peer) send_to(pid);
        }
    }
}

void AudioEngine::decode_ordered_frame_unlocked(DecoderState& dec,
                                                const AudioFrameMsg& frame,
                                                std::vector<DecodedOutputChunk>& out_chunks,
                                                bool& out_fec_used) {
    const uint32_t lost_total = dec.has_seq
        ? static_cast<uint32_t>(static_cast<int32_t>(frame.seq - dec.last_seq) - 1)
        : 0u;
    const bool dtx_end = (frame.stream_id & kAudioStreamFlagDtxEnd) != 0;

    if (frame.codec == AudioCodecType::Opus) {
        if (lost_total > 0) {
            if (lost_total <= 4) {
                for (uint32_t i = 0; i + 1 < lost_total; ++i) {
                    DecodedOutputChunk chunk;
                    if (dec.codec.decode_plc(frame.frame_samples, chunk.pcm)) {
                        out_chunks.push_back(std::move(chunk));
                    }
                }
                DecodedOutputChunk fec_chunk;
                if (dec.codec.decode_fec(frame.payload.data(), frame.payload.size(), frame.frame_samples, fec_chunk.pcm)) {
                    out_chunks.push_back(std::move(fec_chunk));
                    out_fec_used = true;
                } else {
                    DecodedOutputChunk plc_chunk;
                    if (dec.codec.decode_plc(frame.frame_samples, plc_chunk.pcm)) {
                        out_chunks.push_back(std::move(plc_chunk));
                    }
                }
            } else {
                DecodedOutputChunk plc_chunk;
                if (dec.codec.decode_plc(frame.frame_samples, plc_chunk.pcm)) {
                    out_chunks.push_back(std::move(plc_chunk));
                }
            }
        }

        DecodedOutputChunk cur;
        cur.dtx_end = dtx_end;
        if (!dec.codec.decode(frame.payload.data(), frame.payload.size(), frame.frame_samples, cur.pcm)) {
            return;
        }
        dec.last_seq = frame.seq;
        dec.has_seq = true;
        dec.last_pcm = cur.pcm;
        dec.need_fade_in = false;
        out_chunks.push_back(std::move(cur));
    } else {
        DecodedOutputChunk cur;
        cur.dtx_end = dtx_end;
        if (!dec.codec.decode(frame.payload.data(), frame.payload.size(), frame.frame_samples, cur.pcm)) {
            return;
        }
        if (lost_total > 0) {
            if (lost_total <= 4) {
                for (uint32_t i = 0; i < lost_total; ++i) {
                    DecodedOutputChunk gap;
                    if (i == 0) {
                        gap.pcm = make_fade_out_frame(dec.last_pcm, frame.frame_samples, frame.channels, frame.sample_rate);
                    } else {
                        gap.pcm.assign(static_cast<size_t>(frame.frame_samples) * frame.channels, 0.0f);
                    }
                    out_chunks.push_back(std::move(gap));
                }
            } else if (!dec.last_pcm.empty()) {
                DecodedOutputChunk gap;
                gap.pcm = make_fade_out_frame(dec.last_pcm, frame.frame_samples, frame.channels, frame.sample_rate);
                out_chunks.push_back(std::move(gap));
            }
            dec.need_fade_in = true;
        }
        if (dec.need_fade_in) {
            apply_fade_in_inplace(cur.pcm, frame.channels, frame.sample_rate);
            dec.need_fade_in = false;
        }
        dec.last_seq = frame.seq;
        dec.has_seq = true;
        dec.last_pcm = cur.pcm;
        out_chunks.push_back(std::move(cur));
    }
}

void AudioEngine::on_remote_audio_frame(const PeerId& from_peer, const AudioFrameMsg& frame) {
    if (!running_.load(std::memory_order_acquire)) return;
    if (frame.channels != kAudioChannels || frame.frame_samples == 0) return;

    const uint8_t stream_id = frame.stream_id & kAudioStreamIdMask;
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
    if (!allow_rx) return;

    const std::string key = from_peer + ":" + std::to_string(stream_id);
    std::vector<DecodedOutputChunk> out_chunks;
    bool fec_used = false;
    const uint64_t now_us = qpc_now_us();

    {
        std::lock_guard<std::mutex> dlock(dec_mutex_);
        auto& dec = decoders_[key];
        if (!dec || dec->current_type != frame.codec || dec->current_rate != frame.sample_rate) {
            dec = std::make_unique<DecoderState>();
            dec->current_type = frame.codec;
            dec->current_rate = frame.sample_rate;
            dec->codec.init(frame.codec, frame.sample_rate, frame.channels, 256);
        }

        if (dec->has_seq) {
            const int32_t diff = static_cast<int32_t>(frame.seq - dec->last_seq);
            if (diff <= 0) {
                if (diff > -100) {
                    return; // Duplicate or stale out-of-order frame already surpassed
                }
                // Remote peer restarted sequence -> resync automatically
                dec->has_seq = false;
                dec->reorder_buf.clear();
                dec->need_fade_in = true;
            }
        }

        if (!dec->has_seq || frame.seq == dec->last_seq + 1) {
            decode_ordered_frame_unlocked(*dec, frame, out_chunks, fec_used);
            while (!dec->reorder_buf.empty() && dec->has_seq &&
                   dec->reorder_buf.begin()->first == dec->last_seq + 1) {
                PendingAudioFrame nxt = std::move(dec->reorder_buf.begin()->second);
                dec->reorder_buf.erase(dec->reorder_buf.begin());
                decode_ordered_frame_unlocked(*dec, nxt.frame, out_chunks, fec_used);
            }
        } else {
            const int32_t diff = static_cast<int32_t>(frame.seq - dec->last_seq);
            if (diff > 1 && diff <= 4) {
                auto& entry = dec->reorder_buf[frame.seq];
                entry.frame = frame;
                entry.rx_us = now_us;

                bool should_flush = (dec->reorder_buf.size() >= 2);
                if (!should_flush && !dec->reorder_buf.empty()) {
                    const uint64_t oldest_us = dec->reorder_buf.begin()->second.rx_us;
                    if (now_us >= oldest_us && (now_us - oldest_us) >= 15'000ULL) {
                        should_flush = true;
                    }
                }
                if (should_flush) {
                    while (!dec->reorder_buf.empty()) {
                        PendingAudioFrame nxt = std::move(dec->reorder_buf.begin()->second);
                        dec->reorder_buf.erase(dec->reorder_buf.begin());
                        decode_ordered_frame_unlocked(*dec, nxt.frame, out_chunks, fec_used);
                    }
                }
            } else {
                while (!dec->reorder_buf.empty()) {
                    PendingAudioFrame nxt = std::move(dec->reorder_buf.begin()->second);
                    dec->reorder_buf.erase(dec->reorder_buf.begin());
                    decode_ordered_frame_unlocked(*dec, nxt.frame, out_chunks, fec_used);
                }
                decode_ordered_frame_unlocked(*dec, frame, out_chunks, fec_used);
            }
        }
    }

    if (fec_used && on_fec_) {
        on_fec_(from_peer);
    }

    if (out_chunks.empty()) return;

    AudioPlayback& target_pb = (stream_id == 1 && route_mic_to_cable) ? mic_playback_ : main_playback_;
    for (const auto& c : out_chunks) {
        if (!c.pcm.empty()) {
            target_pb.push_peer_pcm(from_peer, stream_id, c.pcm.data(), c.pcm.size() / kAudioChannels, frame.sample_rate);
        }
        if (c.dtx_end) {
            target_pb.notify_peer_dtx_pause(from_peer, stream_id);
        }
    }
}

PeerAudioPlaybackStats AudioEngine::get_peer_stats(const PeerId& peer_id) const {
    return main_playback_.get_peer_stats(peer_id);
}

} // namespace desklink
