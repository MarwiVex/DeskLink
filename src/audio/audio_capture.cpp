#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#if __has_include(<audioclientactivationparams.h>)
#include <audioclientactivationparams.h>
#else
#ifndef VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK
#define VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK L"VAD\\Process_Loopback"
#endif

typedef enum PROCESS_LOOPBACK_MODE {
    PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE = 0,
    PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE = 1
} PROCESS_LOOPBACK_MODE;

typedef struct AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS {
    DWORD TargetProcessId;
    PROCESS_LOOPBACK_MODE ProcessLoopbackMode;
} AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS;

typedef enum AUDIOCLIENT_ACTIVATION_TYPE {
    AUDIOCLIENT_ACTIVATION_TYPE_DEFAULT = 0,
    AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK = 1
} AUDIOCLIENT_ACTIVATION_TYPE;

typedef struct AUDIOCLIENT_ACTIVATION_PARAMS {
    AUDIOCLIENT_ACTIVATION_TYPE ActivationType;
    union {
        AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS ProcessLoopbackParams;
    } DUMMYUNIONNAME;
} AUDIOCLIENT_ACTIVATION_PARAMS;
#endif
#include <avrt.h>
#include <mmsystem.h>

#include "audio/audio_capture.h"
#include "audio/audio_codec.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace desklink {

namespace {
struct CaptureTimePeriodGuard {
    bool active = false;
    explicit CaptureTimePeriodGuard(UINT ms) : period_(ms) {
        active = (timeBeginPeriod(ms) == TIMERR_NOERROR);
    }
    ~CaptureTimePeriodGuard() {
        if (active) timeEndPeriod(period_);
    }
    UINT period_ = 1;
};

class CaptureDeviceNotifier final : public IMMNotificationClient {
public:
    CaptureDeviceNotifier(EDataFlow target_flow, std::atomic<bool>& flag, HANDLE wake_event)
        : target_flow_(target_flow), flag_(flag), wake_event_(wake_event) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == target_flow_ && role == eConsole) {
            flag_.store(true, std::memory_order_release);
            if (wake_event_) SetEvent(wake_event_);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    ~CaptureDeviceNotifier() = default;
    volatile LONG ref_ = 1;
    EDataFlow target_flow_;
    std::atomic<bool>& flag_;
    HANDLE wake_event_;
};

class ProcessLoopbackHandler final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    explicit ProcessLoopbackHandler(HANDLE done_event) : done_event_(done_event) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) ||
            riid == __uuidof(IActivateAudioInterfaceCompletionHandler) ||
            riid == __uuidof(IAgileObject)) {
            *ppv = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        HRESULT hr_act = E_FAIL;
        IUnknown* unk = nullptr;
        if (SUCCEEDED(op->GetActivateResult(&hr_act, &unk)) && SUCCEEDED(hr_act) && unk) {
            unk->QueryInterface(__uuidof(IAudioClient), reinterpret_cast<void**>(&client));
            unk->Release();
        }
        result_hr = hr_act;
        SetEvent(done_event_);
        return S_OK;
    }

    IAudioClient* client = nullptr;
    HRESULT result_hr = E_FAIL;

private:
    ~ProcessLoopbackHandler() = default;
    volatile LONG ref_ = 1;
    HANDLE done_event_ = nullptr;
};

WAVEFORMATEXTENSIBLE make_stereo_float_fmt(uint32_t sample_rate) {
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = 2;
    wf.Format.nSamplesPerSec = sample_rate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = 8;
    wf.Format.nAvgBytesPerSec = sample_rate * 8;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return wf;
}

WAVEFORMATEXTENSIBLE make_stereo_pcm_fmt(uint32_t sample_rate, uint16_t bits_per_sample, uint16_t valid_bits) {
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = 2;
    wf.Format.nSamplesPerSec = sample_rate;
    wf.Format.wBitsPerSample = bits_per_sample;
    wf.Format.nBlockAlign = static_cast<WORD>(2 * (bits_per_sample / 8));
    wf.Format.nAvgBytesPerSec = sample_rate * wf.Format.nBlockAlign;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = valid_bits;
    wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    return wf;
}

WAVEFORMATEXTENSIBLE make_mono_float_fmt(uint32_t sample_rate) {
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = 1;
    wf.Format.nSamplesPerSec = sample_rate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = 4;
    wf.Format.nAvgBytesPerSec = sample_rate * 4;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = SPEAKER_FRONT_CENTER;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return wf;
}

WAVEFORMATEXTENSIBLE make_mono_pcm_fmt(uint32_t sample_rate, uint16_t bits_per_sample, uint16_t valid_bits) {
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = 1;
    wf.Format.nSamplesPerSec = sample_rate;
    wf.Format.wBitsPerSample = bits_per_sample;
    wf.Format.nBlockAlign = static_cast<WORD>(bits_per_sample / 8);
    wf.Format.nAvgBytesPerSec = sample_rate * wf.Format.nBlockAlign;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = valid_bits;
    wf.dwChannelMask = SPEAKER_FRONT_CENTER;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    return wf;
}

void unpack_raw_to_float(const uint8_t* src_bytes,
                         UINT32 num_frames,
                         const WAVEFORMATEX* fmt,
                         std::vector<float>& out_float) {
    const uint16_t ch = std::max<uint16_t>(1, fmt->nChannels);
    const size_t total = static_cast<size_t>(num_frames) * ch;
    out_float.resize(total);

    const bool is_ext = (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE);
    const bool is_float = (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                          (is_ext && reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);

    if (is_float && fmt->wBitsPerSample == 32) {
        std::memcpy(out_float.data(), src_bytes, total * sizeof(float));
    } else if (!is_float && fmt->wBitsPerSample == 32) {
        const uint16_t valid_bits = is_ext
            ? std::clamp<uint16_t>(reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt)->Samples.wValidBitsPerSample, 1, 32)
            : 32;
        const uint32_t mask = (valid_bits < 32) ? (~((1u << (32 - valid_bits)) - 1u)) : 0xFFFFFFFFu;
        for (size_t i = 0; i < total; ++i) {
            int32_t raw = 0;
            std::memcpy(&raw, src_bytes + i * sizeof(int32_t), sizeof(int32_t));
            const int32_t masked = static_cast<int32_t>(static_cast<uint32_t>(raw) & mask);
            out_float[i] = static_cast<float>(static_cast<double>(masked) / 2147483648.0);
        }
    } else if (!is_float && fmt->wBitsPerSample == 24) {
        for (size_t i = 0; i < total; ++i) {
            const uint8_t* p = src_bytes + i * 3;
            int32_t v = static_cast<int32_t>(p[0]) |
                        (static_cast<int32_t>(p[1]) << 8) |
                        (static_cast<int32_t>(p[2]) << 16);
            if (v & 0x800000) v |= static_cast<int32_t>(0xFF000000);
            out_float[i] = static_cast<float>(static_cast<double>(v) / 8388608.0);
        }
    } else if (!is_float && fmt->wBitsPerSample == 16) {
        for (size_t i = 0; i < total; ++i) {
            int16_t s = 0;
            std::memcpy(&s, src_bytes + i * sizeof(int16_t), sizeof(int16_t));
            out_float[i] = static_cast<float>(s) / 32768.0f;
        }
    } else {
        std::fill(out_float.begin(), out_float.end(), 0.0f);
    }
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

StereoResampler::StereoResampler() {
    buf_.reserve(16384);
}

void StereoResampler::reset() {
    buf_.clear();
    phase_ = 1.0;
    seeded_ = false;
    last_src_rate_ = 0;
    last_dst_rate_ = 0;
}

size_t StereoResampler::required_input_frames(size_t out_frames, uint32_t src_rate, uint32_t dst_rate) const {
    if (out_frames == 0 || src_rate == 0 || dst_rate == 0) return 0;
    if (src_rate == dst_rate) return out_frames;
    const double step = static_cast<double>(src_rate) / static_cast<double>(dst_rate);
    const bool same_rates = (last_src_rate_ == src_rate && last_dst_rate_ == dst_rate);
    const double start_phase = (same_rates && seeded_) ? phase_ : 1.0;
    const size_t cur_frames = (same_rates && seeded_) ? (buf_.size() / 2) : 1;
    const double last_phase = start_phase + static_cast<double>(out_frames - 1) * step;
    const size_t needed_total = static_cast<size_t>(std::floor(last_phase)) + 4; // +1 ULP safety margin
    return (needed_total > cur_frames) ? (needed_total - cur_frames) : 0;
}

void StereoResampler::run_cubic_loop(uint32_t src_rate,
                                     uint32_t dst_rate,
                                     std::vector<float>& out_stereo,
                                     size_t max_out_frames) {
    const size_t total_frames = buf_.size() / 2;
    const double step = static_cast<double>(src_rate) / static_cast<double>(dst_rate);

    size_t produced = 0;
    while (produced < max_out_frames) {
        const size_t k = static_cast<size_t>(std::floor(phase_));
        if (k + 2 >= total_frames) break;
        const float t = static_cast<float>(phase_ - static_cast<double>(k));
        for (int c = 0; c < 2; ++c) {
            const float p0 = buf_[(k - 1) * 2 + c];
            const float p1 = buf_[k * 2 + c];
            const float p2 = buf_[(k + 1) * 2 + c];
            const float p3 = buf_[(k + 2) * 2 + c];
            const float a0 = -0.5f * p0 + 1.5f * p1 - 1.5f * p2 + 0.5f * p3;
            const float a1 = p0 - 2.5f * p1 + 2.0f * p2 - 0.5f * p3;
            const float a2 = -0.5f * p0 + 0.5f * p2;
            const float a3 = p1;
            out_stereo.push_back(((a0 * t + a1) * t + a2) * t + a3);
        }
        phase_ += step;
        ++produced;
    }

    const size_t k_next = static_cast<size_t>(std::floor(phase_));
    const size_t discard = (k_next > 1) ? (k_next - 1) : 0;
    if (discard > 0 && discard <= total_frames) {
        const size_t rem_samples = (total_frames - discard) * 2;
        if (rem_samples > 0) {
            std::memmove(buf_.data(), buf_.data() + discard * 2, rem_samples * sizeof(float));
        }
        buf_.resize(rem_samples);
        phase_ -= static_cast<double>(discard);
    }
}

void StereoResampler::process(const float* interleaved_stereo,
                              size_t in_frames,
                              uint32_t src_rate,
                              uint32_t dst_rate,
                              std::vector<float>& out_stereo,
                              size_t max_out_frames) {
    if (src_rate == 0 || dst_rate == 0 || max_out_frames == 0) return;
    if (in_frames == 0) {
        if (seeded_ && src_rate != dst_rate && last_src_rate_ == src_rate && last_dst_rate_ == dst_rate) {
            run_cubic_loop(src_rate, dst_rate, out_stereo, max_out_frames);
        }
        return;
    }
    if (!interleaved_stereo) return;
    if (last_src_rate_ != src_rate || last_dst_rate_ != dst_rate) {
        reset();
        last_src_rate_ = src_rate;
        last_dst_rate_ = dst_rate;
    }
    if (src_rate == dst_rate) {
        const size_t take = std::min(in_frames, max_out_frames);
        out_stereo.insert(out_stereo.end(), interleaved_stereo, interleaved_stereo + take * 2);
        return;
    }
    if (!seeded_) {
        buf_.assign(2, 0.0f);
        phase_ = 1.0;
        seeded_ = true;
    }
    buf_.insert(buf_.end(), interleaved_stereo, interleaved_stereo + in_frames * 2);
    run_cubic_loop(src_rate, dst_rate, out_stereo, max_out_frames);
}

void StereoResampler::process_silence(size_t in_frames,
                                      uint32_t src_rate,
                                      uint32_t dst_rate,
                                      std::vector<float>& out_stereo,
                                      size_t max_out_frames) {
    if (in_frames == 0 || src_rate == 0 || dst_rate == 0 || max_out_frames == 0) return;
    if (last_src_rate_ != src_rate || last_dst_rate_ != dst_rate) {
        reset();
        last_src_rate_ = src_rate;
        last_dst_rate_ = dst_rate;
    }
    if (src_rate == dst_rate) {
        const size_t take = std::min(in_frames, max_out_frames);
        out_stereo.insert(out_stereo.end(), take * 2, 0.0f);
        return;
    }
    if (!seeded_) {
        buf_.assign(2, 0.0f);
        phase_ = 1.0;
        seeded_ = true;
    }
    buf_.insert(buf_.end(), in_frames * 2, 0.0f);
    run_cubic_loop(src_rate, dst_rate, out_stereo, max_out_frames);
}

void AudioCapture::downmix_to_stereo(const float* interleaved_src,
                                     size_t num_frames,
                                     uint16_t src_channels,
                                     uint32_t channel_mask,
                                     std::vector<float>& out_stereo) {
    out_stereo.resize(num_frames * 2);
    if (!interleaved_src || num_frames == 0 || src_channels == 0) {
        std::fill(out_stereo.begin(), out_stereo.end(), 0.0f);
        return;
    }

    if (src_channels == 1) {
        for (size_t i = 0; i < num_frames; ++i) {
            const float m = interleaved_src[i];
            out_stereo[i * 2] = m;
            out_stereo[i * 2 + 1] = m;
        }
        return;
    }

    if (src_channels == 2) {
        std::memcpy(out_stereo.data(), interleaved_src, num_frames * 2 * sizeof(float));
        return;
    }

    constexpr float kInvSqrt2 = 0.70710678f;
    // Map up to 16 channels to left/right weights according to channel_mask (or standard layout)
    std::array<float, 16> wl{};
    std::array<float, 16> wr{};
    const uint16_t capped_ch = std::min<uint16_t>(src_channels, 16);

    if (channel_mask != 0) {
        uint16_t idx = 0;
        for (uint32_t bit = 0; bit < 32 && idx < capped_ch; ++bit) {
            const uint32_t flag = (1u << bit);
            if ((channel_mask & flag) == 0) continue;
            switch (flag) {
                case SPEAKER_FRONT_LEFT:
                    wl[idx] = 1.0f; break;
                case SPEAKER_FRONT_RIGHT:
                    wr[idx] = 1.0f; break;
                case SPEAKER_FRONT_CENTER:
                    wl[idx] = kInvSqrt2; wr[idx] = kInvSqrt2; break;
                case SPEAKER_LOW_FREQUENCY:
                    break; // Exclude LFE from stereo mix
                case SPEAKER_BACK_LEFT:
                case SPEAKER_SIDE_LEFT:
                case SPEAKER_FRONT_LEFT_OF_CENTER:
                    wl[idx] = kInvSqrt2; break;
                case SPEAKER_BACK_RIGHT:
                case SPEAKER_SIDE_RIGHT:
                case SPEAKER_FRONT_RIGHT_OF_CENTER:
                    wr[idx] = kInvSqrt2; break;
                case SPEAKER_BACK_CENTER:
                    wl[idx] = 0.5f; wr[idx] = 0.5f; break;
                default:
                    break;
            }
            ++idx;
        }
    } else {
        // Positional fallback (Quad=4, 5.1=6, 7.1=8, etc.)
        wl[0] = 1.0f;
        wr[1] = 1.0f;
        if (src_channels == 4) {
            wl[2] = kInvSqrt2; // BL
            wr[3] = kInvSqrt2; // BR
        } else {
            if (capped_ch >= 3) { wl[2] = kInvSqrt2; wr[2] = kInvSqrt2; } // FC
            // ch 3 is LFE
            if (capped_ch >= 5) wl[4] = kInvSqrt2; // BL
            if (capped_ch >= 6) wr[5] = kInvSqrt2; // BR
            if (capped_ch >= 7) wl[6] = kInvSqrt2; // SL
            if (capped_ch >= 8) wr[7] = kInvSqrt2; // SR
        }
    }

    auto soft_limit = [](float x) noexcept -> float {
        constexpr float kKnee = 0.95f;
        constexpr float kInvRem = 1.0f / (1.0f - kKnee);
        const float ax = std::abs(x);
        if (ax <= kKnee) return x;
        return std::copysign(kKnee + (1.0f - kKnee) * std::tanh((ax - kKnee) * kInvRem), x);
    };

    for (size_t i = 0; i < num_frames; ++i) {
        const float* frame = interleaved_src + i * src_channels;
        float l = 0.0f;
        float r = 0.0f;
        for (uint16_t c = 0; c < capped_ch; ++c) {
            l += frame[c] * wl[c];
            r += frame[c] * wr[c];
        }
        out_stereo[i * 2] = std::clamp(soft_limit(l), -1.0f, 1.0f);
        out_stereo[i * 2 + 1] = std::clamp(soft_limit(r), -1.0f, 1.0f);
    }
}

AudioCapture::~AudioCapture() {
    stop();
}

bool AudioCapture::start(AudioCaptureSource source,
                         uint32_t target_pid,
                         bool exclude_pid,
                         uint32_t target_sample_rate,
                         uint8_t target_bit_depth,
                         bool exclusive_mode,
                         uint32_t frame_us,
                         AudioCapturedCallback on_frame) {
    stop();
    source_ = source;
    target_pid_ = target_pid;
    exclude_pid_ = exclude_pid;
    const uint32_t rate = (target_sample_rate == 96000) ? 96000 : 48000;
    target_sample_rate_.store(rate, std::memory_order_relaxed);
    actual_sample_rate_.store(rate, std::memory_order_release);
    target_bit_depth_.store(target_bit_depth == 24 ? 24 : 16, std::memory_order_relaxed);
    exclusive_mode_ = exclusive_mode;
    frame_us_.store(frame_us, std::memory_order_relaxed);
    on_frame_ = std::move(on_frame);

    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&AudioCapture::capture_thread_proc, this);
    return true;
}

void AudioCapture::stop() {
    running_.store(false, std::memory_order_release);
    if (stop_event_) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (stop_event_) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
}

void AudioCapture::set_frame_us(uint32_t frame_us) {
    frame_us_.store(frame_us, std::memory_order_relaxed);
}

void AudioCapture::capture_thread_proc() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CaptureTimePeriodGuard timer_res(1);

    DWORD task_idx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

    const uint32_t t_rate = target_sample_rate_.load(std::memory_order_relaxed);
    const uint8_t t_bits = target_bit_depth_.load(std::memory_order_relaxed);

    StereoDecimator2x decimator;
    StereoResampler resampler;
    std::vector<float> tmp_src;
    std::vector<float> tmp_stereo;
    std::vector<float> tmp_decim;
    std::vector<float> accum;
    tmp_src.reserve(8192);
    tmp_stereo.reserve(4096);
    tmp_decim.reserve(4096);
    accum.reserve(16384);

    while (running_.load(std::memory_order_acquire)) {
        IAudioClient* client = nullptr;
        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* device = nullptr;
        WAVEFORMATEX* mix_fmt = nullptr;
        WAVEFORMATEXTENSIBLE proc_fmt = make_stereo_float_fmt(t_rate);
        WAVEFORMATEXTENSIBLE chosen_excl_fmt{};
        bool owns_mix_fmt = false;
        bool using_process_loopback = false;

        HRESULT hr = S_OK;
        if (source_ == AudioCaptureSource::ProcessLoopback && target_pid_ > 0) {
            HANDLE done_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            auto* handler = new ProcessLoopbackHandler(done_ev);

            AUDIOCLIENT_ACTIVATION_PARAMS acp{};
            acp.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
            acp.ProcessLoopbackParams.ProcessLoopbackMode = exclude_pid_
                ? PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE
                : PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
            acp.ProcessLoopbackParams.TargetProcessId = target_pid_;

            PROPVARIANT pv{};
            pv.vt = VT_BLOB;
            pv.blob.cbSize = sizeof(acp);
            pv.blob.pBlobData = reinterpret_cast<BYTE*>(&acp);

            IActivateAudioInterfaceAsyncOperation* async_op = nullptr;
            hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                                             __uuidof(IAudioClient), &pv, handler, &async_op);
            if (SUCCEEDED(hr) && done_ev) {
                WaitForSingleObject(done_ev, 3000);
                client = handler->client;
                hr = handler->result_hr;
            }
            if (async_op) async_op->Release();
            handler->Release();
            if (done_ev) CloseHandle(done_ev);
            if (client) {
                mix_fmt = &proc_fmt.Format;
                using_process_loopback = true;
            } else {
                log_warn("AudioCapture: Process loopback failed, falling back to system loopback");
            }
        }

        std::atomic<bool> device_changed{false};
        CaptureDeviceNotifier* notifier = nullptr;
        HANDLE audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        if (!client) {
            hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
            if (SUCCEEDED(hr) && enumerator) {
                const EDataFlow flow = (source_ == AudioCaptureSource::Microphone) ? eCapture : eRender;
                if (audio_event) {
                    notifier = new CaptureDeviceNotifier(flow, device_changed, audio_event);
                    enumerator->RegisterEndpointNotificationCallback(notifier);
                }
                hr = enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device);
            }
            if (SUCCEEDED(hr) && device) {
                hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
            }
            if (SUCCEEDED(hr) && client) {
                hr = client->GetMixFormat(&mix_fmt);
                owns_mix_fmt = SUCCEEDED(hr) && mix_fmt != nullptr;
            }
        }

        IAudioCaptureClient* cap = nullptr;
        bool using_exclusive = false;

        if (client && mix_fmt && audio_event) {
            bool initialized = false;
            // Exclusive mode is supported for Microphone capture (Loopback requires Shared mode in WASAPI)
            if (exclusive_mode_ && source_ == AudioCaptureSource::Microphone && device) {
                const std::array<WAVEFORMATEXTENSIBLE, 8> candidates = (t_bits == 24)
                    ? std::array<WAVEFORMATEXTENSIBLE, 8>{
                        make_stereo_pcm_fmt(t_rate, 32, 24),
                        make_stereo_pcm_fmt(t_rate, 24, 24),
                        make_stereo_float_fmt(t_rate),
                        make_stereo_pcm_fmt(t_rate, 16, 16),
                        make_mono_pcm_fmt(t_rate, 32, 24),
                        make_mono_pcm_fmt(t_rate, 24, 24),
                        make_mono_float_fmt(t_rate),
                        make_mono_pcm_fmt(t_rate, 16, 16)
                    }
                    : std::array<WAVEFORMATEXTENSIBLE, 8>{
                        make_stereo_pcm_fmt(t_rate, 16, 16),
                        make_stereo_pcm_fmt(t_rate, 32, 24),
                        make_stereo_pcm_fmt(t_rate, 24, 24),
                        make_stereo_float_fmt(t_rate),
                        make_mono_pcm_fmt(t_rate, 16, 16),
                        make_mono_pcm_fmt(t_rate, 32, 24),
                        make_mono_pcm_fmt(t_rate, 24, 24),
                        make_mono_float_fmt(t_rate)
                    };

                bool found_excl_fmt = false;
                for (const auto& cand : candidates) {
                    if (client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &cand.Format, nullptr) == S_OK) {
                        chosen_excl_fmt = cand;
                        found_excl_fmt = true;
                        break;
                    }
                }

                if (found_excl_fmt) {
                    REFERENCE_TIME def_period = 0, min_period = 0;
                    client->GetDevicePeriod(&def_period, &min_period);
                    REFERENCE_TIME req_period = (min_period > 0) ? min_period : (def_period > 0 ? def_period : 100000);
                    hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                            req_period, req_period, &chosen_excl_fmt.Format, nullptr);
                    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
                        UINT32 frames = 0;
                        client->GetBufferSize(&frames);
                        client->Release();
                        client = nullptr;
                        device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
                        if (client) {
                            const REFERENCE_TIME aligned_hns = static_cast<REFERENCE_TIME>(
                                (10000000.0 * frames / chosen_excl_fmt.Format.nSamplesPerSec) + 0.5);
                            hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                                    aligned_hns, aligned_hns, &chosen_excl_fmt.Format, nullptr);
                        }
                    }
                    if (SUCCEEDED(hr) && client) {
                        if (owns_mix_fmt && mix_fmt) { CoTaskMemFree(mix_fmt); owns_mix_fmt = false; }
                        mix_fmt = &chosen_excl_fmt.Format;
                        initialized = true;
                        using_exclusive = true;
                        log_info("AudioCapture: WASAPI Exclusive mode active (" +
                                 std::to_string(chosen_excl_fmt.Format.nSamplesPerSec) + " Hz, " +
                                 std::to_string(chosen_excl_fmt.Format.nChannels) + " ch, " +
                                 std::to_string(chosen_excl_fmt.Samples.wValidBitsPerSample) + "-bit)");
                    } else {
                        log_warn("AudioCapture: Exclusive Initialize failed, falling back to Shared mode");
                        if (client) { client->Release(); client = nullptr; }
                        device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
                    }
                } else {
                    log_warn("AudioCapture: Exclusive format unsupported by endpoint, falling back to Shared mode");
                }
            }

            if (!initialized && client && mix_fmt) {
                DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                              ((source_ == AudioCaptureSource::Microphone) ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK);
                if (using_process_loopback) {
                    flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
                }
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, mix_fmt, nullptr);
                if (FAILED(hr) && using_process_loopback) {
                    // Retry without AUTOCONVERTPCM / fallback to 48 kHz if driver rejects flag
                    const DWORD basic_flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_LOOPBACK;
                    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, basic_flags, 200000, 0, mix_fmt, nullptr);
                }
                initialized = SUCCEEDED(hr);
            }

            if (initialized && client) {
                client->SetEventHandle(audio_event);
                hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cap));
            }
            if (SUCCEEDED(hr) && cap) {
                hr = client->Start();
            }
        }

        bool need_reopen = false;
        if (SUCCEEDED(hr) && cap && mix_fmt) {
            actual_sample_rate_.store(t_rate, std::memory_order_release);

            const uint32_t channel_mask = (mix_fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
                ? reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mix_fmt)->dwChannelMask
                : 0u;
            const bool use_decim_2x = (mix_fmt->nSamplesPerSec == 96000 && t_rate == 48000);

            decimator.reset();
            resampler.reset();
            accum.clear();
            size_t accum_offset = 0;
            uint64_t last_pkt_us = qpc_now_us();
            uint32_t excl_timeouts = 0;

            auto drain_accum = [&]() {
                const uint32_t fus = frame_us_.load(std::memory_order_relaxed);
                const uint16_t chunk_frames = static_cast<uint16_t>((t_rate * fus) / 1'000'000ULL);
                const size_t chunk_samples = static_cast<size_t>(chunk_frames) * kAudioChannels;

                while (chunk_samples > 0 && (accum.size() - accum_offset) >= chunk_samples) {
                    if (on_frame_) {
                        on_frame_(accum.data() + accum_offset, chunk_frames);
                    }
                    accum_offset += chunk_samples;
                }
                if (accum_offset > 0) {
                    const size_t rem = accum.size() - accum_offset;
                    if (rem > 0) {
                        std::memmove(accum.data(), accum.data() + accum_offset, rem * sizeof(float));
                    }
                    accum.resize(rem);
                    accum_offset = 0;
                }
            };

            HANDLE waits[2] = {static_cast<HANDLE>(stop_event_), audio_event};

            while (running_.load(std::memory_order_acquire)) {
                const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 20);
                if (w == WAIT_OBJECT_0 || !running_.load(std::memory_order_acquire)) break;
                if (device_changed.load(std::memory_order_acquire)) {
                    need_reopen = true;
                    break;
                }
                if (using_exclusive) {
                    if (w == WAIT_TIMEOUT) {
                        if (++excl_timeouts >= 25) {
                            need_reopen = true;
                            break;
                        }
                        continue;
                    }
                    excl_timeouts = 0;
                }

                UINT32 packet_len = 0;
                const HRESULT next_hr = cap->GetNextPacketSize(&packet_len);
                if (next_hr == AUDCLNT_E_DEVICE_INVALIDATED || next_hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
                    need_reopen = true;
                    break;
                }

                bool got_packet = false;
                if (SUCCEEDED(next_hr)) {
                    while (packet_len > 0) {
                        BYTE* data = nullptr;
                        UINT32 frames = 0;
                        DWORD pkt_flags = 0;
                        const HRESULT gb_hr = cap->GetBuffer(&data, &frames, &pkt_flags, nullptr, nullptr);
                        if (gb_hr == AUDCLNT_E_DEVICE_INVALIDATED || gb_hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
                            need_reopen = true;
                            break;
                        }
                        if (FAILED(gb_hr)) {
                            break;
                        }
                        got_packet = true;
                        last_pkt_us = qpc_now_us();

                        if ((pkt_flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !data) {
                            if (use_decim_2x) {
                                tmp_stereo.assign(static_cast<size_t>(frames) * 2, 0.0f);
                                decimator.process(tmp_stereo.data(), frames, tmp_decim);
                                accum.insert(accum.end(), tmp_decim.begin(), tmp_decim.end());
                            } else {
                                resampler.process_silence(frames, mix_fmt->nSamplesPerSec, t_rate, accum);
                            }
                        } else {
                            unpack_raw_to_float(data, frames, mix_fmt, tmp_src);
                            downmix_to_stereo(tmp_src.data(), frames, mix_fmt->nChannels, channel_mask, tmp_stereo);
                            if (use_decim_2x) {
                                decimator.process(tmp_stereo.data(), frames, tmp_decim);
                                accum.insert(accum.end(), tmp_decim.begin(), tmp_decim.end());
                            } else {
                                resampler.process(tmp_stereo.data(), frames, mix_fmt->nSamplesPerSec, t_rate, accum);
                            }
                        }
                        cap->ReleaseBuffer(frames);
                        drain_accum();

                        if (FAILED(cap->GetNextPacketSize(&packet_len))) {
                            packet_len = 0;
                        }
                    }
                }
                if (need_reopen) break;

                // Keep loopback VAD & stream clock advancing when Windows suspends loopback delivery during silence
                if (!got_packet && source_ != AudioCaptureSource::Microphone) {
                    const uint64_t now_us = qpc_now_us();
                    const uint64_t fus = frame_us_.load(std::memory_order_relaxed);
                    const uint64_t min_step_us = std::max<uint64_t>(fus, 10000ULL);
                    if (now_us > last_pkt_us && (now_us - last_pkt_us) >= min_step_us) {
                        const uint64_t elapsed_us = std::min<uint64_t>(now_us - last_pkt_us, 40000ULL);
                        const size_t sil_frames = std::max<size_t>(
                            1, static_cast<size_t>((static_cast<uint64_t>(mix_fmt->nSamplesPerSec) * elapsed_us) / 1'000'000ULL));
                        if (use_decim_2x) {
                            tmp_stereo.assign(sil_frames * 2, 0.0f);
                            decimator.process(tmp_stereo.data(), sil_frames, tmp_decim);
                            accum.insert(accum.end(), tmp_decim.begin(), tmp_decim.end());
                        } else {
                            resampler.process_silence(sil_frames, mix_fmt->nSamplesPerSec, t_rate, accum);
                        }
                        last_pkt_us = now_us;
                        drain_accum();
                    }
                }
            }
            client->Stop();
        } else {
            log_warn("AudioCapture: no active audio endpoint available for capture");
            need_reopen = true;
        }

        if (notifier && enumerator) {
            enumerator->UnregisterEndpointNotificationCallback(notifier);
        }
        if (notifier) notifier->Release();
        if (audio_event) CloseHandle(audio_event);
        if (cap) cap->Release();
        if (owns_mix_fmt && mix_fmt) CoTaskMemFree(mix_fmt);
        if (client) client->Release();
        if (device) device->Release();
        if (enumerator) enumerator->Release();

        if (!running_.load(std::memory_order_acquire) || !need_reopen) {
            break;
        }
        log_info("AudioCapture: endpoint changed or invalidated -> reopening WASAPI capture");
        WaitForSingleObject(static_cast<HANDLE>(stop_event_), 250);
    }

    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    CoUninitialize();
}

} // namespace desklink
