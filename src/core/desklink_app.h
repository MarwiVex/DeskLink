#pragma once

#include "audio/audio_engine.h"
#include "common/config.h"
#include "input/cursor_overlay.h"
#include "input/input_hook.h"
#include "input/input_injector.h"
#include "network/peer_manager.h"
#include "topology/topology_engine.h"
#include "transfer/clipboard_sync.h"
#include "transfer/file_transfer.h"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace desklink {

/**
 * Central application orchestrator tying together:
 * - P2P Mesh & Crypto
 * - Free 2D Multi-Monitor Topology
 * - Low-latency Input Hook & FIFO Injector
 * - LAN Audio Matrix
 * - Clipboard & File Transfer
 * - Synchronized System Actions & Wake-on-LAN
 */
class DeskLinkApp {
public:
    DeskLinkApp() = default;
    ~DeskLinkApp();

    bool start(const std::string& config_path, bool headless = false);
    void stop();

    void save_config() const;
    void broadcast_topology();
    AppConfig config_copy() const;
    void update_config(const AppConfig& new_cfg);
    void apply_network_preset(NetworkPreset preset);

    // Topology & peers
    TopologyEngine& topology() { return topology_; }
    PeerManager& peer_manager() { return peers_; }
    AudioEngine& audio() { return audio_; }
    FileTransferManager& file_transfers() { return transfers_; }

    PeerId active_focus_peer() const;
    void switch_focus_to_peer(const PeerId& peer_id, int32_t entry_x = 0, int32_t entry_y = 0);
    void return_focus_local();

    bool is_cursor_locked() const { return cursor_locked_.load(std::memory_order_acquire); }
    void set_cursor_locked(bool locked);

    bool is_gaming_mode() const { return gaming_mode_.load(std::memory_order_acquire); }
    void set_gaming_mode(bool enabled);

    // Actions & transfers
    void connect_manual_peer(const std::string& ip, uint16_t port, const std::string& label);
    void send_files_to_peer(const PeerId& target, const std::vector<std::string>& paths, bool is_drag_drop);
    void trigger_lock_all();
    void trigger_remote_action(const PeerId& target, SystemActionType action);
    bool trigger_wake_on_lan(const PeerId& target);

    // Drag-and-drop bridge
    void begin_edge_drag(const std::vector<std::string>& file_paths);
    void cancel_edge_drag();

private:
    void on_realtime_msg(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame);
    void on_control_msg(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame);
    void on_bulk_msg(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame);
    void on_peer_state(const PeerId& peer_id, const PeerRuntimeInfo& info);

    // Local input callbacks
    void handle_local_mouse_move(int32_t x, int32_t y, int32_t dx, int32_t dy, uint64_t ts_us);
    void handle_local_mouse_raw(int32_t dx, int32_t dy, uint64_t ts_us);
    void handle_local_mouse_button(uint8_t button, bool down, int32_t x, int32_t y);
    void handle_local_mouse_wheel(bool horizontal, int32_t delta);
    void handle_local_key(uint16_t vk, uint16_t scan, bool down, bool extended);

    mutable std::mutex cfg_mutex_;
    AppConfig config_;
    std::string config_path_;
    bool headless_ = false;

    TopologyEngine topology_;
    PeerManager peers_;
    InputHook input_hook_;
    InputInjector input_injector_;
    CursorOverlay overlay_;
    AudioEngine audio_;
    ClipboardSync clipboard_;
    FileTransferManager transfers_;

    mutable std::mutex focus_mutex_;
    PeerId active_peer_; // == local_peer_id when controlling local PC
    int32_t remote_cursor_x_ = 0;
    int32_t remote_cursor_y_ = 0;
    std::atomic<uint32_t> mouse_seq_{1};
    std::atomic<bool> cursor_locked_{false};
    std::atomic<bool> gaming_mode_{false};
    std::atomic<bool> running_{false};

    std::mutex drag_mutex_;
    std::vector<std::string> pending_drag_files_;
};

} // namespace desklink
