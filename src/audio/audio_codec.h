#pragma once

#include "common/types.h"

#include <cstdint>
#include <vector>

struct OpusEncoder;
struct OpusDecoder;

namespace desklink {

constexpr uint32_t kAudioSampleRate = 48000;
constexpr uint8_t kAudioChannels = 2;

/**
 * Multi-mode audio codec:
 * - PCM16: Zero-delay 16-bit lossless stereo (48 or 96 kHz)
 * - PCM24: Zero-delay 24-bit packed lossless stereo (48 or 96 kHz)
 * - Opus: Ultra-low-latency (2.5 / 5 / 10 / 20 ms) with in-band FEC decoding & PLC
 */
class AudioCodec {
public:
    AudioCodec() = default;
    ~AudioCodec();

    AudioCodec(const AudioCodec&) = delete;
    AudioCodec& operator=(const AudioCodec&) = delete;

    bool init(AudioCodecType type, uint32_t sample_rate, uint8_t channels, uint32_t opus_bitrate_kbps);
    void set_opus_bitrate(uint32_t kbps);

    bool encode(const float* pcm_interleaved, uint16_t frame_samples_per_ch, std::vector<uint8_t>& out_bytes);
    bool decode(const uint8_t* bytes, size_t len, uint16_t frame_samples_per_ch, std::vector<float>& out_pcm);

    // Recovers lost packet N using In-Band FEC embedded inside packet N+1 (decode_fec = 1)
    bool decode_fec(const uint8_t* next_bytes, size_t len, uint16_t frame_samples_per_ch, std::vector<float>& out_pcm);
    bool decode_plc(uint16_t frame_samples_per_ch, std::vector<float>& out_pcm);

    AudioCodecType type() const { return type_; }
    uint32_t sample_rate() const { return sample_rate_; }
    uint8_t channels() const { return channels_; }

private:
    void cleanup();

    AudioCodecType type_ = AudioCodecType::Opus;
    uint32_t sample_rate_ = kAudioSampleRate;
    uint8_t channels_ = kAudioChannels;
    uint32_t bitrate_kbps_ = 256;

    OpusEncoder* enc_ = nullptr;
    OpusDecoder* dec_ = nullptr;
};

} // namespace desklink
