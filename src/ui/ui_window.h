#pragma once

#include "core/desklink_app.h"

#include <string>

namespace desklink {

struct UiState {
    char manual_ip[64] = "192.168.1.";
    int manual_port = kDefaultRealtimePort;
    char manual_label[64] = "";
    char pairing_pin[32] = "";
    char send_file_path[512] = "";
    PeerId selected_peer;
    float canvas_zoom = 0.14f;
    float canvas_pan_x = 120.0f;
    float canvas_pan_y = 90.0f;
    bool pin_initialized = false;
    std::vector<AudioDeviceItem> cached_audio_devices;
    std::vector<ProcessAudioItem> cached_processes;
    uint64_t last_enum_ms = 0;
    std::string status_banner;
};

/**
 * Win32 + DirectX 11 + Dear ImGui host window with System Tray support.
 * Zero GPU/CPU rendering when minimized to tray.
 */
class UiWindow {
public:
    explicit UiWindow(DeskLinkApp& app);
    ~UiWindow() = default;

    int run(bool start_minimized);

private:
    void render_main_ui();

    // Tab renderers (implemented in separate translation units)
    void render_tab_topology();
    void render_tab_audio();
    void render_tab_input();
    void render_tab_transfer();
    void render_tab_network();
    void render_tab_system();

    DeskLinkApp& app_;
    UiState state_;
};

} // namespace desklink
