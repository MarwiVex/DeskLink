#pragma once

#include "common/types.h"

#include <map>
#include <string>
#include <vector>

namespace desklink {

struct ManualPeerEntry {
    std::string ip;
    uint16_t port = kDefaultRealtimePort;
    std::string label;
};

struct InputSettings {
    uint32_t mouse_coalesce_us = 1000;      // 0 = raw immediate, 1000 = 1ms, 3000 = 3ms
    uint32_t edge_delay_ms = 60;            // Edge resistance time
    int32_t edge_push_px = 4;               // Extra push px required at edge
    int32_t dead_corner_px = 40;            // Corner exclusion zone
    bool wrap_around = false;
    bool sync_lock_keys = true;             // Sync Caps/Num/Scroll Lock
    bool hide_remote_cursor = true;
    bool transition_halo = true;
    bool gaming_relative_mode = false;
    bool magnetic_snap_enabled = true;
    bool touchpad_gestures_enabled = true;
    HotkeyBinding hotkey_cursor_lock{0x0002 | 0x0001, 'L'};     // Ctrl+Alt+L
    HotkeyBinding hotkey_gaming_mode{0x0002 | 0x0001, 'G'};     // Ctrl+Alt+G
    HotkeyBinding hotkey_mic_ptt{0x0002 | 0x0001, 'M'};         // Ctrl+Alt+M
    HotkeyBinding hotkey_lock_all{0x0002 | 0x0001, 'K'};        // Ctrl+Alt+K
    std::vector<HotkeyBinding> peer_hotkeys;                    // Ctrl+Alt+1..9
};

struct AudioSettings {
    bool enabled = true;
    bool hub_mode = true; // Receive from peers to main PC (plus optional matrix)
    AudioCaptureSource capture_source = AudioCaptureSource::SystemLoopback;
    uint32_t target_process_pid = 0;
    bool process_loopback_exclude = false;
    AudioCodecType default_codec = AudioCodecType::Opus;
    uint32_t sample_rate = 48000;           // 48000 or 96000
    uint8_t bit_depth = 16;                 // 16 or 24
    bool exclusive_mode = false;            // WASAPI Exclusive mode (with shared fallback)
    uint32_t frame_us = 10000;              // 2500, 5000, 10000, 20000
    uint32_t opus_bitrate_kbps = 256;
    uint32_t initial_jitter_ms = 20;
    bool vad_enabled = true;                // Automatic silence gating (DTX)
    float vad_threshold_dbfs = -70.0f;      // -70 dBFS default
    uint32_t vad_hold_ms = 200;             // Hold open 200 ms before gating
    bool comfort_noise_enabled = true;      // Subtle -85 dBFS comfort noise
    bool auto_ducking_follow_focus = false;
    float ducking_factor = 0.25f;           // Unfocused peer volume multiplier
    bool mic_enabled = false;
    bool mic_follow_focus = true;
    bool mic_ptt_only = false;
    std::string output_device_id;
    std::string mic_output_device_id;       // e.g. VB-Cable input
    std::map<PeerId, AudioRouteConfig> peer_routes;
};

struct TransferSettings {
    bool sync_clipboard = true;
    bool sync_images = true;
    bool sync_html_rtf = true;
    bool sync_files_copy_paste = true;
    bool drag_drop_enabled = true;
    uint32_t max_auto_clipboard_mb = 16;
    bool confirm_large_transfers = true;
    uint32_t confirm_threshold_mb = 50;
    uint32_t bulk_bandwidth_limit_mbps = 0; // 0 = unlimited
    std::string download_dir;
};

struct NetworkSettings {
    std::string local_peer_id;
    std::string hostname;
    std::string pairing_pin = "482910";
    uint16_t realtime_port = kDefaultRealtimePort;
    uint16_t discovery_port = kDefaultDiscoveryPort;
    uint16_t bulk_port = kDefaultBulkPort;
    bool auto_discovery = true;
    bool mdns_enabled = true;
    bool ipv6_enabled = true;
    bool tofu_require_pin_first_pair = true;
    bool dscp_qos = true;
    NetworkPreset preset = NetworkPreset::MixedLAN;
    std::vector<ManualPeerEntry> manual_peers;
};

struct AppConfig {
    NetworkSettings network;
    InputSettings input;
    AudioSettings audio;
    TransferSettings transfer;
    std::vector<PeerLayout> topology;
    bool start_minimized = false;
    std::string language = "es";

    void apply_preset(NetworkPreset preset);
    static AppConfig create_default();
    static std::string default_config_path();
    bool load(const std::string& path);
    bool save(const std::string& path) const;
};

} // namespace desklink
