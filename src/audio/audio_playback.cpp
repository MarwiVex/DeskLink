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
#include <functiondiscoverykeys_devpkey.h>

#include "audio/audio_playback.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <algorithm>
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
} // namespace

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

bool AudioPlayback::start(const std::string& device_id) {
    stop();
    device_id_ = device_id;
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

void AudioPlayback::set_device(const std::string& device_id) {
    if (device_id_ != device_id) {
        start(device_id);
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

std::shared_ptr<AudioPlayback::PeerChannel> AudioPlayback::get_or_create_channel(const PeerId& peer_id) {
    std::lock_guard<std::mutex> lock(channels_mutex_);
    auto it = channels_.find(peer_id);
    if (it != channels_.end()) return it->second;
    auto ch = std::make_shared<PeerChannel>(initial_jitter_ms_.load(std::memory_order_relaxed));
    channels_[peer_id] = ch;
    return ch;
}

void AudioPlayback::set_peer_mix(const PeerId& peer_id, float gain, bool muted) {
    auto ch = get_or_create_channel(peer_id);
    ch->gain = std::clamp(gain, 0.0f, 2.0f);
    ch->muted = muted;
}

void AudioPlayback::push_peer_pcm(const PeerId& peer_id, const float* interleaved_48k_stereo, size_t frames_per_ch) {
    auto ch = get_or_create_channel(peer_id);
    ch->jitter.push_frame(interleaved_48k_stereo, frames_per_ch);
}

void AudioPlayback::remove_peer(const PeerId& peer_id) {
    std::lock_guard<std::mutex> lock(channels_mutex_);
    channels_.erase(peer_id);
}

PeerAudioPlaybackStats AudioPlayback::get_peer_stats(const PeerId& peer_id) const {
    PeerAudioPlaybackStats stats;
    std::lock_guard<std::mutex> lock(channels_mutex_);
    auto it = channels_.find(peer_id);
    if (it != channels_.end()) {
        stats.vu_left = it->second->vu_l;
        stats.vu_right = it->second->vu_r;
        stats.jitter_depth_ms = it->second->jitter.current_depth_ms();
        stats.underruns = it->second->jitter.underruns();
    }
    return stats;
}

void AudioPlayback::playback_thread_proc() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    DWORD task_idx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    WAVEFORMATEX* mix_fmt = nullptr;

    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (SUCCEEDED(hr) && enumerator) {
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
    }

    HANDLE audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT32 buffer_frames = 0;

    if (SUCCEEDED(hr) && client && mix_fmt && audio_event) {
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                200000, 0, mix_fmt, nullptr);
        if (SUCCEEDED(hr)) {
            client->SetEventHandle(audio_event);
            client->GetBufferSize(&buffer_frames);
            hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));
        }
        if (SUCCEEDED(hr) && render) {
            hr = client->Start();
        }
    }

    if (SUCCEEDED(hr) && render && mix_fmt) {
        const uint16_t out_ch = std::max<uint16_t>(1, mix_fmt->nChannels);
        const bool out_float = (mix_fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                               (mix_fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                                reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mix_fmt)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);

        std::vector<float> mix_buf;
        std::vector<float> ch_buf;
        HANDLE waits[2] = {static_cast<HANDLE>(stop_event_), audio_event};

        while (running_.load(std::memory_order_acquire)) {
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 25);
            if (w == WAIT_OBJECT_0 || !running_.load(std::memory_order_acquire)) break;

            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding))) continue;
            const UINT32 avail = (buffer_frames > padding) ? (buffer_frames - padding) : 0;
            if (avail == 0) continue;

            BYTE* out_ptr = nullptr;
            if (FAILED(render->GetBuffer(avail, &out_ptr)) || !out_ptr) continue;

            // Compute required 48kHz stereo frames
            const double rate_ratio = static_cast<double>(kAudioSampleRate) / static_cast<double>(mix_fmt->nSamplesPerSec);
            const size_t src_frames = std::max<size_t>(1, static_cast<size_t>(std::ceil(static_cast<double>(avail) * rate_ratio)));
            mix_buf.assign(src_frames * 2, 0.0f);
            ch_buf.resize(src_frames * 2);

            std::vector<std::pair<PeerId, std::shared_ptr<PeerChannel>>> snapshot;
            {
                std::lock_guard<std::mutex> lock(channels_mutex_);
                snapshot.reserve(channels_.size());
                for (const auto& [id, ch] : channels_) {
                    snapshot.emplace_back(id, ch);
                }
            }

            PeerId focus;
            {
                std::lock_guard<std::mutex> fl(focus_mutex_);
                focus = focused_peer_;
            }
            const bool duck = auto_ducking_.load(std::memory_order_relaxed);
            const float duck_f = ducking_factor_.load(std::memory_order_relaxed);

            for (auto& [pid, ch] : snapshot) {
                const size_t popped = ch->jitter.pop_frames(ch_buf.data(), src_frames);
                if (popped == 0) {
                    ch->vu_l *= 0.85f;
                    ch->vu_r *= 0.85f;
                    continue;
                }

                float eff_gain = ch->muted ? 0.0f : ch->gain;
                if (duck && !focus.empty() && pid != focus) {
                    eff_gain *= duck_f;
                }

                float peak_l = 0.0f, peak_r = 0.0f;
                for (size_t i = 0; i < src_frames; ++i) {
                    const float sl = ch_buf[i * 2] * eff_gain;
                    const float sr = ch_buf[i * 2 + 1] * eff_gain;
                    mix_buf[i * 2] += sl;
                    mix_buf[i * 2 + 1] += sr;
                    peak_l = std::max(peak_l, std::abs(sl));
                    peak_r = std::max(peak_r, std::abs(sr));
                }
                ch->vu_l = ch->vu_l * 0.6f + std::clamp(peak_l, 0.0f, 1.0f) * 0.4f;
                ch->vu_r = ch->vu_r * 0.6f + std::clamp(peak_r, 0.0f, 1.0f) * 0.4f;
            }

            // Write mixed audio to WASAPI output buffer (linearly interpolated if sample rate != 48 kHz)
            for (UINT32 i = 0; i < avail; ++i) {
                const double src_pos = static_cast<double>(i) * rate_ratio;
                const size_t s0 = std::min<size_t>(static_cast<size_t>(src_pos), src_frames - 1);
                const size_t s1 = std::min<size_t>(s0 + 1, src_frames - 1);
                const float frac = static_cast<float>(src_pos - static_cast<double>(s0));

                float l = mix_buf[s0 * 2] + (mix_buf[s1 * 2] - mix_buf[s0 * 2]) * frac;
                float r = mix_buf[s0 * 2 + 1] + (mix_buf[s1 * 2 + 1] - mix_buf[s0 * 2 + 1]) * frac;
                if (std::abs(l) > 0.98f) l = std::tanh(l);
                if (std::abs(r) > 0.98f) r = std::tanh(r);

                if (out_float && mix_fmt->wBitsPerSample == 32) {
                    float* dst = reinterpret_cast<float*>(out_ptr) + i * out_ch;
                    dst[0] = l;
                    if (out_ch >= 2) dst[1] = r;
                    for (UINT16 c = 2; c < out_ch; ++c) dst[c] = 0.0f;
                } else if (mix_fmt->wBitsPerSample == 16) {
                    int16_t* dst = reinterpret_cast<int16_t*>(out_ptr) + i * out_ch;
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
    }

    if (audio_event) CloseHandle(audio_event);
    if (render) render->Release();
    if (mix_fmt) CoTaskMemFree(mix_fmt);
    if (client) client->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    CoUninitialize();
}

} // namespace desklink
