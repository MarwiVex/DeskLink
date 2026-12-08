#include "audio/audio_codec.h"
#include "audio/audio_engine.h"
#include "audio/audio_playback.h"
#include "audio/jitter_buffer.h"
#include "network/telemetry.h"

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

    // 6. AudioCodec application mode selection, packet loss ctl & PCM16/PCM24 corrupt length rejection
    AudioCodec opus_10ms, opus_5ms;
    CHECK(opus_10ms.init(AudioCodecType::Opus, 48000, kAudioChannels, 128, 10000));
    CHECK(opus_5ms.init(AudioCodecType::Opus, 48000, kAudioChannels, 128, 5000));
    CHECK(opus_10ms.opus_application() == 2049); // OPUS_APPLICATION_AUDIO (enables SILK/Hybrid LBRR FEC)
    CHECK(opus_5ms.opus_application() == 2051);  // OPUS_APPLICATION_RESTRICTED_LOWDELAY for <=5ms
    opus_10ms.set_packet_loss_perc(15);
    CHECK(opus_10ms.packet_loss_perc() == 15);
    opus_10ms.set_packet_loss_perc(150);
    CHECK(opus_10ms.packet_loss_perc() == 100);
    opus_10ms.set_packet_loss_perc(-5);
    CHECK(opus_10ms.packet_loss_perc() == 0);

    std::vector<float> bad_out;
    CHECK(!pcm_dec.decode(pcm_bytes.data(), pcm_bytes.size() - 1, kFrameSamples, bad_out));
    CHECK(!pcm_dec.decode(pcm_bytes.data(), pcm_bytes.size() - 2, kFrameSamples, bad_out));
    CHECK(!pcm_dec.decode(pcm_bytes.data(), pcm_bytes.size() - 4, kFrameSamples, bad_out));
    CHECK(!pcm24_dec.decode(pcm24_bytes.data(), pcm24_bytes.size() - 1, kFrame96, bad_out));
    CHECK(!pcm24_dec.decode(pcm24_bytes.data(), pcm24_bytes.size() - 3, kFrame96, bad_out));
    CHECK(!pcm24_dec.decode(pcm24_bytes.data(), pcm24_bytes.size() - 6, kFrame96, bad_out));

    // 7. 96 kHz -> 48 kHz anti-aliased decimation + Opus 48 kHz encode/decode
    {
        StereoDecimator2x decim;
        std::vector<float> tone_1k(kFrame96 * kAudioChannels);
        std::vector<float> tone_32k(kFrame96 * kAudioChannels);
        for (uint16_t i = 0; i < kFrame96; ++i) {
            const float v1 = 0.5f * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / 96000.0f);
            const float v32 = 0.5f * std::sin(2.0f * 3.14159265f * 32000.0f * static_cast<float>(i) / 96000.0f);
            tone_1k[i * 2] = v1;
            tone_1k[i * 2 + 1] = v1;
            tone_32k[i * 2] = v32;
            tone_32k[i * 2 + 1] = v32;
        }
        std::vector<float> dec_1k, dec_32k;
        decim.process(tone_1k.data(), kFrame96, dec_1k);
        decim.process(tone_1k.data(), kFrame96, dec_1k); // Steady state chunk 2
        CHECK(dec_1k.size() == kFrameSamples * kAudioChannels);
        const float rms_1k_db = AudioEngine::compute_rms_dbfs(dec_1k.data(), kFrameSamples, kAudioChannels);
        CHECK(rms_1k_db > -10.0f && rms_1k_db < -8.0f); // 0.5 sine RMS ~= -9.03 dBFS

        decim.reset();
        decim.process(tone_32k.data(), kFrame96, dec_32k);
        decim.process(tone_32k.data(), kFrame96, dec_32k);
        CHECK(dec_32k.size() == kFrameSamples * kAudioChannels);
        const float rms_32k_db = AudioEngine::compute_rms_dbfs(dec_32k.data(), kFrameSamples, kAudioChannels);
        CHECK(rms_32k_db < -50.0f); // > 40 dB stopband attenuation above 24 kHz Nyquist

        std::vector<uint8_t> opus_from_96;
        std::vector<float> opus_96_dec;
        CHECK(opus_10ms.encode(dec_1k.data(), kFrameSamples, opus_from_96));
        CHECK(opus_dec.decode(opus_from_96.data(), opus_from_96.size(), kFrameSamples, opus_96_dec));
        CHECK(opus_96_dec.size() == kFrameSamples * kAudioChannels);
    }

    // 8. Continuous StereoResampler across callbacks (44.1 kHz -> 48 kHz)
    {
        StereoResampler resampler;
        std::vector<float> resampled;
        constexpr size_t kChunk44 = 441;
        for (int c = 0; c < 10; ++c) {
            std::vector<float> in44(kChunk44 * 2);
            for (size_t i = 0; i < kChunk44; ++i) {
                const size_t sample_idx = static_cast<size_t>(c) * kChunk44 + i;
                const float v = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(sample_idx) / 44100.0f);
                in44[i * 2] = v;
                in44[i * 2 + 1] = v;
            }
            resampler.process(in44.data(), kChunk44, 44100, 48000, resampled);
        }
        const size_t out_frames = resampled.size() / 2;
        CHECK(out_frames >= 4795 && out_frames <= 4800);
        // Verify smooth continuity across all callback boundaries (no clicks/discontinuities)
        for (size_t i = 10; i < out_frames; ++i) {
            const float diff = std::abs(resampled[i * 2] - resampled[(i - 1) * 2]);
            CHECK(diff < 0.04f);
        }
    }

    // 9. 5.1 -> 2.0 and 7.1 -> 2.0 downmix
    {
        // 5.1: FL, FR, FC, LFE, BL, BR
        const float src_51[6] = {0.2f, 0.1f, 0.4f, 0.9f, 0.2f, 0.4f};
        std::vector<float> st51;
        AudioCapture::downmix_to_stereo(src_51, 1, 6, 0x3F, st51);
        CHECK(st51.size() == 2);
        const float exp_l51 = 0.2f + 0.70710678f * 0.4f + 0.70710678f * 0.2f;
        const float exp_r51 = 0.1f + 0.70710678f * 0.4f + 0.70710678f * 0.4f;
        CHECK(std::abs(st51[0] - exp_l51) < 1e-4f);
        CHECK(std::abs(st51[1] - exp_r51) < 1e-4f);

        // 7.1: FL, FR, FC, LFE, BL, BR, SL, SR
        const float src_71[8] = {0.1f, 0.1f, 0.0f, 0.5f, 0.2f, 0.0f, 0.2f, 0.4f};
        std::vector<float> st71;
        AudioCapture::downmix_to_stereo(src_71, 1, 8, 0, st71);
        CHECK(st71.size() == 2);
        const float exp_71 = 0.1f + 0.70710678f * 0.4f;
        CHECK(std::abs(st71[0] - exp_71) < 1e-4f);
        CHECK(std::abs(st71[1] - exp_71) < 1e-4f);
    }

    // 10. AudioJitterBuffer soft underrun without full buffer clear & 2 ms min target
    {
        AudioJitterBuffer jb_soft(48000, kAudioChannels, 2);
        CHECK(jb_soft.target_depth_ms() >= 1.99 && jb_soft.target_depth_ms() <= 2.1);

        std::vector<float> dc_frame(kFrameSamples * kAudioChannels, 0.5f);
        jb_soft.push_frame(dc_frame.data(), kFrameSamples); // 10ms >= 2ms + 5ms preroll
        CHECK(jb_soft.is_started());

        std::vector<float> out(kFrameSamples * kAudioChannels, 0.0f);
        CHECK(jb_soft.pop_frames(out.data(), kFrameSamples) == kFrameSamples);

        // Trigger underrun: must fade out smoothly over ~2 ms and stay started for immediate resume
        CHECK(jb_soft.pop_frames(out.data(), kFrameSamples) == 0);
        CHECK(jb_soft.underruns() == 1);
        CHECK(jb_soft.is_started());
        CHECK(out[0] > 0.4f && out[0] < 0.5f); // Smooth ramp down from 0.5
        CHECK(std::abs(out[96 * 2]) < 1e-5f); // Zeroed after 2 ms (96 frames @ 48 kHz)

        // Immediate resume as soon as 1 frame arrives (no 25-35ms re-preroll required)
        jb_soft.push_frame(dc_frame.data(), kFrameSamples);
        CHECK(jb_soft.pop_frames(out.data(), kFrameSamples) == kFrameSamples);

        // Prolonged >50 ms stall triggers re-preroll
        for (int s = 0; s < 6; ++s) {
            jb_soft.pop_frames(out.data(), kFrameSamples);
        }
        CHECK(!jb_soft.is_started());
    }

    // 11. AudioEngine sequence wrap-around + PCM16 loss concealment + packet loss update
    {
        AudioEngine engine;
        AudioSettings cfg;
        cfg.enabled = true;
        cfg.hub_mode = true;
        cfg.mic_enabled = false;
        CHECK(engine.start(cfg, nullptr, nullptr));
        engine.update_peer_packet_loss("peer-a", 12.0f);

        AudioFrameMsg m;
        m.stream_id = 0;
        m.codec = AudioCodecType::PCM16;
        m.sample_rate = 48000;
        m.channels = kAudioChannels;
        m.frame_samples = kFrameSamples;
        m.payload = pcm_bytes;

        m.seq = 0xFFFFFFFEu;
        engine.on_remote_audio_frame("peer-a", m);
        m.seq = 0xFFFFFFFFu;
        engine.on_remote_audio_frame("peer-a", m);
        m.seq = 1u; // Wrap-around across 0 with 1 lost packet (seq 0) -> concealed + decoded
        engine.on_remote_audio_frame("peer-a", m);
        engine.stop();
    }

    // 12. C1-continuous soft-clipper (no discontinuity step at 0.98)
    {
        CHECK(std::abs(AudioPlayback::soft_clip(0.95f) - 0.95f) < 1e-6f);
        CHECK(std::abs(AudioPlayback::soft_clip(0.9801f) - AudioPlayback::soft_clip(0.9800f)) < 0.001f);
        CHECK(AudioPlayback::soft_clip(1.5f) <= 1.0f && AudioPlayback::soft_clip(1.5f) > 0.95f);
        CHECK(AudioPlayback::soft_clip(-1.5f) >= -1.0f && AudioPlayback::soft_clip(-1.5f) < -0.95f);
    }

    // 13. StereoResampler bounded max_out_frames across 48->96, 48->88.2, 48->44.1, 44.1->48
    {
        struct Case { uint32_t src; uint32_t dst; size_t out_frames; };
        const Case cases[] = {
            {48000, 96000, 960},
            {48000, 88200, 882},
            {48000, 44100, 441},
            {44100, 48000, 480},
        };
        for (const auto& tc : cases) {
            StereoResampler r;
            std::vector<float> in_buf, out_buf;
            for (int cb = 0; cb < 50; ++cb) {
                const size_t need = r.required_input_frames(tc.out_frames, tc.src, tc.dst);
                in_buf.assign(need * 2, 0.25f);
                out_buf.clear();
                r.process(in_buf.data(), need, tc.src, tc.dst, out_buf, tc.out_frames);
                CHECK(out_buf.size() == tc.out_frames * 2);
            }
        }
    }

    // 14. DTX/EOS graceful pause (zero underruns, zero latency inflation) & resume fade-in
    {
        AudioJitterBuffer jb_dtx(48000, kAudioChannels, 10);
        std::vector<float> dc(kFrameSamples * kAudioChannels, 0.6f);
        jb_dtx.push_frame(dc.data(), kFrameSamples);
        jb_dtx.push_frame(dc.data(), kFrameSamples);
        CHECK(jb_dtx.is_started());

        std::vector<float> out(kFrameSamples * kAudioChannels, 0.0f);
        CHECK(jb_dtx.pop_frames(out.data(), kFrameSamples) == kFrameSamples);
        jb_dtx.notify_dtx_pause();
        jb_dtx.pop_frames(out.data(), kFrameSamples);
        jb_dtx.pop_frames(out.data(), kFrameSamples);
        CHECK(jb_dtx.underruns() == 0);
        CHECK(!jb_dtx.is_started());
        CHECK(jb_dtx.target_depth_ms() < 10.5);
    }

    // 15. AudioEngine reorder buffer + reconnect sequence self-healing & PeerTelemetry windowed loss
    {
        AudioEngine eng;
        AudioSettings cfg;
        cfg.enabled = true;
        cfg.hub_mode = true;
        cfg.mic_enabled = false;
        CHECK(eng.start(cfg, nullptr, nullptr));

        AudioFrameMsg m;
        m.stream_id = 0;
        m.codec = AudioCodecType::PCM16;
        m.sample_rate = 48000;
        m.channels = kAudioChannels;
        m.frame_samples = kFrameSamples;
        m.payload = pcm_bytes;

        m.seq = 50000;
        eng.on_remote_audio_frame("peer-r", m);
        m.seq = 1; // Peer restarted -> diff = -49999 < -100 -> must resync and decode
        eng.on_remote_audio_frame("peer-r", m);
        m.seq = 3; // Out-of-order: 3 arrives before 2
        eng.on_remote_audio_frame("peer-r", m);
        m.seq = 2;
        eng.on_remote_audio_frame("peer-r", m);
        eng.stop();

        PeerTelemetry tel;
        uint64_t t = 1'000'000ULL;
        tel.tick(t);
        tel.record_udp_arrival(UdpStreamKind::AudioSys, 1, 0, t, 100);
        tel.record_udp_arrival(UdpStreamKind::AudioSys, 5, 0, t + 10000, 100); // 3 lost
        t += 1'100'000ULL;
        tel.tick(t);
        CHECK(tel.snapshot().packet_loss_pct > 20.0);
        // Clean traffic resumes across subsequent windows -> windowed loss decays
        for (uint32_t s = 6; s < 106; ++s) {
            tel.record_udp_arrival(UdpStreamKind::AudioSys, s, 0, t + s * 10000ULL, 100);
        }
        t += 1'100'000ULL;
        tel.tick(t);
        CHECK(tel.snapshot().packet_loss_pct < 50.0);
        for (uint32_t s = 106; s < 206; ++s) {
            tel.record_udp_arrival(UdpStreamKind::AudioSys, s, 0, t + s * 10000ULL, 100);
        }
        t += 1'100'000ULL;
        tel.tick(t);
        CHECK(tel.snapshot().packet_loss_pct < 35.0);
    }

    std::cout << "test_audio PASSED\n";
    return 0;
}
