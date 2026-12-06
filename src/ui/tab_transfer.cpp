#include "ui/ui_window.h"

#include <imgui.h>

#include <cstdio>

namespace desklink {

void UiWindow::render_tab_transfer() {
    auto cfg = app_.config_copy();
    const auto peers = app_.peer_manager().peers();
    bool changed = false;

    ImGui::SeparatorText("Clipboard Synchronization (WIC Lossless PNG + Alpha)");
    changed |= ImGui::Checkbox("Sync Text Clipboard", &cfg.transfer.sync_clipboard);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Sync Images (WIC PNG / Alpha)", &cfg.transfer.sync_images);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Sync HTML / RTF", &cfg.transfer.sync_html_rtf);

    changed |= ImGui::Checkbox("Sync File Copy/Paste (Ctrl+C -> Ctrl+V)", &cfg.transfer.sync_files_copy_paste);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("OLE Edge Drag & Drop (2px Border Strips)", &cfg.transfer.drag_drop_enabled);

    int max_clip = static_cast<int>(cfg.transfer.max_auto_clipboard_mb);
    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::SliderInt("Max Auto Clipboard (MB)", &max_clip, 1, 64)) {
        cfg.transfer.max_auto_clipboard_mb = static_cast<uint32_t>(max_clip);
        changed = true;
    }

    changed |= ImGui::Checkbox("Confirm Large File Transfers", &cfg.transfer.confirm_large_transfers);
    ImGui::SameLine();
    int thresh = static_cast<int>(cfg.transfer.confirm_threshold_mb);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::SliderInt("Threshold (MB)", &thresh, 1, 2048)) {
        cfg.transfer.confirm_threshold_mb = static_cast<uint32_t>(thresh);
        changed = true;
    }

    int bw = static_cast<int>(cfg.transfer.bulk_bandwidth_limit_mbps);
    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::SliderInt("Bulk Bandwidth Cap (Mbps, 0=Unlimited)", &bw, 0, 1000)) {
        cfg.transfer.bulk_bandwidth_limit_mbps = static_cast<uint32_t>(bw);
        changed = true;
    }

    ImGui::TextDisabled("Download directory: %s (Also drag & drop files directly onto this window!)", cfg.transfer.download_dir.c_str());

    ImGui::SeparatorText("Send File Manually");
    ImGui::SetNextItemWidth(420.0f);
    ImGui::InputText("File Path", state_.send_file_path, sizeof(state_.send_file_path));
    ImGui::SameLine();
    if (ImGui::Button("Send to Connected Peers") && state_.send_file_path[0] != '\0') {
        for (const auto& p : peers) {
            if (p.state == PeerConnectionState::Connected) {
                app_.send_files_to_peer(p.id, {state_.send_file_path}, false);
            }
        }
    }

    ImGui::SeparatorText("Transfers");
    const auto list = app_.file_transfers().transfers();
    if (list.empty()) {
        ImGui::TextDisabled("No active or recent file transfers.");
    } else if (ImGui::BeginTable("TransferTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("File");
        ImGui::TableSetupColumn("Direction");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Progress");
        ImGui::TableSetupColumn("Action / Status");
        ImGui::TableHeadersRow();

        for (const auto& item : list) {
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(item.transfer_id));

            ImGui::TableNextColumn();
            ImGui::Text("%s", item.filename.c_str());

            ImGui::TableNextColumn();
            ImGui::Text("%s", item.outgoing ? "Upload" : "Download");

            ImGui::TableNextColumn();
            ImGui::Text("%.2f MB", static_cast<double>(item.total_bytes) / (1024.0 * 1024.0));

            ImGui::TableNextColumn();
            const float prog = item.total_bytes > 0
                ? static_cast<float>(static_cast<double>(item.transferred_bytes) / static_cast<double>(item.total_bytes))
                : 1.0f;
            ImGui::ProgressBar(prog, ImVec2(140.0f, 0.0f));

            ImGui::TableNextColumn();
            if (!item.outgoing && item.status == TransferStatus::PendingApproval) {
                if (ImGui::Button("Accept")) app_.file_transfers().respond_to_offer(item.transfer_id, true);
                ImGui::SameLine();
                if (ImGui::Button("Reject")) app_.file_transfers().respond_to_offer(item.transfer_id, false);
            } else {
                const char* st_str = "In Progress";
                if (item.status == TransferStatus::PendingApproval) st_str = "Waiting Peer";
                else if (item.status == TransferStatus::Completed) st_str = "Completed";
                else if (item.status == TransferStatus::Rejected) st_str = "Rejected";
                else if (item.status == TransferStatus::Failed) st_str = "Failed";
                ImGui::Text("%s", st_str);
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
