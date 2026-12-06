#include "audio/audio_codec.h"
#include "audio/jitter_buffer.h"

#include <cmath>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;

    constexpr uint16_t kFrameSamples = 240; // 5 ms @ 48 kHz
    std::vector<float> sine_in(kFrameSamples * kAudioChannels);
    for (uint16_t i = 0; i < kFrameSamples; ++i) {
        const float v = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
        sine_in[i * 2] = v;
        sine_in[i * 2 + 1] = v;
    }

    // 1. PCM16 lossless round-trip
    AudioCodec pcm_enc, pcm_dec;
    CHECK(pcm_enc.init(AudioCodecType::PCM16, kAudioSampleRate, kAudioChannels, 0));
    CHECK(pcm_dec.init(AudioCodecType::PCM16, kAudioSampleRate, kAudioChannels, 0));
    std::vector<uint8_t> pcm_bytes;
    std::vector<float> pcm_out;
    CHECK(pcm_enc.encode(sine_in.data(), kFrameSamples, pcm_bytes));
    CHECK(pcm_dec.decode(pcm_bytes.data(), pcm_bytes.size(), kFrameSamples, pcm_out));
    CHECK(pcm_out.size() == sine_in.size());
    for (size_t i = 0; i < sine_in.size(); ++i) {
        CHECK(std::abs(pcm_out[i] - sine_in[i]) < 0.001f);
    }

    // 2. Opus ultra-low-latency (5 ms) encode/decode + PLC
    AudioCodec opus_enc, opus_dec;
    CHECK(opus_enc.init(AudioCodecType::Opus, kAudioSampleRate, kAudioChannels, 128));
    CHECK(opus_dec.init(AudioCodecType::Opus, kAudioSampleRate, kAudioChannels, 128));
    std::vector<uint8_t> opus_bytes;
    std::vector<float> opus_out;
    CHECK(opus_enc.encode(sine_in.data(), kFrameSamples, opus_bytes));
    CHECK(!opus_bytes.empty() && opus_bytes.size() < pcm_bytes.size());
    CHECK(opus_dec.decode(opus_bytes.data(), opus_bytes.size(), kFrameSamples, opus_out));
    CHECK(opus_out.size() == sine_in.size());

    std::vector<float> plc_out;
    CHECK(opus_dec.decode_plc(kFrameSamples, plc_out));
    CHECK(plc_out.size() == sine_in.size());

    // 3. Adaptive Jitter Buffer + clock-drift resampling
    AudioJitterBuffer jb(kAudioSampleRate, kAudioChannels, 10);
    for (int f = 0; f < 6; ++f) {
        jb.push_frame(sine_in.data(), kFrameSamples);
    }
    CHECK(jb.current_depth_ms() >= 25.0);
    std::vector<float> play_out(kFrameSamples * kAudioChannels);
    const size_t popped = jb.pop_frames(play_out.data(), kFrameSamples);
    CHECK(popped == kFrameSamples);
    CHECK(jb.underruns() == 0);

    std::cout << "test_audio PASSED\n";
    return 0;
}
