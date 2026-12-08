#include "ui/ui_window.h"
#include "ui/i18n.h"
#include "common/win_utils.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace desklink {

void UiWindow::render_tab_topology() {
    auto cfg = app_.config_copy();
    const auto peers = app_.peer_manager().peers();
    const auto canvas_mons = app_.topology().all_canvas_monitors();
    const auto shared_edges = app_.topology().active_shared_edges();
    const PeerId focus = app_.active_focus_peer();

    ImGui::TextWrapped("%s", tr("topo.help"));
    ImGui::SetNextItemWidth(220.0f);
    ImGui::SliderFloat(tr_id("topo.canvas_zoom", "topo_canvas_zoom").c_str(),
                       &state_.canvas_zoom, 0.06f, 0.35f, "%.2fx");
    ImGui::SameLine();
    if (ImGui::Button(tr_id("topo.reset_view", "topo_reset_view").c_str())) {
        state_.canvas_zoom = 0.14f;
        state_.canvas_pan_x = 120.0f;
        state_.canvas_pan_y = 90.0f;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr_id("topo.clear_offline", "topo_clear_offline").c_str())) {
        const auto all_layouts = app_.topology().export_layouts();
        for (const auto& lay : all_layouts) {
            if (lay.peer_id == cfg.network.local_peer_id) continue;
            bool is_conn = false;
            for (const auto& p : peers) {
                if (p.id == lay.peer_id && p.state == PeerConnectionState::Connected) {
                    is_conn = true;
                    break;
                }
            }
            if (!is_conn) {
                app_.topology().remove_peer(lay.peer_id);
                if (state_.selected_peer == lay.peer_id) {
                    state_.selected_peer.clear();
                }
            }
        }
        app_.save_config();
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(tr_id("topo.magnetic_snap", "topo_magnetic_snap").c_str(),
                        &cfg.input.magnetic_snap_enabled)) {
        app_.update_config(cfg);
    }

    const ImVec2 canvas_p0 = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 canvas_sz(avail.x, std::max(240.0f, avail.y - 115.0f));
    const ImVec2 canvas_p1(canvas_p0.x + canvas_sz.x, canvas_p0.y + canvas_sz.y);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(canvas_p0, canvas_p1, IM_COL32(18, 22, 30, 255), 6.0f);
    dl->AddRect(canvas_p0, canvas_p1, IM_COL32(55, 65, 85, 255), 6.0f);
    dl->PushClipRect(canvas_p0, canvas_p1, true);

    // Subtle background grid
    const float grid_step = 40.0f;
    for (float x = fmodf(state_.canvas_pan_x, grid_step); x < canvas_sz.x; x += grid_step) {
        dl->AddLine(ImVec2(canvas_p0.x + x, canvas_p0.y), ImVec2(canvas_p0.x + x, canvas_p1.y), IM_COL32(32, 38, 50, 180));
    }
    for (float y = fmodf(state_.canvas_pan_y, grid_step); y < canvas_sz.y; y += grid_step) {
        dl->AddLine(ImVec2(canvas_p0.x, canvas_p0.y + y), ImVec2(canvas_p1.x, canvas_p0.y + y), IM_COL32(32, 38, 50, 180));
    }

    ImGui::InvisibleButton("TopologyCanvas", canvas_sz, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const ImGuiIO& io = ImGui::GetIO();

    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
        state_.canvas_pan_x += io.MouseDelta.x;
        state_.canvas_pan_y += io.MouseDelta.y;
    }
    if (hovered && io.MouseWheel != 0.0f) {
        state_.canvas_zoom = std::clamp(state_.canvas_zoom + io.MouseWheel * 0.015f, 0.06f, 0.35f);
    }

    static PeerId dragging_peer;
    static float drag_raw_x = 0.0f;
    static float drag_raw_y = 0.0f;

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        dragging_peer.clear();
        const float mx = (io.MousePos.x - canvas_p0.x - state_.canvas_pan_x) / state_.canvas_zoom;
        const float my = (io.MousePos.y - canvas_p0.y - state_.canvas_pan_y) / state_.canvas_zoom;
        for (const auto& cm : canvas_mons) {
            if (mx >= cm.cx && mx <= cm.cx + cm.cw && my >= cm.cy && my <= cm.cy + cm.ch) {
                dragging_peer = cm.peer_id;
                state_.selected_peer = cm.peer_id;
                if (auto lay = app_.topology().get_peer_layout(dragging_peer)) {
                    drag_raw_x = lay->canvas_x;
                    drag_raw_y = lay->canvas_y;
                }
                break;
            }
        }
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (!dragging_peer.empty()) {
            app_.broadcast_topology();
        }
        dragging_peer.clear();
    }
    if (!dragging_peer.empty() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        drag_raw_x += io.MouseDelta.x / state_.canvas_zoom;
        drag_raw_y += io.MouseDelta.y / state_.canvas_zoom;

        const bool use_snap = cfg.input.magnetic_snap_enabled && !io.KeyAlt;
        if (use_snap) {
            const auto [sx, sy] = app_.topology().snap_peer_position(dragging_peer, drag_raw_x, drag_raw_y, 45.0f);
            app_.topology().set_peer_position(dragging_peer, sx, sy);
        } else {
            app_.topology().set_peer_position(dragging_peer, drag_raw_x, drag_raw_y);
        }
    }

    // Draw monitors on canvas
    for (const auto& cm : canvas_mons) {
        const ImVec2 p0(canvas_p0.x + state_.canvas_pan_x + cm.cx * state_.canvas_zoom,
                        canvas_p0.y + state_.canvas_pan_y + cm.cy * state_.canvas_zoom);
        const ImVec2 p1(p0.x + cm.cw * state_.canvas_zoom,
                        p0.y + cm.ch * state_.canvas_zoom);

        const bool is_local = (cm.peer_id == cfg.network.local_peer_id);
        const bool is_focused = (cm.peer_id == focus);
        const bool is_selected = (cm.peer_id == state_.selected_peer);

        bool is_online = is_local;
        std::string label = is_local ? cfg.network.hostname : cm.peer_id;
        if (!is_local) {
            if (auto lay = app_.topology().get_peer_layout(cm.peer_id); lay && !lay->hostname.empty()) {
                label = lay->hostname;
            }
        }
        for (const auto& p : peers) {
            if (p.id == cm.peer_id) {
                is_online = (p.state == PeerConnectionState::Connected);
                if (!p.hostname.empty()) label = p.hostname;
                break;
            }
        }

        ImU32 fill = is_local ? IM_COL32(24, 68, 108, 220)
                              : (is_online ? IM_COL32(28, 86, 78, 220) : IM_COL32(55, 55, 65, 200));
        ImU32 border = is_focused ? IM_COL32(56, 189, 248, 255)
                                  : (is_selected ? IM_COL32(250, 204, 21, 255) : IM_COL32(110, 130, 160, 220));
        const float thick = is_focused ? 3.0f : 1.5f;

        dl->AddRectFilled(p0, p1, fill, 4.0f);
        dl->AddRect(p0, p1, border, 4.0f, 0, thick);

        char info_buf[128]{};
        std::snprintf(info_buf, sizeof(info_buf), "%s\n%dx%d (%u%%)",
                      label.c_str(), cm.os_rect.width, cm.os_rect.height,
                      static_cast<unsigned>((cm.os_rect.dpi * 100) / 96));
        dl->AddText(ImVec2(p0.x + 6.0f, p0.y + 6.0f), IM_COL32(240, 245, 255, 255), info_buf);
    }

    // Highlight active crossing edge segments with luminous cyan bar
    for (const auto& seg : shared_edges) {
        const ImVec2 a(canvas_p0.x + state_.canvas_pan_x + seg.cx1 * state_.canvas_zoom,
                       canvas_p0.y + state_.canvas_pan_y + seg.cy1 * state_.canvas_zoom);
        const ImVec2 b(canvas_p0.x + state_.canvas_pan_x + seg.cx2 * state_.canvas_zoom,
                       canvas_p0.y + state_.canvas_pan_y + seg.cy2 * state_.canvas_zoom);
        dl->AddLine(a, b, IM_COL32(34, 211, 238, 85), 8.0f);
        dl->AddLine(a, b, IM_COL32(103, 232, 249, 245), 3.0f);
    }

    dl->PopClipRect();

    // Selected peer controls footer
    ImGui::Spacing();
    if (!state_.selected_peer.empty()) {
        float sens = app_.topology().peer_sensitivity(state_.selected_peer);
        ImGui::SetNextItemWidth(180.0f);
        if (slider_float_debounced(tr_id("topo.peer_sensitivity", "topo_peer_sens").c_str(),
                                   &sens, 0.25f, 3.0f, "%.2fx", state_.slider_draft)) {
            app_.topology().set_peer_sensitivity(state_.selected_peer, sens);
            app_.save_config();
        }
        if (state_.selected_peer != cfg.network.local_peer_id) {
            bool sel_online = false;
            for (const auto& p : peers) {
                if (p.id == state_.selected_peer && p.state == PeerConnectionState::Connected) {
                    sel_online = true;
                    break;
                }
            }
            ImGui::BeginDisabled(!sel_online);
            ImGui::SameLine();
            if (ImGui::Button(tr_id("topo.switch_focus", "topo_switch_focus").c_str())) {
                app_.switch_focus_to_peer(state_.selected_peer);
            }
            ImGui::SameLine();
            if (ImGui::Button(tr_id("topo.lock", "topo_lock").c_str())) {
                app_.trigger_remote_action(state_.selected_peer, SystemActionType::LockWorkstation);
            }
            ImGui::SameLine();
            if (ImGui::Button(tr_id("topo.sleep", "topo_sleep").c_str())) {
                app_.trigger_remote_action(state_.selected_peer, SystemActionType::Sleep);
            }
            ImGui::SameLine();
            if (ImGui::Button(tr_id("topo.sas", "topo_sas").c_str())) {
                app_.trigger_remote_action(state_.selected_peer, SystemActionType::SendSAS);
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button(tr_id("topo.wol", "topo_wol").c_str())) {
                app_.trigger_wake_on_lan(state_.selected_peer);
            }
            if (!sel_online) {
                ImGui::SameLine();
                if (ImGui::Button(tr_id("topo.remove", "topo_remove").c_str())) {
                    app_.topology().remove_peer(state_.selected_peer);
                    state_.selected_peer.clear();
                    app_.save_config();
                }
            }
        }
    } else {
        ImGui::TextDisabled("%s", tr("topo.footer_hint"));
    }
}

} // namespace desklink
