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
 * Dual-mode audio codec:
 * - PCM16: Zero algorithmic delay lossless stereo (Ethernet)
 * - Opus: Ultra-low-latency (2.5 / 5 / 10 / 20 ms) with in-band FEC and PLC (Wi-Fi / Mixed)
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
    bool decode_plc(uint16_t frame_samples_per_ch, std::vector<float>& out_pcm);

    AudioCodecType type() const { return type_; }
    uint32_t sample_rate() const { return sample_rate_; }
    uint8_t channels() const { return channels_; }

private:
    void cleanup();

    AudioCodecType type_ = AudioCodecType::Opus;
    uint32_t sample_rate_ = kAudioSampleRate;
    uint8_t channels_ = kAudioChannels;
    uint32_t bitrate_kbps_ = 128;

    OpusEncoder* enc_ = nullptr;
    OpusDecoder* dec_ = nullptr;
};

} // namespace desklink
