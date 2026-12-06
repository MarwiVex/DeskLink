#include "ui/ui_window.h"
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

    ImGui::SeparatorText("Network Profile Presets");
    const char* preset_names[] = {
        "Ethernet Ultra-Low Latency (0us coalesce, PCM16, 2.5ms)",
        "Wi-Fi Resilient (2.5ms coalesce, Opus 96k + FEC, 10ms, 20ms jitter)",
        "Mixed LAN (1ms coalesce, Opus 160k + FEC, 5ms, 10ms jitter)"
    };
    int preset_idx = static_cast<int>(cfg.network.preset);
    ImGui::SetNextItemWidth(470.0f);
    if (ImGui::Combo("Preset", &preset_idx, preset_names, 3)) {
        app_.apply_network_preset(static_cast<NetworkPreset>(preset_idx));
    }

    ImGui::SeparatorText("Security & Pairing (TOFU ECDSA P-256 + ECDH + AES-256-GCM)");
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputText("Pairing PIN", state_.pairing_pin, sizeof(state_.pairing_pin));
    ImGui::SameLine();
    if (ImGui::Button("Apply PIN")) {
        cfg.network.pairing_pin = state_.pairing_pin;
        app_.update_config(cfg);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Require PIN on First Pair (TOFU)", &cfg.network.tofu_require_pin_first_pair)) {
        app_.update_config(cfg);
    }

    if (ImGui::Checkbox("UDP Auto-Discovery", &cfg.network.auto_discovery)) {
        app_.update_config(cfg);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("mDNS (_desklink._udp.local)", &cfg.network.mdns_enabled)) {
        app_.update_config(cfg);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Dual-Stack IPv6", &cfg.network.ipv6_enabled)) {
        app_.update_config(cfg);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("DSCP QoS (EF)", &cfg.network.dscp_qos)) {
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
    ImGui::TextDisabled("Local Peer ID: %s | Identity FP: %s",
                        cfg.network.local_peer_id.c_str(),
                        local_fp.empty() ? "uninitialized" : local_fp.c_str());
    ImGui::TextDisabled("Local IPs: %s | Ports: RT=%u, Disc=%u, Bulk=%u, mDNS=5353",
                        ips_str.empty() ? "none" : ips_str.c_str(),
                        cfg.network.realtime_port,
                        cfg.network.discovery_port,
                        cfg.network.bulk_port);

    ImGui::SeparatorText("Connect Manual Peer (Subnets / VLAN / IPv6 / Tailscale / ZeroTier)");
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputText("IP Address", state_.manual_ip, sizeof(state_.manual_ip));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::InputInt("Port", &state_.manual_port, 0);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140.0f);
    ImGui::InputText("Label", state_.manual_label, sizeof(state_.manual_label));
    ImGui::SameLine();
    if (ImGui::Button("Connect Peer")) {
        app_.connect_manual_peer(state_.manual_ip, static_cast<uint16_t>(state_.manual_port), state_.manual_label);
    }

    ImGui::SeparatorText("Connected Peers & Live Telemetry");
    const auto peers = app_.peer_manager().peers();
    if (peers.empty()) {
        ImGui::TextDisabled("Waiting for peers on LAN, mDNS, or manual connection...");
    } else {
        if (ImGui::BeginTable("PeerTelemetryTable", 8, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("Hostname");
            ImGui::TableSetupColumn("IP / MAC");
            ImGui::TableSetupColumn("State");
            ImGui::TableSetupColumn("Trust");
            ImGui::TableSetupColumn("RTT (ms)");
            ImGui::TableSetupColumn("Jitter (ms)");
            ImGui::TableSetupColumn("Loss / FEC");
            ImGui::TableSetupColumn("TX / RX kbps");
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
                const char* st = "Disconnected";
                ImVec4 col(0.6f, 0.6f, 0.6f, 1.0f);
                if (p.state == PeerConnectionState::Connected) { st = "Connected"; col = ImVec4(0.2f, 0.9f, 0.4f, 1.0f); }
                else if (p.state == PeerConnectionState::Handshaking) { st = "Handshaking"; col = ImVec4(0.95f, 0.8f, 0.2f, 1.0f); }
                else if (p.state == PeerConnectionState::AuthFailed) { st = "PIN Mismatch"; col = ImVec4(0.95f, 0.3f, 0.3f, 1.0f); }
                else if (p.state == PeerConnectionState::KeyMismatch) { st = "Key Mismatch!"; col = ImVec4(1.0f, 0.2f, 0.25f, 1.0f); }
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
            ImGui::PlotLines("RTT History (ms)", rtt_hist.data(), static_cast<int>(rtt_hist.size()),
                             0, nullptr, 0.0f, 30.0f, ImVec2(ImGui::GetContentRegionAvail().x * 0.48f, 70.0f));
            ImGui::SameLine();
            ImGui::PlotLines("Jitter History (ms)", jit_hist.data(), static_cast<int>(jit_hist.size()),
                             0, nullptr, 0.0f, 15.0f, ImVec2(ImGui::GetContentRegionAvail().x, 70.0f));
        }
    }

    ImGui::SeparatorText("Trusted Peers (TOFU Public Key Store)");
    const auto trusted = app_.identity_store().trusted_peers();
    if (trusted.empty()) {
        ImGui::TextDisabled("No TOFU peer keys stored yet. Pair with a peer using the PIN to pin its ECDSA P-256 identity.");
    } else if (ImGui::BeginTable("TrustedPeersTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Hostname");
        ImGui::TableSetupColumn("Peer ID");
        ImGui::TableSetupColumn("ECDSA Fingerprint");
        ImGui::TableSetupColumn("Trusted At");
        ImGui::TableSetupColumn("Action");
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
            if (ImGui::Button("Revoke")) {
                app_.identity_store().revoke_peer(tp.peer_id);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

} // namespace desklink
