#pragma once

#include "audio/audio_engine.h"
#include "common/config.h"
#include "crypto/identity_store.h"
#include "input/cursor_overlay.h"
#include "input/input_hook.h"
#include "input/input_injector.h"
#include "network/network_monitor.h"
#include "network/peer_manager.h"
#include "topology/topology_engine.h"
#include "transfer/clipboard_sync.h"
#include "transfer/edge_drag_drop.h"
#include "transfer/file_transfer.h"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace desklink {

/**
 * Central application orchestrator (v2):
 * - TOFU IdentityStore + Dual-Stack P2P Mesh
 * - Free 2D Multi-Monitor Topology + Edge Drag & Drop strips
 * - Low-latency Input Hook + 1x1 ClipCursor confinement + Touchpad Gestures + FIFO Injector
 * - LAN Audio Matrix (Opus FEC, 24-bit/96kHz, Exclusive, VAD/DTX, E2E Latency)
 * - SystemEventMonitor (Sleep/Resume, IP changes, Display/DPI hotplug)
 */
class DeskLinkApp {
public:
    DeskLinkApp() = default;
    ~DeskLinkApp();

    bool start(const std::string& config_path, bool headless = false);
    void stop();

    void save_config() const;
    void broadcast_topology();
    void refresh_local_monitors();
    AppConfig config_copy() const;
    void update_config(const AppConfig& new_cfg);
    void apply_network_preset(NetworkPreset preset);

    TopologyEngine& topology() { return topology_; }
    PeerManager& peer_manager() { return peers_; }
    AudioEngine& audio() { return audio_; }
    FileTransferManager& file_transfers() { return transfers_; }
    IdentityStore& identity_store() { return identity_; }
    InputHook& input_hook() { return input_hook_; }

    PeerId active_focus_peer() const;
    void switch_focus_to_peer(const PeerId& peer_id,
                              int32_t entry_x = 0,
                              int32_t entry_y = 0,
                              bool has_entry_coords = false);
    void return_focus_local(int32_t restore_x = 0, int32_t restore_y = 0, bool restore_pos = false);

    bool is_cursor_locked() const { return cursor_locked_.load(std::memory_order_acquire); }
    void set_cursor_locked(bool locked);

    bool is_gaming_mode() const { return gaming_mode_.load(std::memory_order_acquire); }
    void set_gaming_mode(bool enabled);

    void connect_manual_peer(const std::string& ip, uint16_t port, const std::string& label);
    void send_files_to_peer(const PeerId& target, const std::vector<std::string>& paths, bool is_drag_drop);
    void trigger_lock_all();
    void trigger_remote_action(const PeerId& target, SystemActionType action);
    bool trigger_wake_on_lan(const PeerId& target);

    void begin_edge_drag(const std::vector<std::string>& file_paths);
    void cancel_edge_drag();

private:
    void on_realtime_msg(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame);
    void on_control_msg(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame);
    void on_bulk_msg(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame);
    void on_peer_state(const PeerId& peer_id, const PeerRuntimeInfo& info);
    void refresh_edge_strips();
    void sync_topology_connected_peers();

    void handle_local_mouse_move(int32_t x, int32_t y, int32_t dx, int32_t dy, uint64_t ts_us);
    void handle_local_mouse_raw(int32_t dx, int32_t dy, uint64_t ts_us);
    void handle_local_mouse_button(uint8_t button, bool down, int32_t x, int32_t y);
    void handle_local_mouse_wheel(bool horizontal, int32_t delta);
    void handle_local_key(uint16_t vk, uint16_t scan, bool down, bool extended);
    void handle_local_key_msg(const KeyEventMsg& msg);
    void handle_local_touchpad_gesture(TouchpadGestureType gesture);

    mutable std::mutex cfg_mutex_;
    AppConfig config_;
    std::string config_path_;
    bool headless_ = false;

    IdentityStore identity_;
    TopologyEngine topology_;
    PeerManager peers_;
    SystemEventMonitor sys_events_;
    InputHook input_hook_;
    InputInjector input_injector_;
    CursorOverlay overlay_;
    AudioEngine audio_;
    ClipboardSync clipboard_;
    FileTransferManager transfers_;
    EdgeDragDropManager edge_dnd_;

    mutable std::mutex focus_mutex_;
    PeerId active_peer_;
    PeerId remote_controlling_peer_;
    int32_t remote_cursor_x_ = 0;
    int32_t remote_cursor_y_ = 0;
    float rem_dx_ = 0.0f;
    float rem_dy_ = 0.0f;
    bool has_pre_capture_ = false;
    int32_t pre_capture_x_ = 0;
    int32_t pre_capture_y_ = 0;
    std::map<PeerId, uint32_t> last_rx_mouse_seq_;
    std::map<PeerId, uint64_t> last_audio_metrics_us_;
    std::atomic<uint32_t> mouse_seq_{1};
    std::atomic<bool> cursor_locked_{false};
    std::atomic<bool> gaming_mode_{false};
    std::atomic<bool> running_{false};

    std::mutex drag_mutex_;
    std::vector<std::string> pending_drag_files_;
};

} // namespace desklink
