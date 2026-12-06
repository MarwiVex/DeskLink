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

std::shared_ptr<AudioPlayback::PeerChannel> AudioPlayback::get_or_create_channel(const PeerId& peer_id, uint32_t stream_rate) {
    std::lock_guard<std::mutex> lock(channels_mutex_);
    auto it = channels_.find(peer_id);
    if (it != channels_.end()) {
        if (it->second->rate == stream_rate) {
            return it->second;
        }
        auto ch = std::make_shared<PeerChannel>(stream_rate, initial_jitter_ms_.load(std::memory_order_relaxed));
        ch->gain = it->second->gain;
        ch->muted = it->second->muted;
        channels_[peer_id] = ch;
        return ch;
    }
    auto ch = std::make_shared<PeerChannel>(stream_rate, initial_jitter_ms_.load(std::memory_order_relaxed));
    channels_[peer_id] = ch;
    return ch;
}

void AudioPlayback::set_peer_mix(const PeerId& peer_id, float gain, bool muted) {
    auto ch = get_or_create_channel(peer_id, target_sample_rate_);
    ch->gain = std::clamp(gain, 0.0f, 2.0f);
    ch->muted = muted;
}

void AudioPlayback::push_peer_pcm(const PeerId& peer_id, const float* interleaved_stereo,
                                  size_t frames_per_ch, uint32_t stream_sample_rate) {
    auto ch = get_or_create_channel(peer_id, stream_sample_rate == 96000 ? 96000 : 48000);
    ch->jitter.push_frame(interleaved_stereo, frames_per_ch);
}

void AudioPlayback::remove_peer(const PeerId& peer_id) {
    std::lock_guard<std::mutex> lock(channels_mutex_);
    channels_.erase(peer_id);
}

PeerAudioPlaybackStats AudioPlayback::get_peer_stats(const PeerId& peer_id) const {
    PeerAudioPlaybackStats stats;
    stats.wasapi_period_ms = wasapi_period_ms_.load(std::memory_order_relaxed);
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
    WAVEFORMATEXTENSIBLE excl_fmt = make_render_pcm_fmt(
        target_sample_rate_, target_bit_depth_ == 24 ? 32 : 16, target_bit_depth_ == 24 ? 24 : 16);
    bool owns_mix_fmt = false;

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
        owns_mix_fmt = SUCCEEDED(hr) && mix_fmt != nullptr;
    }

    HANDLE audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT32 buffer_frames = 0;
    bool using_exclusive = false;

    if (SUCCEEDED(hr) && client && mix_fmt && audio_event) {
        bool initialized = false;
        if (exclusive_mode_ && device) {
            REFERENCE_TIME def_period = 0, min_period = 0;
            client->GetDevicePeriod(&def_period, &min_period);
            if (min_period == 0) min_period = 100000;
            hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                    min_period, min_period, &excl_fmt.Format, nullptr);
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
                using_exclusive = true;
                log_info("AudioPlayback: WASAPI Exclusive mode active (" +
                         std::to_string(excl_fmt.Format.nSamplesPerSec) + " Hz, " +
                         std::to_string(excl_fmt.Samples.wValidBitsPerSample) + "-bit)");
            } else {
                log_warn("AudioPlayback: Exclusive mode failed, falling back to Shared mode");
                if (client) { client->Release(); client = nullptr; }
                device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
            }
        }

        if (!initialized && client && mix_fmt) {
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                    200000, 0, mix_fmt, nullptr);
            initialized = SUCCEEDED(hr);
        }

        if (initialized && client) {
            REFERENCE_TIME def_p = 0, min_p = 0;
            if (SUCCEEDED(client->GetDevicePeriod(&def_p, &min_p))) {
                const REFERENCE_TIME chosen = using_exclusive ? min_p : def_p;
                if (chosen > 0) {
                    wasapi_period_ms_.store(static_cast<double>(chosen) / 10000.0, std::memory_order_relaxed);
                }
            }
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
            if (!using_exclusive) {
                if (FAILED(client->GetCurrentPadding(&padding))) continue;
            }
            const UINT32 avail = using_exclusive
                ? buffer_frames
                : ((buffer_frames > padding) ? (buffer_frames - padding) : 0);
            if (avail == 0) continue;

            BYTE* out_ptr = nullptr;
            if (FAILED(render->GetBuffer(avail, &out_ptr)) || !out_ptr) continue;

            mix_buf.assign(avail * 2, 0.0f);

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
                const double rate_ratio = static_cast<double>(ch->rate) / static_cast<double>(mix_fmt->nSamplesPerSec);
                const size_t src_frames = std::max<size_t>(1, static_cast<size_t>(std::ceil(static_cast<double>(avail) * rate_ratio)));
                ch_buf.resize(src_frames * 2);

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
                for (UINT32 i = 0; i < avail; ++i) {
                    const double src_pos = static_cast<double>(i) * rate_ratio;
                    const size_t s0 = std::min<size_t>(static_cast<size_t>(src_pos), src_frames - 1);
                    const size_t s1 = std::min<size_t>(s0 + 1, src_frames - 1);
                    const float frac = static_cast<float>(src_pos - static_cast<double>(s0));

                    const float sl = (ch_buf[s0 * 2] + (ch_buf[s1 * 2] - ch_buf[s0 * 2]) * frac) * eff_gain;
                    const float sr = (ch_buf[s0 * 2 + 1] + (ch_buf[s1 * 2 + 1] - ch_buf[s0 * 2 + 1]) * frac) * eff_gain;
                    mix_buf[i * 2] += sl;
                    mix_buf[i * 2 + 1] += sr;
                    peak_l = std::max(peak_l, std::abs(sl));
                    peak_r = std::max(peak_r, std::abs(sr));
                }
                ch->vu_l = ch->vu_l * 0.6f + std::clamp(peak_l, 0.0f, 1.0f) * 0.4f;
                ch->vu_r = ch->vu_r * 0.6f + std::clamp(peak_r, 0.0f, 1.0f) * 0.4f;
            }

            for (UINT32 i = 0; i < avail; ++i) {
                float l = mix_buf[i * 2];
                float r = mix_buf[i * 2 + 1];
                if (std::abs(l) > 0.98f) l = std::tanh(l);
                if (std::abs(r) > 0.98f) r = std::tanh(r);

                if (out_float && mix_fmt->wBitsPerSample == 32) {
                    float* dst = reinterpret_cast<float*>(out_ptr) + i * out_ch;
                    dst[0] = l;
                    if (out_ch >= 2) dst[1] = r;
                    for (UINT16 c = 2; c < out_ch; ++c) dst[c] = 0.0f;
                } else if (!out_float && mix_fmt->wBitsPerSample == 32) {
                    // 24-in-32 or 32-bit integer PCM
                    int32_t* dst = reinterpret_cast<int32_t*>(out_ptr) + i * out_ch;
                    dst[0] = static_cast<int32_t>(std::llround(static_cast<double>(std::clamp(l, -1.0f, 1.0f)) * 2147483647.0));
                    if (out_ch >= 2) {
                        dst[1] = static_cast<int32_t>(std::llround(static_cast<double>(std::clamp(r, -1.0f, 1.0f)) * 2147483647.0));
                    }
                    for (UINT16 c = 2; c < out_ch; ++c) dst[c] = 0;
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
    if (owns_mix_fmt && mix_fmt) CoTaskMemFree(mix_fmt);
    if (client) client->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    CoUninitialize();
}

} // namespace desklink
