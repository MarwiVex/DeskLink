#include "ui/ui_window.h"
#include "ui/i18n.h"
#include "common/win_utils.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>

namespace desklink {

void UiWindow::render_tab_transfer() {
    auto cfg = app_.config_copy();
    const auto peers = app_.peer_manager().peers();
    bool changed = false;

    ImGui::SeparatorText(tr("transfer.sec_clipboard"));
    changed |= ImGui::Checkbox(tr_id("transfer.sync_text", "xfer_sync_text").c_str(), &cfg.transfer.sync_clipboard);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("transfer.sync_images", "xfer_sync_img").c_str(), &cfg.transfer.sync_images);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("transfer.sync_html_rtf", "xfer_sync_html").c_str(), &cfg.transfer.sync_html_rtf);

    changed |= ImGui::Checkbox(tr_id("transfer.sync_files", "xfer_sync_files").c_str(), &cfg.transfer.sync_files_copy_paste);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("transfer.drag_drop", "xfer_drag_drop").c_str(), &cfg.transfer.drag_drop_enabled);

    int max_clip = std::clamp(static_cast<int>(cfg.transfer.max_auto_clipboard_mb), 1, 48);
    ImGui::SetNextItemWidth(180.0f);
    if (slider_int_debounced(tr_id("transfer.max_clip_mb", "xfer_max_clip").c_str(),
                             &max_clip, 1, 48, "%d MB", state_.slider_draft)) {
        cfg.transfer.max_auto_clipboard_mb = static_cast<uint32_t>(max_clip);
        changed = true;
    }

    changed |= ImGui::Checkbox(tr_id("transfer.confirm_large", "xfer_confirm_large").c_str(), &cfg.transfer.confirm_large_transfers);
    ImGui::SameLine();
    int thresh = static_cast<int>(cfg.transfer.confirm_threshold_mb);
    ImGui::SetNextItemWidth(160.0f);
    if (slider_int_debounced(tr_id("transfer.confirm_thresh", "xfer_confirm_thresh").c_str(),
                             &thresh, 1, 2048, "%d MB", state_.slider_draft)) {
        cfg.transfer.confirm_threshold_mb = static_cast<uint32_t>(thresh);
        changed = true;
    }

    int bw = static_cast<int>(cfg.transfer.bulk_bandwidth_limit_mbps);
    ImGui::SetNextItemWidth(220.0f);
    if (slider_int_debounced(tr_id("transfer.bw_cap", "xfer_bw_cap").c_str(),
                             &bw, 0, 1000, "%d Mbps", state_.slider_draft)) {
        cfg.transfer.bulk_bandwidth_limit_mbps = static_cast<uint32_t>(bw);
        changed = true;
    }

    ImGui::TextDisabled(tr("transfer.download_dir"), cfg.transfer.download_dir.c_str());
    ImGui::SameLine();
    if (ImGui::Button(tr_id("transfer.change_folder", "xfer_change_folder").c_str())) {
        const std::string chosen = browse_folder_dialog(state_.main_hwnd, cfg.transfer.download_dir);
        if (!chosen.empty()) {
            cfg.transfer.download_dir = chosen;
            changed = true;
        }
    }

    ImGui::SeparatorText(tr("transfer.sec_send"));

    // Validate selected target peer is still connected
    std::string target_label = tr("transfer.all_connected");
    bool target_still_connected = false;
    for (const auto& p : peers) {
        if (p.state == PeerConnectionState::Connected && p.id == state_.send_target_peer) {
            target_label = p.hostname.empty() ? p.id : (p.hostname + " (" + p.ip + ")");
            target_still_connected = true;
            break;
        }
    }
    if (!target_still_connected) {
        state_.send_target_peer.clear();
    }

    ImGui::SetNextItemWidth(240.0f);
    if (ImGui::BeginCombo(tr_id("transfer.target_peer", "xfer_target_peer").c_str(), target_label.c_str())) {
        if (ImGui::Selectable(tr("transfer.all_connected"), state_.send_target_peer.empty())) {
            state_.send_target_peer.clear();
        }
        for (const auto& p : peers) {
            if (p.state != PeerConnectionState::Connected) continue;
            const std::string lbl = p.hostname.empty() ? p.id : (p.hostname + " (" + p.ip + ")");
            if (ImGui::Selectable(lbl.c_str(), state_.send_target_peer == p.id)) {
                state_.send_target_peer = p.id;
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SetNextItemWidth(380.0f);
    ImGui::InputText(tr_id("transfer.file_path", "xfer_file_path").c_str(),
                     state_.send_file_path, sizeof(state_.send_file_path));
    ImGui::SameLine();
    if (ImGui::Button(tr_id("common.browse", "xfer_browse").c_str())) {
        const std::string chosen = open_file_dialog(state_.main_hwnd);
        if (!chosen.empty()) {
            std::snprintf(state_.send_file_path, sizeof(state_.send_file_path), "%s", chosen.c_str());
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(tr_id("transfer.send_btn", "xfer_send_btn").c_str()) && state_.send_file_path[0] != '\0') {
        if (state_.send_target_peer.empty()) {
            for (const auto& p : peers) {
                if (p.state == PeerConnectionState::Connected) {
                    app_.send_files_to_peer(p.id, {state_.send_file_path}, false);
                }
            }
        } else {
            app_.send_files_to_peer(state_.send_target_peer, {state_.send_file_path}, false);
        }
    }

    ImGui::SeparatorText(tr("transfer.sec_list"));
    const auto list = app_.file_transfers().transfers();
    if (list.empty()) {
        ImGui::TextDisabled("%s", tr("transfer.empty"));
    } else if (ImGui::BeginTable("TransferTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn(tr("transfer.col_file"));
        ImGui::TableSetupColumn(tr("transfer.col_dir"));
        ImGui::TableSetupColumn(tr("transfer.col_size"));
        ImGui::TableSetupColumn(tr("transfer.col_progress"));
        ImGui::TableSetupColumn(tr("transfer.col_action"));
        ImGui::TableHeadersRow();

        for (const auto& item : list) {
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(item.transfer_id));

            ImGui::TableNextColumn();
            ImGui::Text("%s", item.filename.c_str());

            ImGui::TableNextColumn();
            ImGui::Text("%s", item.outgoing ? tr("transfer.upload") : tr("transfer.download"));

            ImGui::TableNextColumn();
            ImGui::Text("%.2f MB", static_cast<double>(item.total_bytes) / (1024.0 * 1024.0));

            ImGui::TableNextColumn();
            const float prog = item.total_bytes > 0
                ? static_cast<float>(static_cast<double>(item.transferred_bytes) / static_cast<double>(item.total_bytes))
                : 1.0f;
            ImGui::ProgressBar(prog, ImVec2(140.0f, 0.0f));

            ImGui::TableNextColumn();
            if (!item.outgoing && item.status == TransferStatus::PendingApproval) {
                if (ImGui::Button(tr_id("common.accept", "xfer_accept").c_str())) {
                    app_.file_transfers().respond_to_offer(item.transfer_id, true);
                }
                ImGui::SameLine();
                if (ImGui::Button(tr_id("common.reject", "xfer_reject").c_str())) {
                    app_.file_transfers().respond_to_offer(item.transfer_id, false);
                }
            } else {
                const char* st_str = tr("transfer.st_in_progress");
                if (item.status == TransferStatus::PendingApproval) st_str = tr("transfer.st_waiting");
                else if (item.status == TransferStatus::Completed) st_str = tr("transfer.st_completed");
                else if (item.status == TransferStatus::Rejected) st_str = tr("transfer.st_rejected");
                else if (item.status == TransferStatus::Failed) st_str = tr("transfer.st_failed");
                else if (item.status == TransferStatus::Cancelled) st_str = tr("transfer.st_cancelled");
                ImGui::Text("%s", st_str);

                const bool can_cancel = (item.status == TransferStatus::InProgress) ||
                                        (item.outgoing && item.status == TransferStatus::PendingApproval);
                if (can_cancel) {
                    ImGui::SameLine();
                    if (ImGui::Button(tr_id("common.cancel", "xfer_cancel").c_str())) {
                        app_.file_transfers().cancel_transfer(item.transfer_id);
                    }
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (changed) {
        app_.update_config(cfg);
    }
}

} // namespace desklink
