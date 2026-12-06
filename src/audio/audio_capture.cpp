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
#include <audioclientactivationparams.h>
#include <avrt.h>

#include "audio/audio_capture.h"
#include "audio/audio_codec.h"
#include "common/logger.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace desklink {

namespace {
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

void convert_to_stereo_target(const uint8_t* src_bytes,
                              UINT32 num_frames,
                              const WAVEFORMATEX* fmt,
                              uint32_t target_rate,
                              std::vector<float>& out_stereo) {
    if (num_frames == 0 || !fmt) return;
    const uint16_t ch = std::max<uint16_t>(1, fmt->nChannels);
    const bool is_float = (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                          (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                           reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);

    std::vector<float> tmp_stereo(num_frames * 2);
    for (UINT32 i = 0; i < num_frames; ++i) {
        float l = 0.0f, r = 0.0f;
        if (is_float && fmt->wBitsPerSample == 32) {
            const float* f = reinterpret_cast<const float*>(src_bytes) + i * ch;
            l = f[0];
            r = (ch >= 2) ? f[1] : f[0];
        } else if (!is_float && fmt->wBitsPerSample == 32) {
            // 24-in-32 or 32-bit PCM
            const int32_t* s = reinterpret_cast<const int32_t*>(src_bytes) + i * ch;
            l = static_cast<float>(static_cast<double>(s[0]) / 2147483648.0);
            r = (ch >= 2) ? static_cast<float>(static_cast<double>(s[1]) / 2147483648.0) : l;
        } else if (!is_float && fmt->wBitsPerSample == 24) {
            const uint8_t* b = src_bytes + i * ch * 3;
            auto read24 = [](const uint8_t* p) -> float {
                int32_t v = static_cast<int32_t>(p[0]) | (static_cast<int32_t>(p[1]) << 8) | (static_cast<int32_t>(p[2]) << 16);
                if (v & 0x800000) v |= static_cast<int32_t>(0xFF000000);
                return static_cast<float>(static_cast<double>(v) / 8388608.0);
            };
            l = read24(b);
            r = (ch >= 2) ? read24(b + 3) : l;
        } else if (fmt->wBitsPerSample == 16) {
            const int16_t* s = reinterpret_cast<const int16_t*>(src_bytes) + i * ch;
            l = static_cast<float>(s[0]) / 32768.0f;
            r = (ch >= 2) ? (static_cast<float>(s[1]) / 32768.0f) : l;
        }
        tmp_stereo[i * 2] = l;
        tmp_stereo[i * 2 + 1] = r;
    }

    if (fmt->nSamplesPerSec == target_rate) {
        out_stereo.insert(out_stereo.end(), tmp_stereo.begin(), tmp_stereo.end());
        return;
    }

    const double ratio = static_cast<double>(fmt->nSamplesPerSec) / static_cast<double>(target_rate);
    const size_t out_frames = static_cast<size_t>(std::floor(static_cast<double>(num_frames) / ratio));
    const size_t old_sz = out_stereo.size();
    out_stereo.resize(old_sz + out_frames * 2);
    for (size_t i = 0; i < out_frames; ++i) {
        const double src_pos = static_cast<double>(i) * ratio;
        const size_t idx0 = std::min<size_t>(static_cast<size_t>(src_pos), num_frames - 1);
        const size_t idx1 = std::min<size_t>(idx0 + 1, num_frames - 1);
        const float frac = static_cast<float>(src_pos - static_cast<double>(idx0));
        out_stereo[old_sz + i * 2] = tmp_stereo[idx0 * 2] + (tmp_stereo[idx1 * 2] - tmp_stereo[idx0 * 2]) * frac;
        out_stereo[old_sz + i * 2 + 1] = tmp_stereo[idx0 * 2 + 1] + (tmp_stereo[idx1 * 2 + 1] - tmp_stereo[idx0 * 2 + 1]) * frac;
    }
}
} // namespace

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
    target_sample_rate_.store(target_sample_rate == 96000 ? 96000 : 48000, std::memory_order_relaxed);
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

    DWORD task_idx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

    const uint32_t t_rate = target_sample_rate_.load(std::memory_order_relaxed);
    const uint8_t t_bits = target_bit_depth_.load(std::memory_order_relaxed);

    IAudioClient* client = nullptr;
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    WAVEFORMATEX* mix_fmt = nullptr;
    WAVEFORMATEXTENSIBLE proc_fmt = make_stereo_float_fmt(t_rate);
    WAVEFORMATEXTENSIBLE excl_fmt = make_stereo_pcm_fmt(t_rate, t_bits == 24 ? 32 : 16, t_bits == 24 ? 24 : 16);
    bool owns_mix_fmt = false;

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
        } else {
            log_warn("AudioCapture: Process loopback failed, falling back to system loopback");
        }
    }

    if (!client) {
        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                              __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
        if (SUCCEEDED(hr) && enumerator) {
            const EDataFlow flow = (source_ == AudioCaptureSource::Microphone) ? eCapture : eRender;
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
    HANDLE audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    if (client && mix_fmt && audio_event) {
        bool initialized = false;
        // Exclusive mode is supported for Microphone capture (Loopback requires Shared mode in WASAPI)
        if (exclusive_mode_ && source_ == AudioCaptureSource::Microphone && device) {
            REFERENCE_TIME def_period = 0, min_period = 0;
            client->GetDevicePeriod(&def_period, &min_period);
            if (def_period == 0) def_period = 100000;
            hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                    def_period, def_period, &excl_fmt.Format, nullptr);
            if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
                UINT32 frames = 0;
                client->GetBufferSize(&frames);
                client->Release();
                client = nullptr;
                device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
                if (client) {
                    const REFERENCE_TIME aligned_hns = static_cast<REFERENCE_TIME>(
                        (10000000.0 * frames / excl_fmt.Format.nSamplesPerSec) + 0.5);
                    hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                            aligned_hns, aligned_hns, &excl_fmt.Format, nullptr);
                }
            }
            if (SUCCEEDED(hr) && client) {
                if (owns_mix_fmt && mix_fmt) { CoTaskMemFree(mix_fmt); owns_mix_fmt = false; }
                mix_fmt = &excl_fmt.Format;
                initialized = true;
                log_info("AudioCapture: WASAPI Exclusive mode active");
            } else {
                log_warn("AudioCapture: Exclusive mode unsupported by endpoint, falling back to Shared mode");
                if (client) { client->Release(); client = nullptr; }
                device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
            }
        }

        if (!initialized && client && mix_fmt) {
            const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                ((source_ == AudioCaptureSource::Microphone) ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK);
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, mix_fmt, nullptr);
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

    if (SUCCEEDED(hr) && cap && mix_fmt) {
        std::vector<float> accum;
        accum.reserve(8192);
        HANDLE waits[2] = {static_cast<HANDLE>(stop_event_), audio_event};

        while (running_.load(std::memory_order_acquire)) {
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 20);
            if (w == WAIT_OBJECT_0 || !running_.load(std::memory_order_acquire)) break;

            UINT32 packet_len = 0;
            while (SUCCEEDED(cap->GetNextPacketSize(&packet_len)) && packet_len > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD pkt_flags = 0;
                if (FAILED(cap->GetBuffer(&data, &frames, &pkt_flags, nullptr, nullptr))) {
                    break;
                }

                if ((pkt_flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !data) {
                    // Emit zero frames so VAD/DTX handles hold window & comfort noise cleanly
                    accum.insert(accum.end(), static_cast<size_t>(frames) * kAudioChannels, 0.0f);
                } else {
                    convert_to_stereo_target(data, frames, mix_fmt, t_rate, accum);
                }
                cap->ReleaseBuffer(frames);

                const uint32_t fus = frame_us_.load(std::memory_order_relaxed);
                const uint16_t chunk_frames = static_cast<uint16_t>((t_rate * fus) / 1'000'000ULL);
                const size_t chunk_samples = static_cast<size_t>(chunk_frames) * kAudioChannels;

                while (accum.size() >= chunk_samples && chunk_samples > 0) {
                    if (on_frame_) {
                        on_frame_(accum.data(), chunk_frames);
                    }
                    accum.erase(accum.begin(), accum.begin() + static_cast<std::ptrdiff_t>(chunk_samples));
                }
            }
        }
        client->Stop();
    } else {
        log_warn("AudioCapture: no active audio endpoint available for capture");
    }

    if (audio_event) CloseHandle(audio_event);
    if (cap) cap->Release();
    if (owns_mix_fmt && mix_fmt) CoTaskMemFree(mix_fmt);
    if (client) client->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    CoUninitialize();
}

} // namespace desklink
