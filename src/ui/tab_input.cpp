#include "ui/ui_window.h"
#include "common/win_utils.h"

#include <imgui.h>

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
                        if (idx < cfg.input.peer_hotkeys.size()) {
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

    ImGui::SeparatorText("Mouse, Touchpad & Polling Rate Optimization");
    int coalesce_us = static_cast<int>(cfg.input.mouse_coalesce_us);
    if (ImGui::SliderInt("High-Polling Coalescing Window (us)", &coalesce_us, 0, 5000, "%d us")) {
        cfg.input.mouse_coalesce_us = static_cast<uint32_t>(coalesce_us);
        changed = true;
    }
    ImGui::TextDisabled("0 us = immediate raw packets (Ethernet); 1000-2500 us = coalesces 1000Hz-4000Hz mice for Wi-Fi.");

    bool gaming = app_.is_gaming_mode();
    if (ImGui::Checkbox("Gaming / 3D Relative Raw Input Mode", &gaming)) {
        app_.set_gaming_mode(gaming);
        cfg.input.gaming_relative_mode = gaming;
        changed = true;
    }
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Precision Touchpad Gestures (3/4-Finger)", &cfg.input.touchpad_gestures_enabled);

    ImGui::SeparatorText("Screen Edges & Transitions");
    int delay_ms = static_cast<int>(cfg.input.edge_delay_ms);
    int push_px = cfg.input.edge_push_px;
    int dead_px = cfg.input.dead_corner_px;

    if (ImGui::SliderInt("Edge Resistance Delay (ms)", &delay_ms, 0, 300)) {
        cfg.input.edge_delay_ms = static_cast<uint32_t>(delay_ms);
        changed = true;
    }
    if (ImGui::SliderInt("Edge Push Distance (px)", &push_px, 0, 40)) {
        cfg.input.edge_push_px = push_px;
        changed = true;
    }
    if (ImGui::SliderInt("Dead Corner Exclusion Zone (px)", &dead_px, 0, 120)) {
        cfg.input.dead_corner_px = dead_px;
        changed = true;
    }

    changed |= ImGui::Checkbox("Magnetic Edge Snapping in Topology 2D", &cfg.input.magnetic_snap_enabled);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Wrap-Around at Outer Screen Edges", &cfg.input.wrap_around);
    changed |= ImGui::Checkbox("Sync Caps Lock / Num Lock / Scroll Lock", &cfg.input.sync_lock_keys);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Hide Inactive Remote Cursor (1x1 Clip)", &cfg.input.hide_remote_cursor);
    changed |= ImGui::Checkbox("Show Glowing Halo on Screen Transition", &cfg.input.transition_halo);

    ImGui::SeparatorText("Interactive Global Hotkeys (Click to Bind Key or Mouse XButton1/2)");

    int active_slot_copy = -1;
    {
        std::lock_guard<std::mutex> lk(g_bind_state.mtx);
        active_slot_copy = g_bind_state.active_slot;
    }

    auto render_bind_row = [&](int slot, const char* label, const HotkeyBinding& hb) {
        ImGui::PushID(slot);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%-32s", label);
        ImGui::SameLine(260.0f);
        const std::string btn_text = (active_slot_copy == slot)
            ? "Press key / XButton (Esc cancels)..."
            : format_hotkey_label(hb);
        if (ImGui::Button(btn_text.c_str(), ImVec2(240.0f, 0.0f))) {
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

    render_bind_row(0, "Toggle Cursor Lock", cfg.input.hotkey_cursor_lock);
    render_bind_row(1, "Toggle Gaming Relative Mode", cfg.input.hotkey_gaming_mode);
    render_bind_row(2, "Push-to-Talk Microphone", cfg.input.hotkey_mic_ptt);
    render_bind_row(3, "Lock All Connected PCs", cfg.input.hotkey_lock_all);

    const size_t max_peer_slots = std::min<size_t>(cfg.input.peer_hotkeys.size(), 4);
    for (size_t i = 0; i < max_peer_slots; ++i) {
        char lbl[48]{};
        std::snprintf(lbl, sizeof(lbl), "Focus Slot #%zu (1=Local)", i + 1);
        render_bind_row(100 + static_cast<int>(i), lbl, cfg.input.peer_hotkeys[i]);
    }
    ImGui::TextDisabled("Ctrl + Alt + Home : Always active emergency return focus to Local PC.");

    if (changed) {
        app_.update_config(cfg);
    }
}

} // namespace desklink
