#include "ui/ui_window.h"

#include <imgui.h>

namespace desklink {

void UiWindow::render_tab_input() {
    auto cfg = app_.config_copy();
    bool changed = false;

    ImGui::SeparatorText("Mouse & Polling Rate Optimization");
    int coalesce_us = static_cast<int>(cfg.input.mouse_coalesce_us);
    if (ImGui::SliderInt("High-Polling Coalescing Window (us)", &coalesce_us, 0, 5000, "%d us")) {
        cfg.input.mouse_coalesce_us = static_cast<uint32_t>(coalesce_us);
        changed = true;
    }
    ImGui::TextDisabled("0 us = immediate raw packets (Ethernet); 1000-2500 us = coalesces 1000Hz-4000Hz mice for Wi-Fi.");

    bool gaming = app_.is_gaming_mode();
    if (ImGui::Checkbox("Gaming / 3D Relative Raw Input Mode (Ctrl+Alt+G)", &gaming)) {
        app_.set_gaming_mode(gaming);
        cfg.input.gaming_relative_mode = gaming;
        changed = true;
    }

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

    changed |= ImGui::Checkbox("Wrap-Around at Outer Screen Edges", &cfg.input.wrap_around);
    changed |= ImGui::Checkbox("Sync Caps Lock / Num Lock / Scroll Lock", &cfg.input.sync_lock_keys);
    changed |= ImGui::Checkbox("Hide Inactive Remote Cursor", &cfg.input.hide_remote_cursor);
    changed |= ImGui::Checkbox("Show Glowing Halo on Screen Transition", &cfg.input.transition_halo);

    ImGui::SeparatorText("Global Hotkeys");
    ImGui::BulletText("Ctrl + Alt + 1..9 : Jump focus to Local (1) or Remote Peer (2..9)");
    ImGui::BulletText("Ctrl + Alt + Home : Emergency return focus to Local PC");
    ImGui::BulletText("Ctrl + Alt + L    : Toggle Cursor Lock");
    ImGui::BulletText("Ctrl + Alt + G    : Toggle Gaming Relative Raw Input Mode");
    ImGui::BulletText("Ctrl + Alt + M    : Push-to-Talk Microphone");
    ImGui::BulletText("Ctrl + Alt + K    : Lock All Connected PCs");

    if (changed) {
        app_.update_config(cfg);
    }
}

} // namespace desklink
