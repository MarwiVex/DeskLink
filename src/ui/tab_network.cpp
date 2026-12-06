#include "ui/ui_window.h"
#include "ui/i18n.h"
#include "common/win_utils.h"

#include <imgui.h>

#include <cstdio>
#include <cstring>

namespace desklink {

void UiWindow::render_tab_network() {
    auto cfg = app_.config_copy();
    if (!state_.pin_initialized) {
        std::snprintf(state_.pairing_pin, sizeof(state_.pairing_pin), "%s", cfg.network.pairing_pin.c_str());
        state_.pin_initialized = true;
    }

    ImGui::SeparatorText(tr("net.sec_presets"));
    const char* preset_names[] = {
        tr("net.preset_eth"),
        tr("net.preset_wifi"),
        tr("net.preset_mixed")
    };
    int preset_idx = static_cast<int>(cfg.network.preset);
    ImGui::SetNextItemWidth(470.0f);
    if (ImGui::Combo(tr_id("net.preset_label", "net_preset").c_str(), &preset_idx, preset_names, 3)) {
        app_.apply_network_preset(static_cast<NetworkPreset>(preset_idx));
    }

    ImGui::SeparatorText(tr("net.sec_security"));
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputText(tr_id("net.pairing_pin", "net_pin").c_str(), state_.pairing_pin, sizeof(state_.pairing_pin));
    ImGui::SameLine();
    if (ImGui::Button(tr_id("net.apply_pin", "net_apply_pin").c_str())) {
        cfg.network.pairing_pin = state_.pairing_pin;
        app_.update_config(cfg);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(tr_id("net.require_pin", "net_req_pin").c_str(), &cfg.network.tofu_require_pin_first_pair)) {
        app_.update_config(cfg);
    }

    if (ImGui::Checkbox(tr_id("net.auto_disc", "net_auto_disc").c_str(), &cfg.network.auto_discovery)) {
        app_.update_config(cfg);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(tr_id("net.mdns", "net_mdns").c_str(), &cfg.network.mdns_enabled)) {
        app_.update_config(cfg);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(tr_id("net.ipv6", "net_ipv6").c_str(), &cfg.network.ipv6_enabled)) {
        app_.update_config(cfg);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(tr_id("net.dscp", "net_dscp").c_str(), &cfg.network.dscp_qos)) {
        app_.update_config(cfg);
    }

    const auto local_ips = get_local_ipv4_addresses();
    const auto local_ip6 = get_local_ipv6_addresses();
    std::string ips_str;
    for (size_t i = 0; i < local_ips.size(); ++i) {
        if (!ips_str.empty()) ips_str += ", ";
        ips_str += local_ips[i];
    }
    for (size_t i = 0; i < local_ip6.size() && i < 2; ++i) {
        if (!ips_str.empty()) ips_str += ", ";
        ips_str += local_ip6[i];
    }
    const std::string local_fp = app_.identity_store().local_fingerprint();
    ImGui::TextDisabled(tr("net.local_info"),
                        cfg.network.local_peer_id.c_str(),
                        local_fp.empty() ? tr("net.uninit") : local_fp.c_str());
    ImGui::TextDisabled(tr("net.ports_info"),
                        ips_str.empty() ? tr("common.none") : ips_str.c_str(),
                        cfg.network.realtime_port,
                        cfg.network.discovery_port,
                        cfg.network.bulk_port);

    ImGui::SeparatorText(tr("net.sec_manual"));
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputText(tr_id("net.ip_addr", "net_manual_ip").c_str(), state_.manual_ip, sizeof(state_.manual_ip));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::InputInt(tr_id("net.port", "net_manual_port").c_str(), &state_.manual_port, 0);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140.0f);
    ImGui::InputText(tr_id("net.label", "net_manual_label").c_str(), state_.manual_label, sizeof(state_.manual_label));
    ImGui::SameLine();
    if (ImGui::Button(tr_id("net.connect_btn", "net_connect_btn").c_str())) {
        app_.connect_manual_peer(state_.manual_ip, static_cast<uint16_t>(state_.manual_port), state_.manual_label);
    }

    ImGui::SeparatorText(tr("net.sec_peers"));
    const auto peers = app_.peer_manager().peers();
    if (peers.empty()) {
        ImGui::TextDisabled("%s", tr("net.waiting_peers"));
    } else {
        if (ImGui::BeginTable("PeerTelemetryTable", 8, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn(tr("net.col_host"));
            ImGui::TableSetupColumn(tr("net.col_ip_mac"));
            ImGui::TableSetupColumn(tr("net.col_state"));
            ImGui::TableSetupColumn(tr("net.col_trust"));
            ImGui::TableSetupColumn(tr("net.col_rtt"));
            ImGui::TableSetupColumn(tr("net.col_jitter"));
            ImGui::TableSetupColumn(tr("net.col_loss_fec"));
            ImGui::TableSetupColumn(tr("net.col_tx_rx"));
            ImGui::TableHeadersRow();

            for (const auto& p : peers) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (ImGui::Selectable(p.hostname.empty() ? p.id.c_str() : p.hostname.c_str(),
                                      state_.selected_peer == p.id, ImGuiSelectableFlags_SpanAllColumns)) {
                    state_.selected_peer = p.id;
                }
                ImGui::TableNextColumn();
                ImGui::Text("%s (%s)", p.ip.c_str(), p.has_mac ? format_mac(p.mac).c_str() : "-");
                ImGui::TableNextColumn();
                const char* st = tr("net.st_disconnected");
                ImVec4 col(0.6f, 0.6f, 0.6f, 1.0f);
                if (p.state == PeerConnectionState::Connected) { st = tr("net.st_connected"); col = ImVec4(0.2f, 0.9f, 0.4f, 1.0f); }
                else if (p.state == PeerConnectionState::Handshaking) { st = tr("net.st_handshaking"); col = ImVec4(0.95f, 0.8f, 0.2f, 1.0f); }
                else if (p.state == PeerConnectionState::AuthFailed) { st = tr("net.st_auth_failed"); col = ImVec4(0.95f, 0.3f, 0.3f, 1.0f); }
                else if (p.state == PeerConnectionState::KeyMismatch) { st = tr("net.st_key_mismatch"); col = ImVec4(1.0f, 0.2f, 0.25f, 1.0f); }
                ImGui::TextColored(col, "%s", st);
                ImGui::TableNextColumn();
                ImGui::Text("%s", p.trusted_by_tofu ? "TOFU" : "PIN");
                ImGui::TableNextColumn();
                ImGui::Text("%.2f", p.telemetry.rtt_ms);
                ImGui::TableNextColumn();
                ImGui::Text("%.2f", p.telemetry.jitter_ms);
                ImGui::TableNextColumn();
                ImGui::Text("%.2f%% / %llu", p.telemetry.packet_loss_pct,
                            static_cast<unsigned long long>(p.telemetry.fec_recovered));
                ImGui::TableNextColumn();
                ImGui::Text("%.0f / %.0f", p.telemetry.tx_kbps, p.telemetry.rx_kbps);
            }
            ImGui::EndTable();
        }

        const PeerId chart_peer = state_.selected_peer.empty() ? peers.front().id : state_.selected_peer;
        const auto rtt_hist = app_.peer_manager().peer_rtt_history(chart_peer);
        const auto jit_hist = app_.peer_manager().peer_jitter_history(chart_peer);
        if (!rtt_hist.empty()) {
            ImGui::Spacing();
            ImGui::PlotLines(tr_id("net.rtt_hist", "net_rtt_plot").c_str(), rtt_hist.data(), static_cast<int>(rtt_hist.size()),
                             0, nullptr, 0.0f, 30.0f, ImVec2(ImGui::GetContentRegionAvail().x * 0.48f, 70.0f));
            ImGui::SameLine();
            ImGui::PlotLines(tr_id("net.jitter_hist", "net_jit_plot").c_str(), jit_hist.data(), static_cast<int>(jit_hist.size()),
                             0, nullptr, 0.0f, 15.0f, ImVec2(ImGui::GetContentRegionAvail().x, 70.0f));
        }
    }

    ImGui::SeparatorText(tr("net.sec_trusted"));
    const auto trusted = app_.identity_store().trusted_peers();
    if (trusted.empty()) {
        ImGui::TextDisabled("%s", tr("net.no_trusted"));
    } else if (ImGui::BeginTable("TrustedPeersTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn(tr("net.col_host"));
        ImGui::TableSetupColumn(tr("net.col_peer_id"));
        ImGui::TableSetupColumn(tr("net.col_fp"));
        ImGui::TableSetupColumn(tr("net.col_trusted_at"));
        ImGui::TableSetupColumn(tr("net.col_action"));
        ImGui::TableHeadersRow();

        for (const auto& tp : trusted) {
            ImGui::TableNextRow();
            ImGui::PushID(tp.peer_id.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%s", tp.hostname.empty() ? "-" : tp.hostname.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%s", tp.peer_id.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%s", tp.fingerprint.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%s", tp.trusted_at.empty() ? "-" : tp.trusted_at.c_str());
            ImGui::TableNextColumn();
            if (ImGui::Button(tr_id("net.revoke", "net_revoke_btn").c_str())) {
                app_.identity_store().revoke_peer(tp.peer_id);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

} // namespace desklink
