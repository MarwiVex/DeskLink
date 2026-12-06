#include "ui/ui_window.h"
#include "ui/i18n.h"
#include "common/win_utils.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <mutex>

namespace desklink {

namespace {
struct HotkeyBindState {
    std::mutex mtx;
    int active_slot = -1; // 0=CursorLock, 1=Gaming, 2=MicPTT, 3=LockAll, 100+i=PeerHotkeys[i]
    bool has_result = false;
    bool accepted = false;
    HotkeyBinding binding{};
};

HotkeyBindState g_bind_state;
} // namespace

void UiWindow::render_tab_input() {
    auto cfg = app_.config_copy();
    bool changed = false;

    {
        std::lock_guard<std::mutex> lk(g_bind_state.mtx);
        if (g_bind_state.has_result) {
            if (g_bind_state.accepted) {
                switch (g_bind_state.active_slot) {
                case 0: cfg.input.hotkey_cursor_lock = g_bind_state.binding; break;
                case 1: cfg.input.hotkey_gaming_mode = g_bind_state.binding; break;
                case 2: cfg.input.hotkey_mic_ptt = g_bind_state.binding; break;
                case 3: cfg.input.hotkey_lock_all = g_bind_state.binding; break;
                default:
                    if (g_bind_state.active_slot >= 100) {
                        const size_t idx = static_cast<size_t>(g_bind_state.active_slot - 100);
                        if (idx < 9) {
                            if (cfg.input.peer_hotkeys.size() <= idx) {
                                cfg.input.peer_hotkeys.resize(9);
                            }
                            cfg.input.peer_hotkeys[idx] = g_bind_state.binding;
                        }
                    }
                    break;
                }
                changed = true;
            }
            g_bind_state.has_result = false;
            g_bind_state.active_slot = -1;
        }
    }

    ImGui::SeparatorText(tr("input.sec_mouse"));
    int coalesce_us = static_cast<int>(cfg.input.mouse_coalesce_us);
    if (slider_int_debounced(tr_id("input.coalesce_us", "input_coalesce").c_str(),
                             &coalesce_us, 0, 5000, "%d us", state_.slider_draft)) {
        cfg.input.mouse_coalesce_us = static_cast<uint32_t>(coalesce_us);
        changed = true;
    }
    ImGui::TextDisabled("%s", tr("input.coalesce_hint"));

    bool gaming = app_.is_gaming_mode();
    if (ImGui::Checkbox(tr_id("input.gaming_mode", "input_gaming").c_str(), &gaming)) {
        app_.set_gaming_mode(gaming);
        cfg.input.gaming_relative_mode = gaming;
        changed = true;
    }
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("input.touchpad_gestures", "input_touchpad").c_str(),
                               &cfg.input.touchpad_gestures_enabled);

    ImGui::SeparatorText(tr("input.sec_edges"));
    int delay_ms = static_cast<int>(cfg.input.edge_delay_ms);
    int push_px = cfg.input.edge_push_px;
    int dead_px = cfg.input.dead_corner_px;

    if (slider_int_debounced(tr_id("input.edge_delay", "input_edge_delay").c_str(),
                             &delay_ms, 0, 300, "%d ms", state_.slider_draft)) {
        cfg.input.edge_delay_ms = static_cast<uint32_t>(delay_ms);
        changed = true;
    }
    if (slider_int_debounced(tr_id("input.edge_push", "input_edge_push").c_str(),
                             &push_px, 0, 40, "%d px", state_.slider_draft)) {
        cfg.input.edge_push_px = push_px;
        changed = true;
    }
    if (slider_int_debounced(tr_id("input.dead_corner", "input_dead_corner").c_str(),
                             &dead_px, 0, 120, "%d px", state_.slider_draft)) {
        cfg.input.dead_corner_px = dead_px;
        changed = true;
    }

    changed |= ImGui::Checkbox(tr_id("input.magnetic_snap", "input_mag_snap").c_str(), &cfg.input.magnetic_snap_enabled);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("input.wrap_around", "input_wrap_around").c_str(), &cfg.input.wrap_around);
    changed |= ImGui::Checkbox(tr_id("input.sync_locks", "input_sync_locks").c_str(), &cfg.input.sync_lock_keys);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr_id("input.hide_remote_cursor", "input_hide_cursor").c_str(), &cfg.input.hide_remote_cursor);
    changed |= ImGui::Checkbox(tr_id("input.transition_halo", "input_halo").c_str(), &cfg.input.transition_halo);

    ImGui::SeparatorText(tr("input.sec_hotkeys"));

    int active_slot_copy = -1;
    {
        std::lock_guard<std::mutex> lk(g_bind_state.mtx);
        active_slot_copy = g_bind_state.active_slot;
    }

    const float col_x = std::max(260.0f, ImGui::GetFontSize() * 19.5f);
    auto render_bind_row = [&](int slot, const char* label, const HotkeyBinding& hb) {
        ImGui::PushID(slot);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(col_x);
        const std::string btn_text = (active_slot_copy == slot)
            ? std::string(tr("input.press_key"))
            : format_hotkey_label(hb);
        const std::string btn_label = btn_text + "###bind_btn";
        if (ImGui::Button(btn_label.c_str(), ImVec2(240.0f, 0.0f))) {
            {
                std::lock_guard<std::mutex> lk(g_bind_state.mtx);
                g_bind_state.active_slot = slot;
                g_bind_state.has_result = false;
            }
            app_.input_hook().start_hotkey_capture([](bool accepted, HotkeyBinding binding) {
                std::lock_guard<std::mutex> lk(g_bind_state.mtx);
                g_bind_state.accepted = accepted;
                g_bind_state.binding = binding;
                g_bind_state.has_result = true;
            });
        }
        ImGui::PopID();
    };

    render_bind_row(0, tr("input.hk_cursor_lock"), cfg.input.hotkey_cursor_lock);
    render_bind_row(1, tr("input.hk_gaming_mode"), cfg.input.hotkey_gaming_mode);
    render_bind_row(2, tr("input.hk_mic_ptt"), cfg.input.hotkey_mic_ptt);
    render_bind_row(3, tr("input.hk_lock_all"), cfg.input.hotkey_lock_all);

    for (size_t i = 0; i < 9; ++i) {
        char lbl[64]{};
        std::snprintf(lbl, sizeof(lbl), tr("input.hk_focus_slot"), i + 1);
        const HotkeyBinding hb = (i < cfg.input.peer_hotkeys.size())
            ? cfg.input.peer_hotkeys[i]
            : HotkeyBinding{0x0002 | 0x0001, static_cast<uint32_t>('1' + i)};
        render_bind_row(100 + static_cast<int>(i), lbl, hb);
    }
    ImGui::TextDisabled("%s", tr("input.hk_emergency"));

    if (changed) {
        app_.update_config(cfg);
    }
}

} // namespace desklink
