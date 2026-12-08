#include "audio/audio_codec.h"

#include <opus.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace desklink {

AudioCodec::~AudioCodec() {
    cleanup();
}

void AudioCodec::cleanup() {
    if (enc_) {
        opus_encoder_destroy(enc_);
        enc_ = nullptr;
    }
    if (dec_) {
        opus_decoder_destroy(dec_);
        dec_ = nullptr;
    }
}

bool AudioCodec::init(AudioCodecType type,
                      uint32_t sample_rate,
                      uint8_t channels,
                      uint32_t opus_bitrate_kbps,
                      uint32_t frame_us,
                      bool is_voice) {
    cleanup();
    if (channels == 0) return false;
    type_ = type;
    sample_rate_ = (type == AudioCodecType::Opus) ? 48000 : sample_rate; // Opus native rate is 48 kHz
    channels_ = channels;
    bitrate_kbps_ = opus_bitrate_kbps;
    frame_us_ = (frame_us == 0) ? 10000 : frame_us;
    opus_application_ = 0;

    if (type_ == AudioCodecType::PCM16 || type_ == AudioCodecType::PCM24) {
        return true;
    }

    // OPUS_APPLICATION_RESTRICTED_LOWDELAY is CELT-only and never emits LBRR In-Band FEC.
    // Use OPUS_APPLICATION_AUDIO (system) / OPUS_APPLICATION_VOIP (voice) for >= 10 ms frames
    // so In-Band FEC is active; keep RESTRICTED_LOWDELAY for <= 5 ms ultra-low-latency frames.
    const int app = (frame_us_ <= 5000)
        ? OPUS_APPLICATION_RESTRICTED_LOWDELAY
        : (is_voice ? OPUS_APPLICATION_VOIP : OPUS_APPLICATION_AUDIO);
    opus_application_ = app;

    int err = OPUS_OK;
    enc_ = opus_encoder_create(static_cast<opus_int32>(sample_rate_), channels, app, &err);
    if (err != OPUS_OK || !enc_) {
        cleanup();
        return false;
    }

    const uint32_t eff_kbps = (opus_bitrate_kbps > 0) ? opus_bitrate_kbps : 128;
    opus_encoder_ctl(enc_, OPUS_SET_BITRATE(static_cast<opus_int32>(eff_kbps * 1000)));
    opus_encoder_ctl(enc_, OPUS_SET_VBR_CONSTRAINT(1));
    opus_encoder_ctl(enc_, OPUS_SET_COMPLEXITY(8));
    opus_encoder_ctl(enc_, OPUS_SET_SIGNAL(is_voice ? OPUS_SIGNAL_VOICE : OPUS_SIGNAL_MUSIC));
    opus_encoder_ctl(enc_, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(enc_, OPUS_SET_PACKET_LOSS_PERC(packet_loss_perc_));

    dec_ = opus_decoder_create(static_cast<opus_int32>(sample_rate_), channels, &err);
    if (err != OPUS_OK || !dec_) {
        cleanup();
        return false;
    }
    return true;
}

void AudioCodec::set_opus_bitrate(uint32_t kbps) {
    bitrate_kbps_ = kbps;
    if (enc_) {
        const uint32_t eff_kbps = (kbps > 0) ? kbps : 128;
        opus_encoder_ctl(enc_, OPUS_SET_BITRATE(static_cast<opus_int32>(eff_kbps * 1000)));
    }
}

void AudioCodec::set_packet_loss_perc(int pct) {
    const int clamped = std::clamp(pct, 0, 100);
    if (clamped == packet_loss_perc_) return;
    packet_loss_perc_ = clamped;
    if (enc_) {
        opus_encoder_ctl(enc_, OPUS_SET_PACKET_LOSS_PERC(packet_loss_perc_));
    }
}

bool AudioCodec::encode(const float* pcm_interleaved, uint16_t frame_samples_per_ch, std::vector<uint8_t>& out_bytes) {
    if (!pcm_interleaved || frame_samples_per_ch == 0) return false;

    const size_t total_samples = static_cast<size_t>(frame_samples_per_ch) * channels_;

    if (type_ == AudioCodecType::PCM16) {
        out_bytes.resize(total_samples * sizeof(int16_t));
        auto* dst = reinterpret_cast<int16_t*>(out_bytes.data());
        for (size_t i = 0; i < total_samples; ++i) {
            const float clamped = std::clamp(pcm_interleaved[i], -1.0f, 1.0f);
            dst[i] = static_cast<int16_t>(std::lrint(clamped * 32767.0f));
        }
        return true;
    }

    if (type_ == AudioCodecType::PCM24) {
        out_bytes.resize(total_samples * 3);
        for (size_t i = 0; i < total_samples; ++i) {
            const float clamped = std::clamp(pcm_interleaved[i], -1.0f, 1.0f);
            const int32_t v = static_cast<int32_t>(std::llround(static_cast<double>(clamped) * 8388607.0));
            out_bytes[i * 3 + 0] = static_cast<uint8_t>(v & 0xFF);
            out_bytes[i * 3 + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
            out_bytes[i * 3 + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        }
        return true;
    }

    if (!enc_) return false;
    out_bytes.resize(4000);
    const int n = opus_encode_float(enc_, pcm_interleaved, frame_samples_per_ch,
                                    out_bytes.data(), static_cast<opus_int32>(out_bytes.size()));
    if (n < 0) {
        out_bytes.clear();
        return false;
    }
    out_bytes.resize(static_cast<size_t>(n));
    return true;
}

bool AudioCodec::decode(const uint8_t* bytes, size_t len, uint16_t frame_samples_per_ch, std::vector<float>& out_pcm) {
    if (!bytes || len == 0 || frame_samples_per_ch == 0 || channels_ == 0) {
        out_pcm.clear();
        return false;
    }

    if (type_ == AudioCodecType::PCM16) {
        const size_t frame_bytes = static_cast<size_t>(channels_) * sizeof(int16_t);
        const size_t expected_bytes = static_cast<size_t>(frame_samples_per_ch) * frame_bytes;
        if ((len % frame_bytes) != 0 || len != expected_bytes) {
            out_pcm.clear();
            return false;
        }
        const size_t total_samples = len / sizeof(int16_t);
        out_pcm.resize(total_samples);
        for (size_t i = 0; i < total_samples; ++i) {
            int16_t s = 0;
            std::memcpy(&s, bytes + i * sizeof(int16_t), sizeof(int16_t));
            out_pcm[i] = static_cast<float>(s) / 32768.0f;
        }
        return true;
    }

    if (type_ == AudioCodecType::PCM24) {
        const size_t frame_bytes = static_cast<size_t>(channels_) * 3;
        const size_t expected_bytes = static_cast<size_t>(frame_samples_per_ch) * frame_bytes;
        if ((len % frame_bytes) != 0 || len != expected_bytes) {
            out_pcm.clear();
            return false;
        }
        const size_t total_samples = len / 3;
        out_pcm.resize(total_samples);
        for (size_t i = 0; i < total_samples; ++i) {
            int32_t v = static_cast<int32_t>(bytes[i * 3]) |
                        (static_cast<int32_t>(bytes[i * 3 + 1]) << 8) |
                        (static_cast<int32_t>(bytes[i * 3 + 2]) << 16);
            if (v & 0x800000) v |= static_cast<int32_t>(0xFF000000); // Sign extend 24-bit
            out_pcm[i] = static_cast<float>(static_cast<double>(v) / 8388608.0);
        }
        return true;
    }

    if (!dec_) return false;
    out_pcm.resize(static_cast<size_t>(frame_samples_per_ch) * channels_);
    const int decoded = opus_decode_float(dec_, bytes, static_cast<opus_int32>(len),
                                          out_pcm.data(), frame_samples_per_ch, 0);
    if (decoded < 0) {
        out_pcm.clear();
        return false;
    }
    out_pcm.resize(static_cast<size_t>(decoded) * channels_);
    return true;
}

bool AudioCodec::decode_fec(const uint8_t* next_bytes, size_t len, uint16_t frame_samples_per_ch, std::vector<float>& out_pcm) {
    if (type_ != AudioCodecType::Opus || !dec_ || !next_bytes || len == 0 || frame_samples_per_ch == 0) {
        return false;
    }
    out_pcm.resize(static_cast<size_t>(frame_samples_per_ch) * channels_);
    const int decoded = opus_decode_float(dec_, next_bytes, static_cast<opus_int32>(len),
                                          out_pcm.data(), frame_samples_per_ch, 1 /* decode_fec */);
    if (decoded <= 0) {
        out_pcm.clear();
        return false;
    }
    out_pcm.resize(static_cast<size_t>(decoded) * channels_);
    return true;
}

bool AudioCodec::decode_plc(uint16_t frame_samples_per_ch, std::vector<float>& out_pcm) {
    if (type_ != AudioCodecType::Opus || !dec_) {
        out_pcm.assign(static_cast<size_t>(frame_samples_per_ch) * channels_, 0.0f);
        return true;
    }
    out_pcm.resize(static_cast<size_t>(frame_samples_per_ch) * channels_);
    const int decoded = opus_decode_float(dec_, nullptr, 0, out_pcm.data(), frame_samples_per_ch, 0);
    if (decoded < 0) {
        out_pcm.assign(static_cast<size_t>(frame_samples_per_ch) * channels_, 0.0f);
        return false;
    }
    out_pcm.resize(static_cast<size_t>(decoded) * channels_);
    return true;
}

} // namespace desklink
