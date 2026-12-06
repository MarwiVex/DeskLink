#include "ui/ui_window.h"
#include "audio/audio_playback.h"
#include "common/win_utils.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>

namespace desklink {

void UiWindow::render_tab_audio() {
    auto cfg = app_.config_copy();
    const auto peers = app_.peer_manager().peers();
    bool changed = false;

    const uint64_t now_ms = qpc_now_us() / 1000ULL;
    if (state_.cached_audio_devices.empty() || (now_ms - state_.last_enum_ms > 4000)) {
        state_.cached_audio_devices = AudioPlayback::enumerate_render_devices();
        state_.cached_processes = enumerate_running_processes();
        state_.last_enum_ms = now_ms;
    }

    changed |= ImGui::Checkbox("Enable LAN Audio Engine", &cfg.audio.enabled);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Hub Mode (Auto-receive from peers)", &cfg.audio.hub_mode);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Auto-Ducking (Follow Focus)", &cfg.audio.auto_ducking_follow_focus);

    if (cfg.audio.auto_ducking_follow_focus) {
        ImGui::SetNextItemWidth(200.0f);
        changed |= ImGui::SliderFloat("Unfocused Volume Factor", &cfg.audio.ducking_factor, 0.0f, 1.0f, "%.2f");
    }

    ImGui::SeparatorText("Local Capture, Format & Codec");
    const char* sources[] = {"System Loopback (All Audio)", "Process Loopback (Win10/11 App)", "Microphone"};
    int src_idx = static_cast<int>(cfg.audio.capture_source);
    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::Combo("Capture Source", &src_idx, sources, 3)) {
        cfg.audio.capture_source = static_cast<AudioCaptureSource>(src_idx);
        changed = true;
    }

    if (cfg.audio.capture_source == AudioCaptureSource::ProcessLoopback) {
        std::string cur_proc = cfg.audio.target_process_pid == 0
            ? "Select Process..."
            : ("PID " + std::to_string(cfg.audio.target_process_pid));
        for (const auto& pr : state_.cached_processes) {
            if (pr.pid == cfg.audio.target_process_pid) {
                cur_proc = pr.name + " (" + std::to_string(pr.pid) + ")";
                break;
            }
        }
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::BeginCombo("Target App", cur_proc.c_str())) {
            for (const auto& pr : state_.cached_processes) {
                char item[160]{};
                std::snprintf(item, sizeof(item), "%s (%u)", pr.name.c_str(), pr.pid);
                if (ImGui::Selectable(item, pr.pid == cfg.audio.target_process_pid)) {
                    cfg.audio.target_process_pid = pr.pid;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        changed |= ImGui::Checkbox("Exclude selected app instead of isolate", &cfg.audio.process_loopback_exclude);
    }

    const char* codecs[] = {
        "PCM16 Lossless (Ethernet)",
        "Opus Ultra-Low-Latency + In-Band FEC (Wi-Fi/Mixed)",
        "PCM24 Hi-Res Lossless (Ethernet)"
    };
    int codec_idx = static_cast<int>(cfg.audio.default_codec);
    ImGui::SetNextItemWidth(300.0f);
    if (ImGui::Combo("Default Codec", &codec_idx, codecs, 3)) {
        cfg.audio.default_codec = static_cast<AudioCodecType>(codec_idx);
        changed = true;
    }

    ImGui::SameLine();
    int jitter_ms = static_cast<int>(cfg.audio.initial_jitter_ms);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::SliderInt("Jitter Buffer (ms)", &jitter_ms, 2, 40)) {
        cfg.audio.initial_jitter_ms = static_cast<uint32_t>(jitter_ms);
        changed = true;
    }

    const char* frame_labels[] = {"2.5 ms", "5 ms", "10 ms", "20 ms"};
    const uint32_t frame_vals[] = {2500, 5000, 10000, 20000};
    int frame_idx = 1;
    for (int i = 0; i < 4; ++i) {
        if (frame_vals[i] == cfg.audio.frame_us) frame_idx = i;
    }
    ImGui::SetNextItemWidth(120.0f);
    if (ImGui::Combo("Frame Size", &frame_idx, frame_labels, 4)) {
        cfg.audio.frame_us = frame_vals[frame_idx];
        changed = true;
    }

    ImGui::SameLine();
    const char* sr_labels[] = {"48 kHz", "96 kHz"};
    int sr_idx = (cfg.audio.sample_rate == 96000) ? 1 : 0;
    ImGui::SetNextItemWidth(110.0f);
    if (ImGui::Combo("Sample Rate", &sr_idx, sr_labels, 2)) {
        cfg.audio.sample_rate = (sr_idx == 1) ? 96000 : 48000;
        changed = true;
    }

    ImGui::SameLine();
    const char* bd_labels[] = {"16-bit", "24-bit"};
    int bd_idx = (cfg.audio.bit_depth == 24) ? 1 : 0;
    ImGui::SetNextItemWidth(110.0f);
    if (ImGui::Combo("Bit Depth", &bd_idx, bd_labels, 2)) {
        cfg.audio.bit_depth = (bd_idx == 1) ? 24 : 16;
        changed = true;
    }

    ImGui::SameLine();
    changed |= ImGui::Checkbox("WASAPI Exclusive (fallback Shared)", &cfg.audio.exclusive_mode);

    ImGui::SeparatorText("VAD / DTX Silence Suppression");
    changed |= ImGui::Checkbox("Enable VAD / DTX Gate", &cfg.audio.vad_enabled);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Comfort Noise (-85 dBFS)", &cfg.audio.comfort_noise_enabled);
    if (cfg.audio.vad_enabled) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(140.0f);
        changed |= ImGui::SliderFloat("Threshold", &cfg.audio.vad_threshold_dbfs, -90.0f, -35.0f, "%.0f dBFS");
        ImGui::SameLine();
        int hold_ms = static_cast<int>(cfg.audio.vad_hold_ms);
        ImGui::SetNextItemWidth(120.0f);
        if (ImGui::SliderInt("Hold (ms)", &hold_ms, 50, 1000)) {
            cfg.audio.vad_hold_ms = static_cast<uint32_t>(hold_ms);
            changed = true;
        }
    }

    // Playback device & Microphone forwarding
    ImGui::SeparatorText("Output & Microphone Forwarding");
    std::string cur_out = "Windows Default Render Device";
    for (const auto& d : state_.cached_audio_devices) {
        if (d.id == cfg.audio.output_device_id) { cur_out = d.name; break; }
    }
    ImGui::SetNextItemWidth(340.0f);
    if (ImGui::BeginCombo("Main Audio Output", cur_out.c_str())) {
        if (ImGui::Selectable("Windows Default Render Device", cfg.audio.output_device_id.empty())) {
            cfg.audio.output_device_id.clear();
            changed = true;
        }
        for (const auto& d : state_.cached_audio_devices) {
            if (ImGui::Selectable(d.name.c_str(), d.id == cfg.audio.output_device_id)) {
                cfg.audio.output_device_id = d.id;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    changed |= ImGui::Checkbox("Forward Local Microphone", &cfg.audio.mic_enabled);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Mic Follows Focus", &cfg.audio.mic_follow_focus);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Push-to-Talk Only", &cfg.audio.mic_ptt_only);

    std::string cur_mic_out = "Mix with Main Output (No VB-Cable selected)";
    for (const auto& d : state_.cached_audio_devices) {
        if (d.id == cfg.audio.mic_output_device_id) { cur_mic_out = d.name; break; }
    }
    ImGui::SetNextItemWidth(380.0f);
    if (ImGui::BeginCombo("Remote Mic Output (Virtual Cable)", cur_mic_out.c_str())) {
        if (ImGui::Selectable("Mix with Main Output", cfg.audio.mic_output_device_id.empty())) {
            cfg.audio.mic_output_device_id.clear();
            changed = true;
        }
        for (const auto& d : state_.cached_audio_devices) {
            std::string lbl = d.is_virtual_cable ? ("[Virtual Cable] " + d.name) : d.name;
            if (ImGui::Selectable(lbl.c_str(), d.id == cfg.audio.mic_output_device_id)) {
                cfg.audio.mic_output_device_id = d.id;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SeparatorText("Audio Routing Matrix & Live Mixer");
    if (peers.empty()) {
        ImGui::TextDisabled("No peers discovered yet. Connect a peer to configure per-PC routing and mixer.");
    } else if (ImGui::BeginTable("AudioMatrix", 8, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Peer");
        ImGui::TableSetupColumn("Send -> Peer");
        ImGui::TableSetupColumn("Recv <- Peer");
        ImGui::TableSetupColumn("Codec");
        ImGui::TableSetupColumn("Gain");
        ImGui::TableSetupColumn("Mute");
        ImGui::TableSetupColumn("VU / Jitter");
        ImGui::TableSetupColumn("E2E Latency / FEC");
        ImGui::TableHeadersRow();

        for (const auto& p : peers) {
            ImGui::TableNextRow();
            ImGui::PushID(p.id.c_str());
            auto& rc = cfg.audio.peer_routes[p.id];

            ImGui::TableNextColumn();
            ImGui::Text("%s", p.hostname.empty() ? p.id.c_str() : p.hostname.c_str());

            ImGui::TableNextColumn();
            changed |= ImGui::Checkbox("##send", &rc.send_to_peer);

            ImGui::TableNextColumn();
            changed |= ImGui::Checkbox("##recv", &rc.receive_from_peer);

            ImGui::TableNextColumn();
            int c_idx = static_cast<int>(rc.codec);
            ImGui::SetNextItemWidth(90.0f);
            if (ImGui::Combo("##codec", &c_idx, "PCM16\0Opus\0PCM24\0")) {
                rc.codec = static_cast<AudioCodecType>(c_idx);
                changed = true;
            }

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(100.0f);
            changed |= ImGui::SliderFloat("##gain", &rc.gain, 0.0f, 2.0f, "%.2fx");

            ImGui::TableNextColumn();
            changed |= ImGui::Checkbox("##mute", &rc.muted);

            ImGui::TableNextColumn();
            const auto st = app_.audio().get_peer_stats(p.id);
            const float vu = std::max(st.vu_left, st.vu_right);
            char ov[48]{};
            std::snprintf(ov, sizeof(ov), "%.1f ms", st.jitter_depth_ms);
            ImGui::ProgressBar(vu, ImVec2(110.0f, 0.0f), ov);

            ImGui::TableNextColumn();
            ImGui::Text("%.1f ms | FEC %llu",
                        p.telemetry.audio_e2e_latency_ms,
                        static_cast<unsigned long long>(p.telemetry.fec_recovered));

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (changed) {
        app_.update_config(cfg);
    }
}

} // namespace desklink
