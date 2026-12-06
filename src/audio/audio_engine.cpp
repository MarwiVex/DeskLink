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
} // namespace

StereoDecimator2x::StereoDecimator2x() {
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kFc = 0.215; // ~20.64 kHz cutoff relative to 96 kHz input rate
    constexpr size_t kCenter = (kNumTaps - 1) / 2;
    double sum = 0.0;
    std::array<double, kNumTaps> raw{};
    for (size_t k = 0; k < kNumTaps; ++k) {
        const double n = static_cast<double>(k) - static_cast<double>(kCenter);
        const double sinc = (k == kCenter)
            ? (2.0 * kFc)
            : (std::sin(2.0 * kPi * kFc * n) / (kPi * n));
        const double win = 0.42
            - 0.5 * std::cos(2.0 * kPi * static_cast<double>(k) / static_cast<double>(kNumTaps - 1))
            + 0.08 * std::cos(4.0 * kPi * static_cast<double>(k) / static_cast<double>(kNumTaps - 1));
        raw[k] = sinc * win;
        sum += raw[k];
    }
    for (size_t k = 0; k < kNumTaps; ++k) {
        coeffs_[k] = static_cast<float>(raw[k] / sum);
    }
    hist_.reserve(4096);
    reset();
}

void StereoDecimator2x::reset() {
    hist_.assign((kNumTaps - 1) * 2, 0.0f);
}

void StereoDecimator2x::process(const float* in_96k_stereo, size_t in_frames, std::vector<float>& out_48k_stereo) {
    out_48k_stereo.clear();
    if (!in_96k_stereo || in_frames == 0) return;

    hist_.insert(hist_.end(), in_96k_stereo, in_96k_stereo + in_frames * 2);
    const size_t total_frames = hist_.size() / 2;
    out_48k_stereo.reserve((in_frames / 2 + 1) * 2);

    size_t pos = 0;
    for (; pos + kNumTaps <= total_frames; pos += 2) {
        float acc_l = 0.0f;
        float acc_r = 0.0f;
        for (size_t k = 0; k < kNumTaps; ++k) {
            const float h = coeffs_[k];
            const size_t idx = (pos + k) * 2;
            acc_l += hist_[idx] * h;
            acc_r += hist_[idx + 1] * h;
        }
        out_48k_stereo.push_back(acc_l);
        out_48k_stereo.push_back(acc_r);
    }

    const size_t rem_samples = (total_frames - pos) * 2;
    if (pos > 0 && rem_samples > 0) {
        std::memmove(hist_.data(), hist_.data() + pos * 2, rem_samples * sizeof(float));
    }
    hist_.resize(rem_samples);
}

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
        sys_enc_opus_.init(AudioCodecType::Opus, 48000, kAudioChannels, settings.opus_bitrate_kbps, settings.frame_us);
        sys_enc_pcm16_.init(AudioCodecType::PCM16, pcm_rate, kAudioChannels, 0, settings.frame_us);
        sys_enc_pcm24_.init(AudioCodecType::PCM24, pcm_rate, kAudioChannels, 0, settings.frame_us);
        sys_decimator_.reset();
    }
    {
        std::lock_guard<std::mutex> ml(mic_enc_mutex_);
        mic_enc_opus_.init(AudioCodecType::Opus, 48000, kAudioChannels, 64, settings.frame_us);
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
        mic_enc_opus_.init(AudioCodecType::Opus, 48000, kAudioChannels, 64, settings.frame_us);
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
    if (!running_.load(std::memory_order_acquire) || !sender_ || !pcm || frames_per_ch == 0) return;

    AudioSettings s;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = settings_;
    }

    const uint32_t cap_rate = actual_cap_rate_.load(std::memory_order_acquire);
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
                // 3 ms soft fade-in on resume using actual capture sample rate
                const size_t ramp_frames = std::min<size_t>(
                    frames_per_ch,
                    (static_cast<size_t>(cap_rate) * 3) / 1000);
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

    std::vector<float> opus_48k_buf;
    std::vector<uint8_t> opus_payload;
    std::vector<uint8_t> pcm16_payload;
    std::vector<uint8_t> pcm24_payload;
    bool has_opus = false;
    bool has_pcm16 = false;
    bool has_pcm24 = false;
    uint16_t opus_frames_per_ch = frames_per_ch;
    const uint32_t seq = sys_seq_.fetch_add(1, std::memory_order_relaxed);

    for (const auto& [pid, rc] : s.peer_routes) {
        if (!rc.send_to_peer) continue;

        AudioFrameMsg msg;
        msg.stream_id = 0;
        msg.codec = rc.codec;
        msg.seq = seq;
        msg.sample_rate = (rc.codec == AudioCodecType::Opus) ? 48000 : cap_rate;
        msg.channels = kAudioChannels;
        msg.frame_samples = frames_per_ch;
        msg.timestamp_us = now_us;

        if (rc.codec == AudioCodecType::PCM24) {
            if (!has_pcm24) {
                std::lock_guard<std::mutex> sl(sys_enc_mutex_);
                has_pcm24 = sys_enc_pcm24_.encode(send_pcm, frames_per_ch, pcm24_payload);
            }
            if (!has_pcm24) continue;
            msg.payload = pcm24_payload;
        } else if (rc.codec == AudioCodecType::PCM16) {
            if (!has_pcm16) {
                std::lock_guard<std::mutex> sl(sys_enc_mutex_);
                has_pcm16 = sys_enc_pcm16_.encode(send_pcm, frames_per_ch, pcm16_payload);
            }
            if (!has_pcm16) continue;
            msg.payload = pcm16_payload;
        } else {
            if (!has_opus) {
                std::lock_guard<std::mutex> sl(sys_enc_mutex_);
                if (cap_rate == 96000) {
                    sys_decimator_.process(send_pcm, frames_per_ch, opus_48k_buf);
                    opus_frames_per_ch = static_cast<uint16_t>(opus_48k_buf.size() / kAudioChannels);
                    if (opus_frames_per_ch > 0) {
                        has_opus = sys_enc_opus_.encode(opus_48k_buf.data(), opus_frames_per_ch, opus_payload);
                    }
                } else {
                    opus_frames_per_ch = frames_per_ch;
                    has_opus = sys_enc_opus_.encode(send_pcm, frames_per_ch, opus_payload);
                }
            }
            if (!has_opus) continue;
            msg.frame_samples = opus_frames_per_ch;
            msg.payload = opus_payload;
        }
        sender_(pid, msg);
    }
}

void AudioEngine::on_local_mic_pcm(const float* pcm, uint16_t frames_per_ch) {
    if (!running_.load(std::memory_order_acquire) || !sender_ || !pcm || frames_per_ch == 0) return;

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
    {
        std::lock_guard<std::mutex> ml(mic_enc_mutex_);
        if (!mic_enc_opus_.encode(pcm, frames_per_ch, payload)) return;
    }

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
    if (frame.channels != kAudioChannels || frame.frame_samples == 0) return;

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

        uint32_t lost_total = 0;
        if (dec->has_seq) {
            // Serial number arithmetic handles uint32_t sequence wrap-around cleanly
            const int32_t diff = static_cast<int32_t>(frame.seq - dec->last_seq);
            if (diff <= 0) {
                return; // Ignore stale duplicate/late UDP frame
            }
            lost_total = static_cast<uint32_t>(diff - 1);
        }

        if (frame.codec == AudioCodecType::Opus) {
            if (lost_total > 0) {
                if (lost_total <= 4) {
                    // Earlier lost frames -> PLC
                    for (uint32_t i = 0; i + 1 < lost_total; ++i) {
                        std::vector<float> plc;
                        if (dec->codec.decode_plc(frame.frame_samples, plc)) {
                            recovered_frames.push_back(std::move(plc));
                        }
                    }
                    // Immediately preceding lost frame (N-1) -> In-Band FEC from current packet N (with PLC fallback)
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
                } else {
                    // Bound recovery cleanly on burst gaps > 4 packets
                    std::vector<float> plc;
                    if (dec->codec.decode_plc(frame.frame_samples, plc)) {
                        recovered_frames.push_back(std::move(plc));
                    }
                }
            }

            if (!dec->codec.decode(frame.payload.data(), frame.payload.size(), frame.frame_samples, pcm)) {
                return;
            }
        } else {
            // Validate & decode PCM16/PCM24 before modifying sequence or generating gap concealment
            if (!dec->codec.decode(frame.payload.data(), frame.payload.size(), frame.frame_samples, pcm)) {
                return;
            }
            if (lost_total > 0) {
                if (lost_total <= 4) {
                    for (uint32_t i = 0; i < lost_total; ++i) {
                        if (i == 0) {
                            recovered_frames.push_back(
                                make_fade_out_frame(dec->last_pcm, frame.frame_samples, frame.channels, frame.sample_rate));
                        } else {
                            recovered_frames.emplace_back(
                                static_cast<size_t>(frame.frame_samples) * frame.channels, 0.0f);
                        }
                    }
                } else if (!dec->last_pcm.empty()) {
                    recovered_frames.push_back(
                        make_fade_out_frame(dec->last_pcm, frame.frame_samples, frame.channels, frame.sample_rate));
                }
            }
        }

        dec->last_seq = frame.seq;
        dec->has_seq = true;
        dec->last_pcm = pcm;
    }

    if (fec_used && on_fec_) {
        on_fec_(from_peer);
    }

    if (frame.stream_id == 1 && route_mic_to_cable) {
        for (const auto& rf : recovered_frames) {
            mic_playback_.push_peer_pcm(from_peer, 1, rf.data(), rf.size() / kAudioChannels, frame.sample_rate);
        }
        mic_playback_.push_peer_pcm(from_peer, 1, pcm.data(), pcm.size() / kAudioChannels, frame.sample_rate);
    } else {
        for (const auto& rf : recovered_frames) {
            main_playback_.push_peer_pcm(from_peer, frame.stream_id, rf.data(), rf.size() / kAudioChannels, frame.sample_rate);
        }
        main_playback_.push_peer_pcm(from_peer, frame.stream_id, pcm.data(), pcm.size() / kAudioChannels, frame.sample_rate);
    }
}

PeerAudioPlaybackStats AudioEngine::get_peer_stats(const PeerId& peer_id) const {
    return main_playback_.get_peer_stats(peer_id);
}

} // namespace desklink
