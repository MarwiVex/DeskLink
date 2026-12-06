#include "audio/audio_codec.h"
#include "audio/audio_engine.h"
#include "audio/jitter_buffer.h"

#include <cmath>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;

    constexpr uint16_t kFrameSamples = 480; // 10 ms @ 48 kHz
    std::vector<float> sine_in(kFrameSamples * kAudioChannels);
    for (uint16_t i = 0; i < kFrameSamples; ++i) {
        const float v = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
        sine_in[i * 2] = v;
        sine_in[i * 2 + 1] = v;
    }

    // 1. PCM16 lossless round-trip
    AudioCodec pcm_enc, pcm_dec;
    CHECK(pcm_enc.init(AudioCodecType::PCM16, 48000, kAudioChannels, 0));
    CHECK(pcm_dec.init(AudioCodecType::PCM16, 48000, kAudioChannels, 0));
    std::vector<uint8_t> pcm_bytes;
    std::vector<float> pcm_out;
    CHECK(pcm_enc.encode(sine_in.data(), kFrameSamples, pcm_bytes));
    CHECK(pcm_dec.decode(pcm_bytes.data(), pcm_bytes.size(), kFrameSamples, pcm_out));
    CHECK(pcm_out.size() == sine_in.size());
    for (size_t i = 0; i < sine_in.size(); ++i) {
        CHECK(std::abs(pcm_out[i] - sine_in[i]) < 0.001f);
    }

    // 2. PCM24 96 kHz Hi-Res lossless round-trip
    constexpr uint16_t kFrame96 = 960; // 10 ms @ 96 kHz
    std::vector<float> sine_96(kFrame96 * kAudioChannels);
    for (uint16_t i = 0; i < kFrame96; ++i) {
        const float v = 0.35f * std::sin(2.0f * 3.14159265f * 880.0f * static_cast<float>(i) / 96000.0f);
        sine_96[i * 2] = v;
        sine_96[i * 2 + 1] = v;
    }
    AudioCodec pcm24_enc, pcm24_dec;
    CHECK(pcm24_enc.init(AudioCodecType::PCM24, 96000, kAudioChannels, 0));
    CHECK(pcm24_dec.init(AudioCodecType::PCM24, 96000, kAudioChannels, 0));
    std::vector<uint8_t> pcm24_bytes;
    std::vector<float> pcm24_out;
    CHECK(pcm24_enc.encode(sine_96.data(), kFrame96, pcm24_bytes));
    CHECK(pcm24_bytes.size() == kFrame96 * kAudioChannels * 3);
    CHECK(pcm24_dec.decode(pcm24_bytes.data(), pcm24_bytes.size(), kFrame96, pcm24_out));
    CHECK(pcm24_out.size() == sine_96.size());
    for (size_t i = 0; i < sine_96.size(); ++i) {
        CHECK(std::abs(pcm24_out[i] - sine_96[i]) < 1e-4f);
    }

    // 3. Opus ultra-low-latency (10 ms) encode/decode + In-Band FEC + PLC
    AudioCodec opus_enc, opus_dec;
    CHECK(opus_enc.init(AudioCodecType::Opus, 48000, kAudioChannels, 128));
    CHECK(opus_dec.init(AudioCodecType::Opus, 48000, kAudioChannels, 128));
    std::vector<uint8_t> opus_bytes1, opus_bytes2;
    std::vector<float> opus_out;
    CHECK(opus_enc.encode(sine_in.data(), kFrameSamples, opus_bytes1));
    CHECK(opus_enc.encode(sine_in.data(), kFrameSamples, opus_bytes2));
    CHECK(!opus_bytes1.empty() && opus_bytes1.size() < pcm_bytes.size());
    CHECK(opus_dec.decode(opus_bytes1.data(), opus_bytes1.size(), kFrameSamples, opus_out));
    CHECK(opus_out.size() == sine_in.size());

    // Simulate packet 2 lost -> decode_fec from packet N+1 (or packet 2 payload) + PLC fallback
    std::vector<float> fec_out;
    CHECK(opus_dec.decode_fec(opus_bytes2.data(), opus_bytes2.size(), kFrameSamples, fec_out));
    CHECK(fec_out.size() == sine_in.size());

    std::vector<float> plc_out;
    CHECK(opus_dec.decode_plc(kFrameSamples, plc_out));
    CHECK(plc_out.size() == sine_in.size());

    // 4. VAD RMS calculation (-70 dBFS threshold distinction)
    std::vector<float> silence(kFrameSamples * kAudioChannels, 0.0f);
    CHECK(AudioEngine::compute_rms_dbfs(silence.data(), kFrameSamples, kAudioChannels) < -90.0f);
    CHECK(AudioEngine::compute_rms_dbfs(sine_in.data(), kFrameSamples, kAudioChannels) > -20.0f);

    // 5. Adaptive Jitter Buffer + clock-drift resampling
    AudioJitterBuffer jb(48000, kAudioChannels, 10);
    for (int f = 0; f < 4; ++f) {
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
