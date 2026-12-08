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
#include <avrt.h>
#include <mmsystem.h>
#include <functiondiscoverykeys_devpkey.h>

#include "audio/audio_playback.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>

namespace desklink {

namespace {
bool is_virtual_audio_name(const std::string& name) {
    std::string low = name;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return low.find("cable") != std::string::npos ||
           low.find("vb-audio") != std::string::npos ||
           low.find("virtual") != std::string::npos ||
           low.find("voicemeeter") != std::string::npos;
}

WAVEFORMATEXTENSIBLE make_render_pcm_fmt(uint32_t sample_rate, uint16_t container_bits, uint16_t valid_bits) {
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = 2;
    wf.Format.nSamplesPerSec = sample_rate;
    wf.Format.wBitsPerSample = container_bits;
    wf.Format.nBlockAlign = static_cast<WORD>(2 * (container_bits / 8));
    wf.Format.nAvgBytesPerSec = sample_rate * wf.Format.nBlockAlign;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = valid_bits;
    wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    return wf;
}

WAVEFORMATEXTENSIBLE make_render_float_fmt(uint32_t sample_rate) {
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

struct PlaybackTimePeriodGuard {
    bool active = false;
    explicit PlaybackTimePeriodGuard(UINT ms) : period_(ms) {
        active = (timeBeginPeriod(ms) == TIMERR_NOERROR);
    }
    ~PlaybackTimePeriodGuard() {
        if (active) timeEndPeriod(period_);
    }
    UINT period_ = 1;
};

class PlaybackDeviceNotifier final : public IMMNotificationClient {
public:
    PlaybackDeviceNotifier(std::atomic<bool>& flag, HANDLE wake_event)
        : flag_(flag), wake_event_(wake_event) {}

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
        if (flow == eRender && role == eConsole) {
            flag_.store(true, std::memory_order_release);
            if (wake_event_) SetEvent(wake_event_);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    ~PlaybackDeviceNotifier() = default;
    volatile LONG ref_ = 1;
    std::atomic<bool>& flag_;
    HANDLE wake_event_;
};
} // namespace

float AudioPlayback::soft_clip(float x) noexcept {
    constexpr float kKnee = 0.95f;
    constexpr float kInvRem = 1.0f / (1.0f - kKnee);
    const float ax = std::abs(x);
    if (ax <= kKnee) return x;
    return std::copysign(kKnee + (1.0f - kKnee) * std::tanh((ax - kKnee) * kInvRem), x);
}

AudioPlayback::~AudioPlayback() {
    stop();
}

std::vector<AudioDeviceItem> AudioPlayback::enumerate_render_devices() {
    std::vector<AudioDeviceItem> list;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    IMMDeviceEnumerator* enumerator = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))) && enumerator) {
        std::wstring def_id;
        IMMDevice* def_dev = nullptr;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &def_dev)) && def_dev) {
            LPWSTR id_w = nullptr;
            if (SUCCEEDED(def_dev->GetId(&id_w)) && id_w) {
                def_id = id_w;
                CoTaskMemFree(id_w);
            }
            def_dev->Release();
        }

        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT count = 0;
            col->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* dev = nullptr;
                if (SUCCEEDED(col->Item(i, &dev)) && dev) {
                    AudioDeviceItem item;
                    LPWSTR id_w = nullptr;
                    if (SUCCEEDED(dev->GetId(&id_w)) && id_w) {
                        item.id = wide_to_utf8(id_w);
                        item.is_default = (def_id == id_w);
                        CoTaskMemFree(id_w);
                    }
                    IPropertyStore* props = nullptr;
                    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
                        PROPVARIANT var;
                        PropVariantInit(&var);
                        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &var)) && var.vt == VT_LPWSTR && var.pwszVal) {
                            item.name = wide_to_utf8(var.pwszVal);
                            item.is_virtual_cable = is_virtual_audio_name(item.name);
                        }
                        PropVariantClear(&var);
                        props->Release();
                    }
                    list.push_back(std::move(item));
                    dev->Release();
                }
            }
            col->Release();
        }
        enumerator->Release();
    }

    if (SUCCEEDED(co)) CoUninitialize();
    return list;
}

bool AudioPlayback::start(const std::string& device_id,
                          uint32_t sample_rate,
                          uint8_t bit_depth,
                          bool exclusive_mode) {
    stop();
    device_id_ = device_id;
    target_sample_rate_ = (sample_rate == 96000) ? 96000 : 48000;
    target_bit_depth_ = (bit_depth == 24) ? 24 : 16;
    exclusive_mode_ = exclusive_mode;

    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&AudioPlayback::playback_thread_proc, this);
    return true;
}

void AudioPlayback::stop() {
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

void AudioPlayback::set_initial_jitter_ms(uint32_t ms) {
    initial_jitter_ms_.store(ms, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(channels_mutex_);
    for (auto& [id, ch] : channels_) {
        ch->jitter.set_target_ms(ms);
    }
}

void AudioPlayback::set_auto_ducking(bool enabled, float factor) {
    auto_ducking_.store(enabled, std::memory_order_relaxed);
    ducking_factor_.store(std::clamp(factor, 0.0f, 1.0f), std::memory_order_relaxed);
}

void AudioPlayback::set_focused_peer(const PeerId& peer_id) {
    std::lock_guard<std::mutex> lock(focus_mutex_);
    focused_peer_ = peer_id;
}

std::shared_ptr<AudioPlayback::PeerChannel> AudioPlayback::get_or_create_channel(
    const PeerId& peer_id, uint8_t stream_id, uint32_t stream_rate) {
    std::lock_guard<std::mutex> lock(channels_mutex_);
    const ChannelKey key{peer_id, stream_id};
    PeerMixConfig mix_cfg{};
    if (auto mit = peer_mix_.find(peer_id); mit != peer_mix_.end()) {
        mix_cfg = mit->second;
    }
    auto it = channels_.find(key);
    if (it != channels_.end()) {
        if (it->second->rate == stream_rate) {
            return it->second;
        }
        auto ch = std::make_shared<PeerChannel>(
            stream_rate, initial_jitter_ms_.load(std::memory_order_relaxed),
            it->second->gain.load(std::memory_order_relaxed),
            it->second->muted.load(std::memory_order_relaxed));
        channels_[key] = ch;
        return ch;
    }
    auto ch = std::make_shared<PeerChannel>(
        stream_rate, initial_jitter_ms_.load(std::memory_order_relaxed),
        mix_cfg.gain, mix_cfg.muted);
    channels_[key] = ch;
    return ch;
}

void AudioPlayback::set_peer_mix(const PeerId& peer_id, float gain, bool muted) {
    const float clamped_gain = std::clamp(gain, 0.0f, 2.0f);
    std::lock_guard<std::mutex> lock(channels_mutex_);
    peer_mix_[peer_id] = PeerMixConfig{clamped_gain, muted};
    for (auto& [key, ch] : channels_) {
        if (key.first == peer_id) {
            ch->gain.store(clamped_gain, std::memory_order_relaxed);
            ch->muted.store(muted, std::memory_order_relaxed);
        }
    }
}

void AudioPlayback::push_peer_pcm(const PeerId& peer_id, const float* interleaved_stereo,
                                  size_t frames_per_ch, uint32_t stream_sample_rate) {
    push_peer_pcm(peer_id, 0, interleaved_stereo, frames_per_ch, stream_sample_rate);
}

void AudioPlayback::push_peer_pcm(const PeerId& peer_id, uint8_t stream_id, const float* interleaved_stereo,
                                  size_t frames_per_ch, uint32_t stream_sample_rate) {
    const uint32_t rate = (stream_sample_rate == 96000) ? 96000 : 48000;
    auto ch = get_or_create_channel(peer_id, stream_id, rate);
    ch->jitter.push_frame(interleaved_stereo, frames_per_ch);
}

void AudioPlayback::notify_peer_dtx_pause(const PeerId& peer_id, uint8_t stream_id) {
    std::shared_ptr<PeerChannel> ch;
    {
        std::lock_guard<std::mutex> lock(channels_mutex_);
        auto it = channels_.find(ChannelKey{peer_id, stream_id});
        if (it != channels_.end()) {
            ch = it->second;
        }
    }
    if (ch) {
        ch->jitter.notify_dtx_pause();
    }
}

void AudioPlayback::remove_peer(const PeerId& peer_id) {
    std::lock_guard<std::mutex> lock(channels_mutex_);
    for (auto it = channels_.begin(); it != channels_.end();) {
        if (it->first.first == peer_id) {
            it = channels_.erase(it);
        } else {
            ++it;
        }
    }
}

PeerAudioPlaybackStats AudioPlayback::get_peer_stats(const PeerId& peer_id) const {
    PeerAudioPlaybackStats stats;
    stats.wasapi_period_ms = wasapi_period_ms_.load(std::memory_order_relaxed);
    std::shared_ptr<PeerChannel> ch0;
    std::shared_ptr<PeerChannel> ch1;
    {
        std::lock_guard<std::mutex> lock(channels_mutex_);
        if (auto it0 = channels_.find(ChannelKey{peer_id, uint8_t{0}}); it0 != channels_.end()) {
            ch0 = it0->second;
        }
        if (auto it1 = channels_.find(ChannelKey{peer_id, uint8_t{1}}); it1 != channels_.end()) {
            ch1 = it1->second;
        }
    }
    if (ch0) {
        stats.vu_left = ch0->vu_l.load(std::memory_order_relaxed);
        stats.vu_right = ch0->vu_r.load(std::memory_order_relaxed);
        stats.jitter_depth_ms = ch0->jitter.current_depth_ms();
        stats.underruns = ch0->jitter.underruns();
    }
    if (ch1) {
        stats.vu_left = std::max(stats.vu_left, ch1->vu_l.load(std::memory_order_relaxed));
        stats.vu_right = std::max(stats.vu_right, ch1->vu_r.load(std::memory_order_relaxed));
        if (!ch0) {
            stats.jitter_depth_ms = ch1->jitter.current_depth_ms();
        }
        stats.underruns += ch1->jitter.underruns();
    }
    return stats;
}

void AudioPlayback::playback_thread_proc() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    PlaybackTimePeriodGuard timer_res(1);

    DWORD task_idx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

    std::vector<float> mix_buf;
    std::vector<float> ch_buf;
    std::vector<float> decim_buf;
    std::vector<float> resampled_buf;
    std::vector<std::pair<ChannelKey, std::shared_ptr<PeerChannel>>> snapshot;
    mix_buf.reserve(8192);
    ch_buf.reserve(8192);
    decim_buf.reserve(8192);
    resampled_buf.reserve(8192);
    snapshot.reserve(16);

    while (running_.load(std::memory_order_acquire)) {
        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* device = nullptr;
        IAudioClient* client = nullptr;
        IAudioRenderClient* render = nullptr;
        WAVEFORMATEX* mix_fmt = nullptr;
        WAVEFORMATEXTENSIBLE chosen_excl_fmt{};
        bool owns_mix_fmt = false;

        std::atomic<bool> device_changed{false};
        PlaybackDeviceNotifier* notifier = nullptr;
        HANDLE audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
        if (SUCCEEDED(hr) && enumerator) {
            if (device_id_.empty() && audio_event) {
                notifier = new PlaybackDeviceNotifier(device_changed, audio_event);
                enumerator->RegisterEndpointNotificationCallback(notifier);
            }
            if (!device_id_.empty()) {
                const std::wstring wid = utf8_to_wide(device_id_);
                hr = enumerator->GetDevice(wid.c_str(), &device);
            }
            if (!device) {
                hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
            }
        }
        if (SUCCEEDED(hr) && device) {
            hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
        }
        if (SUCCEEDED(hr) && client) {
            hr = client->GetMixFormat(&mix_fmt);
            owns_mix_fmt = SUCCEEDED(hr) && mix_fmt != nullptr;
        }

        UINT32 buffer_frames = 0;
        bool using_exclusive = false;
        double active_period_ms = 10.0;

        if (SUCCEEDED(hr) && client && mix_fmt && audio_event) {
            bool initialized = false;
            if (exclusive_mode_ && device) {
                const std::array<WAVEFORMATEXTENSIBLE, 4> candidates = (target_bit_depth_ == 24)
                    ? std::array<WAVEFORMATEXTENSIBLE, 4>{
                        make_render_pcm_fmt(target_sample_rate_, 32, 24),
                        make_render_pcm_fmt(target_sample_rate_, 24, 24),
                        make_render_float_fmt(target_sample_rate_),
                        make_render_pcm_fmt(target_sample_rate_, 16, 16)
                    }
                    : std::array<WAVEFORMATEXTENSIBLE, 4>{
                        make_render_pcm_fmt(target_sample_rate_, 16, 16),
                        make_render_pcm_fmt(target_sample_rate_, 32, 24),
                        make_render_pcm_fmt(target_sample_rate_, 24, 24),
                        make_render_float_fmt(target_sample_rate_)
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
                        log_info("AudioPlayback: WASAPI Exclusive mode active (" +
                                 std::to_string(chosen_excl_fmt.Format.nSamplesPerSec) + " Hz, " +
                                 std::to_string(chosen_excl_fmt.Samples.wValidBitsPerSample) + "-bit)");
                    } else {
                        log_warn("AudioPlayback: Exclusive Initialize failed, falling back to Shared mode");
                        if (client) { client->Release(); client = nullptr; }
                        device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
                    }
                } else {
                    log_warn("AudioPlayback: Exclusive format unsupported by endpoint, falling back to Shared mode");
                }
            }

#ifdef __IAudioClient3_INTERFACE_DEFINED__
            if (!initialized && device) {
                IAudioClient3* client3 = nullptr;
                if (SUCCEEDED(device->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr,
                                               reinterpret_cast<void**>(&client3))) && client3) {
                    UINT32 def_p = 0, fund_p = 0, min_p = 0, max_p = 0;
                    if (SUCCEEDED(client3->GetSharedModeEnginePeriod(mix_fmt, &def_p, &fund_p, &min_p, &max_p)) &&
                        min_p > 0 && mix_fmt->nSamplesPerSec > 0) {
                        const HRESULT hr3 = client3->InitializeSharedAudioStream(
                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK, min_p, mix_fmt, nullptr);
                        if (SUCCEEDED(hr3)) {
                            if (client) client->Release();
                            client = client3;
                            initialized = true;
                            active_period_ms = (static_cast<double>(min_p) * 1000.0) / static_cast<double>(mix_fmt->nSamplesPerSec);
                            wasapi_period_ms_.store(active_period_ms, std::memory_order_relaxed);
                            log_info("AudioPlayback: IAudioClient3 low-latency Shared period = " +
                                     std::to_string(active_period_ms) + " ms");
                        } else {
                            client3->Release();
                        }
                    } else {
                        client3->Release();
                    }
                }
            }
#endif

            if (!initialized && client && mix_fmt) {
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                        200000, 0, mix_fmt, nullptr);
                initialized = SUCCEEDED(hr);
            }

            if (initialized && client) {
                if (using_exclusive || active_period_ms == 10.0) {
                    REFERENCE_TIME def_p = 0, min_p = 0;
                    if (SUCCEEDED(client->GetDevicePeriod(&def_p, &min_p))) {
                        const REFERENCE_TIME chosen = using_exclusive ? min_p : def_p;
                        if (chosen > 0) {
                            wasapi_period_ms_.store(static_cast<double>(chosen) / 10000.0, std::memory_order_relaxed);
                        }
                    }
                }
                client->SetEventHandle(audio_event);
                client->GetBufferSize(&buffer_frames);
                hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));
            }
            if (SUCCEEDED(hr) && render && using_exclusive && buffer_frames > 0) {
                BYTE* pre_ptr = nullptr;
                if (SUCCEEDED(render->GetBuffer(buffer_frames, &pre_ptr)) && pre_ptr) {
                    render->ReleaseBuffer(buffer_frames, AUDCLNT_BUFFERFLAGS_SILENT);
                }
            }
            if (SUCCEEDED(hr) && render) {
                hr = client->Start();
            }
        }

        bool need_reopen = false;
        if (SUCCEEDED(hr) && render && mix_fmt) {
            const uint16_t out_ch = std::max<uint16_t>(1, mix_fmt->nChannels);
            const bool is_ext = (mix_fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE);
            const bool out_float = (mix_fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                                   (is_ext && reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mix_fmt)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
            const uint16_t valid_bits = is_ext
                ? std::clamp<uint16_t>(reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mix_fmt)->Samples.wValidBitsPerSample, 1, 32)
                : mix_fmt->wBitsPerSample;

            HANDLE waits[2] = {static_cast<HANDLE>(stop_event_), audio_event};
            uint32_t excl_timeouts = 0;

            while (running_.load(std::memory_order_acquire)) {
                const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 25);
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

                UINT32 padding = 0;
                if (!using_exclusive) {
                    const HRESULT pad_hr = client->GetCurrentPadding(&padding);
                    if (pad_hr == AUDCLNT_E_DEVICE_INVALIDATED || pad_hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
                        need_reopen = true;
                        break;
                    }
                    if (FAILED(pad_hr)) continue;
                }
                const UINT32 avail = using_exclusive
                    ? buffer_frames
                    : ((buffer_frames > padding) ? (buffer_frames - padding) : 0);
                if (avail == 0) continue;

                BYTE* out_ptr = nullptr;
                const HRESULT gb_hr = render->GetBuffer(avail, &out_ptr);
                if (gb_hr == AUDCLNT_E_DEVICE_INVALIDATED || gb_hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
                    need_reopen = true;
                    break;
                }
                if (FAILED(gb_hr) || !out_ptr) continue;

                mix_buf.assign(static_cast<size_t>(avail) * 2, 0.0f);

                snapshot.clear();
                {
                    std::lock_guard<std::mutex> lock(channels_mutex_);
                    for (const auto& [key, ch] : channels_) {
                        snapshot.emplace_back(key, ch);
                    }
                }

                PeerId focus;
                {
                    std::lock_guard<std::mutex> fl(focus_mutex_);
                    focus = focused_peer_;
                }
                const bool duck = auto_ducking_.load(std::memory_order_relaxed);
                const float duck_f = ducking_factor_.load(std::memory_order_relaxed);

                for (auto& [key, ch] : snapshot) {
                    const uint32_t out_rate = mix_fmt->nSamplesPerSec;
                    const float* src_ptr = nullptr;
                    size_t popped = 0;
                    size_t expected_pop = avail;

                    if (ch->rate == out_rate) {
                        ch_buf.resize(static_cast<size_t>(avail) * 2);
                        popped = ch->jitter.pop_frames(ch_buf.data(), avail);
                        if (popped == 0 && !ch->jitter.is_started()) {
                            ch->vu_l.store(ch->vu_l.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                            ch->vu_r.store(ch->vu_r.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                            continue;
                        }
                        src_ptr = ch_buf.data();
                    } else if (ch->rate == 96000 && out_rate <= 48000) {
                        const size_t needed_48 = (out_rate == 48000)
                            ? avail
                            : ch->resampler.required_input_frames(avail, 48000, out_rate);
                        const size_t needed_96 = needed_48 * 2;
                        expected_pop = needed_96;
                        if (needed_96 > 0) {
                            ch_buf.resize(needed_96 * 2);
                            popped = ch->jitter.pop_frames(ch_buf.data(), needed_96);
                            if (popped == 0 && !ch->jitter.is_started()) {
                                ch->vu_l.store(ch->vu_l.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                                ch->vu_r.store(ch->vu_r.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                                continue;
                            }
                            ch->decimator.process(ch_buf.data(), needed_96, decim_buf);
                        } else if (!ch->jitter.is_started()) {
                            ch->vu_l.store(ch->vu_l.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                            ch->vu_r.store(ch->vu_r.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                            continue;
                        } else {
                            decim_buf.clear();
                        }

                        if (out_rate == 48000) {
                            if (decim_buf.size() < static_cast<size_t>(avail) * 2) {
                                decim_buf.resize(static_cast<size_t>(avail) * 2, 0.0f);
                            }
                            src_ptr = decim_buf.data();
                        } else {
                            resampled_buf.clear();
                            ch->resampler.process(decim_buf.data(), decim_buf.size() / 2, 48000, out_rate, resampled_buf, avail);
                            if (resampled_buf.size() < static_cast<size_t>(avail) * 2) {
                                resampled_buf.resize(static_cast<size_t>(avail) * 2, 0.0f);
                            }
                            src_ptr = resampled_buf.data();
                        }
                    } else {
                        const size_t needed = ch->resampler.required_input_frames(avail, ch->rate, out_rate);
                        expected_pop = needed;
                        if (needed > 0) {
                            ch_buf.resize(needed * 2);
                            popped = ch->jitter.pop_frames(ch_buf.data(), needed);
                            if (popped == 0 && !ch->jitter.is_started()) {
                                ch->vu_l.store(ch->vu_l.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                                ch->vu_r.store(ch->vu_r.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                                continue;
                            }
                        } else if (!ch->jitter.is_started()) {
                            ch->vu_l.store(ch->vu_l.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                            ch->vu_r.store(ch->vu_r.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                            continue;
                        }
                        resampled_buf.clear();
                        ch->resampler.process(ch_buf.data(), needed, ch->rate, out_rate, resampled_buf, avail);
                        if (resampled_buf.size() < static_cast<size_t>(avail) * 2) {
                            resampled_buf.resize(static_cast<size_t>(avail) * 2, 0.0f);
                        }
                        src_ptr = resampled_buf.data();
                    }

                    float target_gain = ch->muted.load(std::memory_order_relaxed)
                        ? 0.0f
                        : ch->gain.load(std::memory_order_relaxed);
                    if (duck && !focus.empty() && key.first != focus) {
                        target_gain *= duck_f;
                    }

                    float g = ch->smoothed_gain;
                    float peak_l = 0.0f, peak_r = 0.0f;
                    for (UINT32 i = 0; i < avail; ++i) {
                        g += (target_gain - g) * 0.004f;
                        const float sl = src_ptr[i * 2] * g;
                        const float sr = src_ptr[i * 2 + 1] * g;
                        mix_buf[i * 2] += sl;
                        mix_buf[i * 2 + 1] += sr;
                        peak_l = std::max(peak_l, std::abs(sl));
                        peak_r = std::max(peak_r, std::abs(sr));
                    }
                    ch->smoothed_gain = g;

                    if (popped == 0 && expected_pop > 0) {
                        ch->vu_l.store(ch->vu_l.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                        ch->vu_r.store(ch->vu_r.load(std::memory_order_relaxed) * 0.85f, std::memory_order_relaxed);
                    } else {
                        ch->vu_l.store(ch->vu_l.load(std::memory_order_relaxed) * 0.6f + std::clamp(peak_l, 0.0f, 1.0f) * 0.4f,
                                       std::memory_order_relaxed);
                        ch->vu_r.store(ch->vu_r.load(std::memory_order_relaxed) * 0.6f + std::clamp(peak_r, 0.0f, 1.0f) * 0.4f,
                                       std::memory_order_relaxed);
                    }
                }

                for (UINT32 i = 0; i < avail; ++i) {
                    const float l = std::clamp(soft_clip(mix_buf[i * 2]), -1.0f, 1.0f);
                    const float r = std::clamp(soft_clip(mix_buf[i * 2 + 1]), -1.0f, 1.0f);

                    if (out_float && mix_fmt->wBitsPerSample == 32) {
                        float* dst = reinterpret_cast<float*>(out_ptr) + static_cast<size_t>(i) * out_ch;
                        dst[0] = l;
                        if (out_ch >= 2) dst[1] = r;
                        for (UINT16 c = 2; c < out_ch; ++c) dst[c] = 0.0f;
                    } else if (!out_float && mix_fmt->wBitsPerSample == 32) {
                        int32_t* dst = reinterpret_cast<int32_t*>(out_ptr) + static_cast<size_t>(i) * out_ch;
                        const uint16_t vb = std::clamp<uint16_t>(valid_bits, 16, 32);
                        const int64_t max_pos = (1LL << (vb - 1)) - 1;
                        const int64_t min_neg = -(1LL << (vb - 1));
                        const uint16_t shift = static_cast<uint16_t>(32 - vb);
                        auto pack32 = [&](float s) -> int32_t {
                            const int64_t q = std::clamp<int64_t>(
                                std::llround(static_cast<double>(s) * static_cast<double>(max_pos)), min_neg, max_pos);
                            return static_cast<int32_t>(static_cast<uint32_t>(static_cast<int32_t>(q)) << shift);
                        };
                        dst[0] = pack32(l);
                        if (out_ch >= 2) dst[1] = pack32(r);
                        for (UINT16 c = 2; c < out_ch; ++c) dst[c] = 0;
                    } else if (!out_float && mix_fmt->wBitsPerSample == 24) {
                        uint8_t* dst = out_ptr + static_cast<size_t>(i) * out_ch * 3;
                        auto write24 = [](uint8_t* p, float s) {
                            const int32_t v = std::clamp<int32_t>(
                                static_cast<int32_t>(std::llround(static_cast<double>(s) * 8388607.0)),
                                -8388608, 8388607);
                            p[0] = static_cast<uint8_t>(v & 0xFF);
                            p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
                            p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
                        };
                        write24(dst, l);
                        if (out_ch >= 2) write24(dst + 3, r);
                        for (UINT16 c = 2; c < out_ch; ++c) {
                            dst[c * 3 + 0] = 0;
                            dst[c * 3 + 1] = 0;
                            dst[c * 3 + 2] = 0;
                        }
                    } else if (mix_fmt->wBitsPerSample == 16) {
                        int16_t* dst = reinterpret_cast<int16_t*>(out_ptr) + static_cast<size_t>(i) * out_ch;
                        dst[0] = static_cast<int16_t>(std::lrint(l * 32767.0f));
                        if (out_ch >= 2) dst[1] = static_cast<int16_t>(std::lrint(r * 32767.0f));
                        for (UINT16 c = 2; c < out_ch; ++c) dst[c] = 0;
                    }
                }
                render->ReleaseBuffer(avail, 0);
            }
            client->Stop();
        } else {
            log_warn("AudioPlayback: failed to open WASAPI render endpoint");
            need_reopen = true;
        }

        if (notifier && enumerator) {
            enumerator->UnregisterEndpointNotificationCallback(notifier);
        }
        if (notifier) notifier->Release();
        if (audio_event) CloseHandle(audio_event);
        if (render) render->Release();
        if (owns_mix_fmt && mix_fmt) CoTaskMemFree(mix_fmt);
        if (client) client->Release();
        if (device) device->Release();
        if (enumerator) enumerator->Release();

        if (!running_.load(std::memory_order_acquire) || !need_reopen) {
            break;
        }
        log_info("AudioPlayback: endpoint changed or invalidated -> reopening WASAPI playback");
        WaitForSingleObject(static_cast<HANDLE>(stop_event_), 250);
    }

    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    CoUninitialize();
}

} // namespace desklink
