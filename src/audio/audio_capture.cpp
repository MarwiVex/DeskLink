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

WAVEFORMATEXTENSIBLE make_stereo_48k_float() {
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = 2;
    wf.Format.nSamplesPerSec = kAudioSampleRate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = 8;
    wf.Format.nAvgBytesPerSec = kAudioSampleRate * 8;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return wf;
}

void convert_to_stereo_48k(const uint8_t* src_bytes,
                           UINT32 num_frames,
                           const WAVEFORMATEX* fmt,
                           std::vector<float>& out_stereo_48k) {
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
        } else if (fmt->wBitsPerSample == 16) {
            const int16_t* s = reinterpret_cast<const int16_t*>(src_bytes) + i * ch;
            l = static_cast<float>(s[0]) / 32768.0f;
            r = (ch >= 2) ? (static_cast<float>(s[1]) / 32768.0f) : l;
        }
        tmp_stereo[i * 2] = l;
        tmp_stereo[i * 2 + 1] = r;
    }

    if (fmt->nSamplesPerSec == kAudioSampleRate) {
        out_stereo_48k.insert(out_stereo_48k.end(), tmp_stereo.begin(), tmp_stereo.end());
        return;
    }

    const double ratio = static_cast<double>(fmt->nSamplesPerSec) / static_cast<double>(kAudioSampleRate);
    const size_t out_frames = static_cast<size_t>(std::floor(static_cast<double>(num_frames) / ratio));
    const size_t old_sz = out_stereo_48k.size();
    out_stereo_48k.resize(old_sz + out_frames * 2);
    for (size_t i = 0; i < out_frames; ++i) {
        const double src_pos = static_cast<double>(i) * ratio;
        const size_t idx0 = std::min<size_t>(static_cast<size_t>(src_pos), num_frames - 1);
        const size_t idx1 = std::min<size_t>(idx0 + 1, num_frames - 1);
        const float frac = static_cast<float>(src_pos - static_cast<double>(idx0));
        out_stereo_48k[old_sz + i * 2] = tmp_stereo[idx0 * 2] + (tmp_stereo[idx1 * 2] - tmp_stereo[idx0 * 2]) * frac;
        out_stereo_48k[old_sz + i * 2 + 1] = tmp_stereo[idx0 * 2 + 1] + (tmp_stereo[idx1 * 2 + 1] - tmp_stereo[idx0 * 2 + 1]) * frac;
    }
}
} // namespace

AudioCapture::~AudioCapture() {
    stop();
}

bool AudioCapture::start(AudioCaptureSource source,
                         uint32_t target_pid,
                         bool exclude_pid,
                         uint32_t frame_us,
                         AudioCapturedCallback on_frame) {
    stop();
    source_ = source;
    target_pid_ = target_pid;
    exclude_pid_ = exclude_pid;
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

    IAudioClient* client = nullptr;
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    WAVEFORMATEX* mix_fmt = nullptr;
    WAVEFORMATEXTENSIBLE proc_fmt = make_stereo_48k_float();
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
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                            ((source_ == AudioCaptureSource::Microphone) ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK);
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, mix_fmt, nullptr);
        if (SUCCEEDED(hr)) {
            client->SetEventHandle(audio_event);
            hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cap));
        }
        if (SUCCEEDED(hr) && cap) {
            hr = client->Start();
        }
    }

    if (SUCCEEDED(hr) && cap && mix_fmt) {
        std::vector<float> accum;
        accum.reserve(4096);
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
                    // Skip silent frames when nothing is playing (saves bandwidth & CPU)
                } else {
                    convert_to_stereo_48k(data, frames, mix_fmt, accum);
                }
                cap->ReleaseBuffer(frames);

                const uint32_t fus = frame_us_.load(std::memory_order_relaxed);
                const uint16_t chunk_frames = static_cast<uint16_t>((kAudioSampleRate * fus) / 1'000'000ULL);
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
