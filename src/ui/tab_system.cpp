#include "ui/ui_window.h"
#include "ui/i18n.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "service/win_service.h"

#include <imgui.h>

namespace desklink {

void UiWindow::render_tab_system() {
    auto cfg = app_.config_copy();

    ImGui::SeparatorText(tr("sys.sec_win"));
    ImGui::Text(tr("sys.status_line"),
                is_process_elevated() ? tr("common.yes") : tr("common.no"),
                WinService::is_installed() ? tr("common.yes") : tr("common.no"),
                WinService::is_running() ? tr("common.yes") : tr("common.no"));
    ImGui::TextWrapped("%s", tr("sys.service_desc"));

    if (ImGui::Button(tr_id("sys.install_svc", "sys_install_svc").c_str())) {
        std::string err;
        if (WinService::install(err)) {
            state_.status_banner = tr("sys.msg_svc_installed");
        } else {
            state_.status_banner = std::string(tr("sys.msg_svc_install_fail")) + err;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(tr_id("sys.uninstall_svc", "sys_uninstall_svc").c_str())) {
        std::string err;
        if (WinService::uninstall(err)) {
            state_.status_banner = tr("sys.msg_svc_uninstalled");
        } else {
            state_.status_banner = std::string(tr("sys.msg_svc_uninstall_fail")) + err;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(tr_id("sys.config_fw", "sys_config_fw").c_str())) {
        if (setup_firewall_rules(cfg.network.realtime_port, cfg.network.discovery_port, cfg.network.bulk_port)) {
            state_.status_banner = tr("sys.msg_fw_ok");
        } else {
            state_.status_banner = tr("sys.msg_fw_fail");
        }
    }

    bool autostart = is_autostart_enabled();
    if (ImGui::Checkbox(tr_id("sys.autostart", "sys_autostart").c_str(), &autostart)) {
        set_autostart_enabled(autostart, cfg.start_minimized);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(tr_id("sys.start_minimized", "sys_start_min").c_str(), &cfg.start_minimized)) {
        app_.update_config(cfg);
        if (autostart) {
            set_autostart_enabled(true, cfg.start_minimized);
        }
    }

    const char* languages[] = {"Español", "English"};
    int lang_idx = (cfg.language == "en") ? 1 : 0;
    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::Combo(tr_id("sys.language", "sys_language").c_str(), &lang_idx, languages, 2)) {
        cfg.language = (lang_idx == 1) ? "en" : "es";
        set_ui_language(cfg.language);
        app_.update_config(cfg);
    }

    if (!state_.status_banner.empty()) {
        ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "%s", state_.status_banner.c_str());
    }

    ImGui::SeparatorText(tr("sys.sec_log"));
    if (ImGui::Button(tr_id("sys.clear_log", "sys_clear_log").c_str())) {
        Logger::instance().clear();
    }

    ImGui::BeginChild("LogScroll", ImVec2(0, 0), true);
    const auto logs = Logger::instance().recent_entries(200);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(logs.size()));
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& entry = logs[static_cast<size_t>(i)];
            ImVec4 col(0.82f, 0.86f, 0.92f, 1.0f);
            if (entry.level == LogLevel::Warn) col = ImVec4(0.95f, 0.78f, 0.25f, 1.0f);
            else if (entry.level == LogLevel::Error) col = ImVec4(0.95f, 0.35f, 0.35f, 1.0f);
            ImGui::TextColored(col, "[%s] %s", entry.timestamp.c_str(), entry.message.c_str());
        }
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
}

} // namespace desklink
