#include "ui/ui_window.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "service/win_service.h"

#include <imgui.h>

namespace desklink {

void UiWindow::render_tab_system() {
    auto cfg = app_.config_copy();

    ImGui::SeparatorText("Windows Integration & Privileges (Service + Session Agent)");
    ImGui::Text("Process Elevated: %s | Service Installed: %s | Service Running: %s",
                is_process_elevated() ? "YES" : "NO",
                WinService::is_installed() ? "YES" : "NO",
                WinService::is_running() ? "YES" : "NO");
    ImGui::TextDisabled("When installed, DeskLinkService spawns Session Agent (--agent) into the active desktop for UAC & Winlogon Lock Screen control.");

    if (ImGui::Button("Install & Start Windows Service (UAC / Lock Screen)")) {
        std::string err;
        if (WinService::install(err)) {
            state_.status_banner = "DeskLinkService installed and started.";
        } else {
            state_.status_banner = "Service install failed: " + err;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Uninstall Service")) {
        std::string err;
        if (WinService::uninstall(err)) {
            state_.status_banner = "DeskLinkService uninstalled.";
        } else {
            state_.status_banner = "Service uninstall failed: " + err;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Configure Windows Firewall Rules")) {
        if (setup_firewall_rules(cfg.network.realtime_port, cfg.network.discovery_port, cfg.network.bulk_port)) {
            state_.status_banner = "Firewall rules added cleanly.";
        } else {
            state_.status_banner = "Firewall rule setup requires Administrator privileges.";
        }
    }

    bool autostart = is_autostart_enabled();
    if (ImGui::Checkbox("Start silently with Windows (HKCU Run)", &autostart)) {
        set_autostart_enabled(autostart, true);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Start minimized to System Tray", &cfg.start_minimized)) {
        app_.update_config(cfg);
    }

    if (!state_.status_banner.empty()) {
        ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "%s", state_.status_banner.c_str());
    }

    ImGui::SeparatorText("Live Diagnostics Log");
    if (ImGui::Button("Clear Log")) {
        Logger::instance().clear();
    }

    ImGui::BeginChild("LogScroll", ImVec2(0, 0), true);
    const auto logs = Logger::instance().recent_entries(200);
    for (const auto& entry : logs) {
        ImVec4 col(0.82f, 0.86f, 0.92f, 1.0f);
        if (entry.level == LogLevel::Warn) col = ImVec4(0.95f, 0.78f, 0.25f, 1.0f);
        else if (entry.level == LogLevel::Error) col = ImVec4(0.95f, 0.35f, 0.35f, 1.0f);
        ImGui::TextColored(col, "[%s] %s", entry.timestamp.c_str(), entry.message.c_str());
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
}

} // namespace desklink
