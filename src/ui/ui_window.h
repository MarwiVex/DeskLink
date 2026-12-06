#pragma once

#include "core/desklink_app.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace desklink {

struct UiState {
    char manual_ip[64] = "192.168.1.";
    int manual_port = kDefaultRealtimePort;
    char manual_label[64] = "";
    char pairing_pin[32] = "";
    char send_file_path[512] = "";
    PeerId selected_peer;
    PeerId send_target_peer;
    float canvas_zoom = 0.14f;
    float canvas_pan_x = 120.0f;
    float canvas_pan_y = 90.0f;
    bool pin_initialized = false;
    bool devices_loaded = false;
    std::vector<AudioDeviceItem> cached_audio_devices;
    std::vector<ProcessAudioItem> cached_processes;
    uint64_t last_enum_ms = 0;
    std::string status_banner;
    void* main_hwnd = nullptr;

    struct SliderDraft {
        uint32_t active_id = 0;
        float float_val = 0.0f;
        int int_val = 0;
    } slider_draft;
};

/**
 * Shared ImGui slider debounce helpers: keeps drag edits smooth in local draft
 * state and returns true only once editing finishes (IsItemDeactivatedAfterEdit).
 */
bool slider_float_debounced(const char* label, float* v, float v_min, float v_max,
                            const char* format, UiState::SliderDraft& draft);
bool slider_int_debounced(const char* label, int* v, int v_min, int v_max,
                          const char* format, UiState::SliderDraft& draft);

/**
 * Win32 + DirectX 11 + Dear ImGui host window with System Tray support.
 * Zero GPU/CPU rendering when minimized to tray.
 */
class UiWindow {
public:
    explicit UiWindow(DeskLinkApp& app);
    ~UiWindow();

    int run(bool start_minimized);

private:
    void render_main_ui();

    void start_device_refresh_worker();
    void stop_device_refresh_worker();
    void refresh_devices_async();
    void sync_cached_devices();

    // Tab renderers (implemented in separate translation units)
    void render_tab_topology();
    void render_tab_audio();
    void render_tab_input();
    void render_tab_transfer();
    void render_tab_network();
    void render_tab_system();

    DeskLinkApp& app_;
    UiState state_;

    std::mutex devices_mutex_;
    std::condition_variable devices_cv_;
    std::vector<AudioDeviceItem> bg_audio_devices_;
    std::vector<ProcessAudioItem> bg_processes_;
    bool refresh_requested_ = false;
    bool bg_data_ready_ = false;
    std::atomic<bool> enum_in_flight_{false};
    std::atomic<bool> enum_stop_{false};
    std::thread enum_thread_;
};

} // namespace desklink
