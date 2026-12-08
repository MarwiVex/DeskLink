#include "ui/ui_window.h"
#include "ui/i18n.h"
#include "common/win_utils.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>

namespace desklink {

void UiWindow::render_tab_audio() {
    auto cfg = app_.config_copy();
    const auto peers = app_.peer_manager().peers();
    bool changed = false;

    // Non-blocking device/process synchronization from background worker
    sync_cached_devices();
    const uint64_t now_ms = qpc_now_us() / 1000ULL;
    if (!state_.devices_loaded || (now_ms - state_.last_enum_ms > 4000)) {
        state_.last_enum_ms = now_ms;
        refresh_devices_async();
    }

    changed |= ImGui::Checkbox(tr_id("audio.enable", "audio_enable").c_str(), &cfg.audio.enabled);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("audio.hub_mode", "audio_hub").c_str(), &cfg.audio.hub_mode);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("audio.auto_ducking", "audio_ducking").c_str(), &cfg.audio.auto_ducking_follow_focus);

    if (cfg.audio.auto_ducking_follow_focus) {
        ImGui::SetNextItemWidth(200.0f);
        changed |= slider_float_debounced(tr_id("audio.ducking_factor", "audio_ducking_factor").c_str(),
                                          &cfg.audio.ducking_factor, 0.0f, 1.0f, "%.2f", state_.slider_draft);
    }

    ImGui::SeparatorText(tr("audio.sec_capture"));
    const char* sources[] = {
        tr("audio.src_system"),
        tr("audio.src_process"),
        tr("audio.src_mic")
    };
    int src_idx = static_cast<int>(cfg.audio.capture_source);
    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::Combo(tr_id("audio.capture_source", "audio_capture_src").c_str(), &src_idx, sources, 3)) {
        cfg.audio.capture_source = static_cast<AudioCaptureSource>(src_idx);
        changed = true;
    }

    if (cfg.audio.capture_source == AudioCaptureSource::ProcessLoopback) {
        std::string cur_proc = cfg.audio.target_process_pid == 0
            ? std::string(tr("audio.select_process"))
            : ("PID " + std::to_string(cfg.audio.target_process_pid));
        for (const auto& pr : state_.cached_processes) {
            if (pr.pid == cfg.audio.target_process_pid) {
                cur_proc = pr.name + " (" + std::to_string(pr.pid) + ")";
                break;
            }
        }
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::BeginCombo(tr_id("audio.target_app", "audio_target_app").c_str(), cur_proc.c_str())) {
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
        changed |= ImGui::Checkbox(tr_id("audio.exclude_app", "audio_exclude_app").c_str(),
                                   &cfg.audio.process_loopback_exclude);
    }

    const char* codecs[] = {
        tr("audio.codec_pcm16"),
        tr("audio.codec_opus"),
        tr("audio.codec_pcm24")
    };
    int codec_idx = static_cast<int>(cfg.audio.default_codec);
    ImGui::SetNextItemWidth(300.0f);
    if (ImGui::Combo(tr_id("audio.default_codec", "audio_default_codec").c_str(), &codec_idx, codecs, 3)) {
        cfg.audio.default_codec = static_cast<AudioCodecType>(codec_idx);
        for (auto& [pid, rc] : cfg.audio.peer_routes) {
            (void)pid;
            rc.codec = cfg.audio.default_codec;
        }
        changed = true;
    }

    ImGui::SameLine();
    const char* bitrate_labels[] = {"64 kbps", "128 kbps", "192 kbps", "256 kbps", "320 kbps"};
    const uint32_t bitrate_vals[] = {64, 128, 192, 256, 320};
    int br_idx = 3; // 256 kbps default
    for (int i = 0; i < 5; ++i) {
        if (bitrate_vals[i] == cfg.audio.opus_bitrate_kbps) br_idx = i;
    }
    ImGui::SetNextItemWidth(115.0f);
    if (ImGui::Combo(tr_id("audio.opus_bitrate", "audio_opus_bitrate").c_str(), &br_idx, bitrate_labels, 5)) {
        cfg.audio.opus_bitrate_kbps = bitrate_vals[br_idx];
        for (auto& [pid, rc] : cfg.audio.peer_routes) {
            (void)pid;
            rc.opus_bitrate_kbps = cfg.audio.opus_bitrate_kbps;
        }
        changed = true;
    }

    ImGui::SameLine();
    int jitter_ms = std::clamp(static_cast<int>(cfg.audio.initial_jitter_ms), 2, 100);
    ImGui::SetNextItemWidth(160.0f);
    if (slider_int_debounced(tr_id("audio.jitter_ms", "audio_jitter_ms").c_str(),
                             &jitter_ms, 2, 100, "%d ms", state_.slider_draft)) {
        cfg.audio.initial_jitter_ms = static_cast<uint32_t>(jitter_ms);
        changed = true;
    }

    const char* frame_labels[] = {"2.5 ms", "5 ms", "10 ms", "20 ms"};
    const uint32_t frame_vals[] = {2500, 5000, 10000, 20000};
    int frame_idx = 2;
    for (int i = 0; i < 4; ++i) {
        if (frame_vals[i] == cfg.audio.frame_us) frame_idx = i;
    }
    ImGui::SetNextItemWidth(120.0f);
    if (ImGui::Combo(tr_id("audio.frame_size", "audio_frame_size").c_str(), &frame_idx, frame_labels, 4)) {
        cfg.audio.frame_us = frame_vals[frame_idx];
        changed = true;
    }

    ImGui::SameLine();
    const char* sr_labels[] = {"48 kHz", "96 kHz"};
    int sr_idx = (cfg.audio.sample_rate == 96000) ? 1 : 0;
    ImGui::SetNextItemWidth(110.0f);
    if (ImGui::Combo(tr_id("audio.sample_rate", "audio_sample_rate").c_str(), &sr_idx, sr_labels, 2)) {
        cfg.audio.sample_rate = (sr_idx == 1) ? 96000 : 48000;
        changed = true;
    }

    ImGui::SameLine();
    const char* bd_labels[] = {"16-bit", "24-bit"};
    int bd_idx = (cfg.audio.bit_depth == 24) ? 1 : 0;
    ImGui::SetNextItemWidth(110.0f);
    if (ImGui::Combo(tr_id("audio.bit_depth", "audio_bit_depth").c_str(), &bd_idx, bd_labels, 2)) {
        cfg.audio.bit_depth = (bd_idx == 1) ? 24 : 16;
        changed = true;
    }

    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("audio.exclusive_mode", "audio_exclusive").c_str(), &cfg.audio.exclusive_mode);

    ImGui::SeparatorText(tr("audio.sec_vad"));
    changed |= ImGui::Checkbox(tr_id("audio.vad_enable", "audio_vad_enable").c_str(), &cfg.audio.vad_enabled);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("audio.comfort_noise", "audio_comfort_noise").c_str(), &cfg.audio.comfort_noise_enabled);
    if (cfg.audio.vad_enabled) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(140.0f);
        changed |= slider_float_debounced(tr_id("audio.vad_threshold", "audio_vad_thresh").c_str(),
                                          &cfg.audio.vad_threshold_dbfs, -90.0f, -35.0f, "%.0f dBFS", state_.slider_draft);
        ImGui::SameLine();
        int hold_ms = static_cast<int>(cfg.audio.vad_hold_ms);
        ImGui::SetNextItemWidth(120.0f);
        if (slider_int_debounced(tr_id("audio.vad_hold", "audio_vad_hold").c_str(),
                                 &hold_ms, 50, 1000, "%d ms", state_.slider_draft)) {
            cfg.audio.vad_hold_ms = static_cast<uint32_t>(hold_ms);
            changed = true;
        }
    }

    // Playback device & Microphone forwarding
    ImGui::SeparatorText(tr("audio.sec_output"));
    std::string cur_out = tr("audio.win_default_render");
    for (const auto& d : state_.cached_audio_devices) {
        if (d.id == cfg.audio.output_device_id) { cur_out = d.name; break; }
    }
    ImGui::SetNextItemWidth(340.0f);
    if (ImGui::BeginCombo(tr_id("audio.main_output", "audio_main_out").c_str(), cur_out.c_str())) {
        if (ImGui::Selectable(tr("audio.win_default_render"), cfg.audio.output_device_id.empty())) {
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

    changed |= ImGui::Checkbox(tr_id("audio.forward_mic", "audio_fwd_mic").c_str(), &cfg.audio.mic_enabled);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("audio.mic_follow_focus", "audio_mic_focus").c_str(), &cfg.audio.mic_follow_focus);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("audio.mic_ptt_only", "audio_mic_ptt").c_str(), &cfg.audio.mic_ptt_only);

    std::string cur_mic_out = tr("audio.mic_mix_none");
    for (const auto& d : state_.cached_audio_devices) {
        if (d.id == cfg.audio.mic_output_device_id) { cur_mic_out = d.name; break; }
    }
    ImGui::SetNextItemWidth(380.0f);
    if (ImGui::BeginCombo(tr_id("audio.mic_output", "audio_mic_out").c_str(), cur_mic_out.c_str())) {
        if (ImGui::Selectable(tr("audio.mic_mix_main"), cfg.audio.mic_output_device_id.empty())) {
            cfg.audio.mic_output_device_id.clear();
            changed = true;
        }
        for (const auto& d : state_.cached_audio_devices) {
            std::string lbl = d.is_virtual_cable ? (std::string(tr("audio.virtual_cable_tag")) + d.name) : d.name;
            if (ImGui::Selectable(lbl.c_str(), d.id == cfg.audio.mic_output_device_id)) {
                cfg.audio.mic_output_device_id = d.id;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SeparatorText(tr("audio.sec_matrix"));
    if (peers.empty()) {
        ImGui::TextDisabled("%s", tr("audio.no_peers"));
    } else if (ImGui::BeginTable("AudioMatrix", 8, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn(tr("audio.col_peer"));
        ImGui::TableSetupColumn(tr("audio.col_send"));
        ImGui::TableSetupColumn(tr("audio.col_recv"));
        ImGui::TableSetupColumn(tr("audio.col_codec"));
        ImGui::TableSetupColumn(tr("audio.col_gain"));
        ImGui::TableSetupColumn(tr("audio.col_mute"));
        ImGui::TableSetupColumn(tr("audio.col_vu_jitter"));
        ImGui::TableSetupColumn(tr("audio.col_e2e_fec"));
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
            changed |= slider_float_debounced("##gain", &rc.gain, 0.0f, 2.0f, "%.2fx", state_.slider_draft);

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
