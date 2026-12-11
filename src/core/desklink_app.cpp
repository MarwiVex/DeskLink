#include "core/desklink_app.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "common/logger.h"
#include "common/win_utils.h"
#include "protocol/serializer.h"
#include "service/win_service.h"
#include "topology/monitor_info.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <set>

namespace desklink {

namespace fs = std::filesystem;

namespace {
const MonitorRect* find_nearest_monitor(const std::vector<MonitorRect>& monitors, int32_t x, int32_t y) {
    if (monitors.empty()) return nullptr;
    const MonitorRect* best = &monitors[0];
    int64_t best_d2 = std::numeric_limits<int64_t>::max();
    for (const auto& m : monitors) {
        const int32_t cx = std::clamp(x, m.x, m.x + m.width - 1);
        const int32_t cy = std::clamp(y, m.y, m.y + m.height - 1);
        const int64_t dx = x - cx;
        const int64_t dy = y - cy;
        const int64_t d2 = dx * dx + dy * dy;
        if (d2 < best_d2) {
            best_d2 = d2;
            best = &m;
        }
    }
    return best;
}
} // namespace

DeskLinkApp::~DeskLinkApp() {
    stop();
}

bool DeskLinkApp::start(const std::string& config_path, bool headless) {
    stop();
    config_path_ = config_path;
    headless_ = headless;

    config_ = AppConfig::create_default();
    config_.load(config_path_);
    if (config_.network.local_peer_id.empty()) {
        config_ = AppConfig::create_default();
    }
    config_.network.hostname = get_local_hostname();
    {
        std::lock_guard<std::mutex> fl(focus_mutex_);
        active_peer_ = config_.network.local_peer_id;
        remote_controlling_peer_.clear();
    }
    gaming_mode_.store(config_.input.gaming_relative_mode, std::memory_order_relaxed);

    const std::string id_dir = fs::path(utf8_to_wide(config_path_)).has_parent_path()
        ? wide_to_utf8(fs::path(utf8_to_wide(config_path_)).parent_path().wstring())
        : get_exe_dir();
    if (!identity_.init(id_dir)) {
        log_error("Failed to initialize identity store in " + id_dir);
    }

    const auto local_mons = enumerate_local_monitors();
    topology_.set_local_peer(config_.network.local_peer_id, config_.network.hostname, local_mons);
    if (!config_.topology.empty()) {
        topology_.load_layouts(config_.topology);
    }

    if (!peers_.start(
            config_.network, local_mons, &identity_,
            [this](const PeerId& f, MsgType t, const std::vector<uint8_t>& fr) { on_realtime_msg(f, t, fr); },
            [this](const PeerId& f, MsgType t, const std::vector<uint8_t>& fr) { on_control_msg(f, t, fr); },
            [this](const PeerId& f, MsgType t, const std::vector<uint8_t>& fr) { on_bulk_msg(f, t, fr); },
            [this](const PeerId& pid, const PeerRuntimeInfo& info) { on_peer_state(pid, info); })) {
        return false;
    }
    sync_topology_connected_peers();
    peers_.set_bulk_bandwidth_limit_mbps(config_.transfer.bulk_bandwidth_limit_mbps);

    for (const auto& mp : config_.network.manual_peers) {
        peers_.connect_manual_peer(mp.ip, mp.port);
    }

    input_injector_.start();
    if (!headless_) {
        overlay_.start();

        InputHookCallbacks hook_cb;
        hook_cb.on_mouse_move = [this](int32_t x, int32_t y, int32_t dx, int32_t dy, uint64_t ts) {
            handle_local_mouse_move(x, y, dx, dy, ts);
        };
        hook_cb.on_mouse_raw_delta = [this](int32_t dx, int32_t dy, uint64_t ts) {
            handle_local_mouse_raw(dx, dy, ts);
        };
        hook_cb.on_mouse_button = [this](uint8_t btn, bool down, int32_t x, int32_t y) {
            handle_local_mouse_button(btn, down, x, y);
        };
        hook_cb.on_mouse_wheel = [this](bool horiz, int32_t delta) {
            handle_local_mouse_wheel(horiz, delta);
        };
        hook_cb.on_key = [this](uint16_t vk, uint16_t scan, bool down, bool ext) {
            handle_local_key(vk, scan, down, ext);
        };
        hook_cb.on_key_msg = [this](const KeyEventMsg& msg) {
            handle_local_key_msg(msg);
        };
        hook_cb.on_touchpad_gesture = [this](TouchpadGestureType g) {
            handle_local_touchpad_gesture(g);
        };
        hook_cb.on_peer_hotkey = [this](int idx) {
            if (idx <= 0) {
                return_focus_local();
                return;
            }
            const auto all_peers = peers_.peers();
            if (idx - 1 < static_cast<int>(all_peers.size())) {
                const auto& target = all_peers[static_cast<size_t>(idx - 1)];
                if (target.state == PeerConnectionState::Connected) {
                    switch_focus_to_peer(target.id, 0, 0, false);
                }
            }
        };
        hook_cb.on_toggle_cursor_lock = [this]() {
            set_cursor_locked(!is_cursor_locked());
        };
        hook_cb.on_toggle_gaming_mode = [this]() {
            set_gaming_mode(!is_gaming_mode());
        };
        hook_cb.on_lock_all_hotkey = [this]() {
            trigger_lock_all();
        };
        hook_cb.on_mic_ptt = [this](bool pressed) {
            audio_.set_mic_ptt_pressed(pressed);
        };

        input_hook_.start(config_.input, std::move(hook_cb));

        clipboard_.start(config_.transfer, {
            [this](const ClipboardPayloadMsg& msg) {
                const auto frame = serialize(msg);
                for (const auto& p : peers_.peers()) {
                    if (p.state == PeerConnectionState::Connected) {
                        bool sent = peers_.send_bulk(p.id, frame);
                        if (!sent && frame.size() <= 512 * 1024) {
                            sent = peers_.send_control(p.id, frame);
                        }
                        if (!sent) {
                            log_warn("ClipboardSync: failed to deliver payload (" +
                                     std::to_string(frame.size()) + " B) to peer " + p.id);
                        }
                    }
                }
            },
            [this](const std::vector<std::string>& paths) {
                const PeerId target = active_focus_peer();
                if (target != config_.network.local_peer_id) {
                    send_files_to_peer(target, paths, false);
                } else {
                    for (const auto& p : peers_.peers()) {
                        if (p.state == PeerConnectionState::Connected) {
                            send_files_to_peer(p.id, paths, false);
                        }
                    }
                }
            }
        });

        edge_dnd_.start([this](const PeerId& target_peer, int32_t /*drop_x*/, int32_t /*drop_y*/, const std::vector<std::string>& paths) {
            {
                std::lock_guard<std::mutex> lock(cfg_mutex_);
                if (!config_.transfer.drag_drop_enabled) return;
            }
            bool target_connected = false;
            for (const auto& p : peers_.peers()) {
                if (p.id == target_peer && p.state == PeerConnectionState::Connected) {
                    target_connected = true;
                    break;
                }
            }
            if (!target_connected) return;
            begin_edge_drag(paths);
            switch_focus_to_peer(target_peer, 0, 0, false);
        });
        refresh_edge_strips();

        sys_events_.start({
            [this]() {
                log_info("System suspending -> returning focus to local");
                return_focus_local();
            },
            [this]() {
                log_info("System resumed -> resetting network & reconnecting peers");
                peers_.reset_network(true);
            },
            [this]() {
                peers_.reset_network(false);
            },
            [this]() {
                refresh_local_monitors();
            }
        });
    }

    audio_.set_local_peer_id(config_.network.local_peer_id);
    audio_.start(
        config_.audio,
        [this](const PeerId& target, const AudioFrameMsg& frame) {
            peers_.send_realtime(target, serialize(frame));
        },
        [this](const PeerId& from) {
            peers_.record_fec_recovery(from);
        });

    transfers_.init(
        config_.transfer,
        [this](const PeerId& target, const std::vector<uint8_t>& frame) {
            return peers_.send_bulk(target, frame);
        },
        [this](const PeerId& /*from*/, const std::vector<std::string>& saved_paths, bool is_dnd) {
            clipboard_.set_local_file_drop(saved_paths);
            if (is_dnd && !headless_) {
                edge_dnd_.trigger_received_drop(saved_paths);
            }
            log_info("Received file(s) ready to paste/drop: " + saved_paths.front());
        });

    running_.store(true, std::memory_order_release);
    save_config();
    return true;
}

void DeskLinkApp::stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    return_focus_local();
    save_config();
    sys_events_.stop();
    edge_dnd_.stop();
    clipboard_.stop();
    input_hook_.stop();
    overlay_.stop();
    audio_.stop();
    input_injector_.stop();
    peers_.stop();
}

void DeskLinkApp::save_config() const {
    AppConfig copy;
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        copy = config_;
    }
    copy.topology = topology_.export_layouts();
    copy.save(config_path_);
}

void DeskLinkApp::broadcast_topology() {
    TopologyUpdateMsg upd;
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        upd.peer_id = config_.network.local_peer_id;
    }
    upd.monitors = enumerate_local_monitors();
    upd.layouts = topology_.export_layouts();
    peers_.broadcast_control(serialize(upd));
    refresh_edge_strips();
    save_config();
}

void DeskLinkApp::refresh_local_monitors() {
    const auto mons = enumerate_local_monitors();
    std::string local_id, hostname;
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        local_id = config_.network.local_peer_id;
        hostname = config_.network.hostname;
    }
    topology_.set_local_peer(local_id, hostname, mons);
    peers_.update_local_monitors(mons);
    broadcast_topology();
    log_info("Display/DPI change detected -> updated monitors & notified peers");
}

void DeskLinkApp::sync_topology_connected_peers() {
    std::set<PeerId> connected;
    for (const auto& p : peers_.peers()) {
        if (p.state == PeerConnectionState::Connected) {
            connected.insert(p.id);
        }
    }
    topology_.set_connected_peers(connected);
}

void DeskLinkApp::refresh_edge_strips() {
    if (headless_) return;
    std::string local_id;
    bool dnd_on = true;
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        local_id = config_.network.local_peer_id;
        dnd_on = config_.transfer.drag_drop_enabled;
    }
    if (!dnd_on) {
        edge_dnd_.update_edge_strips(local_id, {});
        return;
    }
    edge_dnd_.update_edge_strips(local_id, topology_.active_shared_edges());
}

AppConfig DeskLinkApp::config_copy() const {
    std::lock_guard<std::mutex> lock(cfg_mutex_);
    AppConfig c = config_;
    c.topology = topology_.export_layouts();
    return c;
}

void DeskLinkApp::update_config(const AppConfig& new_cfg) {
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        config_ = new_cfg;
    }
    input_hook_.update_settings(new_cfg.input);
    audio_.apply_settings(new_cfg.audio);
    clipboard_.update_settings(new_cfg.transfer);
    transfers_.update_settings(new_cfg.transfer);
    peers_.update_settings(new_cfg.network);
    peers_.set_bulk_bandwidth_limit_mbps(new_cfg.transfer.bulk_bandwidth_limit_mbps);
    refresh_edge_strips();
    save_config();
}

void DeskLinkApp::apply_network_preset(NetworkPreset preset) {
    AppConfig c = config_copy();
    c.apply_preset(preset);
    update_config(c);
}

PeerId DeskLinkApp::active_focus_peer() const {
    std::lock_guard<std::mutex> lock(focus_mutex_);
    return active_peer_;
}

void DeskLinkApp::set_cursor_locked(bool locked) {
    cursor_locked_.store(locked, std::memory_order_release);
    log_info(locked ? "Cursor locked to active screen" : "Cursor unlocked");
}

void DeskLinkApp::set_gaming_mode(bool enabled) {
    gaming_mode_.store(enabled, std::memory_order_release);
    std::lock_guard<std::mutex> lock(cfg_mutex_);
    config_.input.gaming_relative_mode = enabled;
    log_info(enabled ? "Gaming Relative Raw Input mode ON" : "Gaming Relative mode OFF");
}

void DeskLinkApp::switch_focus_to_peer(const PeerId& peer_id,
                                       int32_t entry_x,
                                       int32_t entry_y,
                                       bool has_entry_coords) {
    std::string local_id;
    bool sync_locks = true;
    bool hide_cur = true;
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        local_id = config_.network.local_peer_id;
        sync_locks = config_.input.sync_lock_keys;
        hide_cur = config_.input.hide_remote_cursor;
    }

    topology_.reset_edge_accumulator();

    if (peer_id == local_id) {
        return_focus_local(entry_x, entry_y, has_entry_coords);
        return;
    }

    if (!peers_.is_peer_connected(peer_id)) {
        log_warn("Refusing focus switch to disconnected peer " + peer_id);
        if (input_hook_.is_remote_capture()) {
            return_focus_local();
        }
        return;
    }

    PeerId prev_peer;
    int32_t park_src_x = 0;
    int32_t park_src_y = 0;
    bool has_park_src = false;
    {
        std::lock_guard<std::mutex> fl(focus_mutex_);
        prev_peer = active_peer_;
        if (prev_peer.empty() || prev_peer == local_id) {
            // Remember where the real cursor was so ANY later return to local lands there
            POINT pt{};
            if (GetCursorPos(&pt)) {
                pre_capture_x_ = pt.x;
                pre_capture_y_ = pt.y;
                has_pre_capture_ = true;
            }
        }
        has_park_src = has_pre_capture_;
        park_src_x = pre_capture_x_;
        park_src_y = pre_capture_y_;
        active_peer_ = peer_id;
        if (!has_entry_coords) {
            if (auto lay = topology_.get_peer_layout(peer_id); lay && !lay->monitors.empty()) {
                entry_x = lay->monitors[0].x + lay->monitors[0].width / 2;
                entry_y = lay->monitors[0].y + lay->monitors[0].height / 2;
            }
        }
        remote_cursor_x_ = entry_x;
        remote_cursor_y_ = entry_y;
        rem_dx_ = 0.0f;
        rem_dy_ = 0.0f;
    }

    if (!prev_peer.empty() && prev_peer != local_id && prev_peer != peer_id) {
        FocusLeaveMsg leave;
        leave.hide_cursor = hide_cur;
        peers_.send_control(prev_peer, serialize(leave));
    }

    FocusEnterMsg enter;
    enter.entry_x = entry_x;
    enter.entry_y = entry_y;
    enter.relative_mode = is_gaming_mode();
    if (sync_locks) {
        enter.locks = InputInjector::read_local_lock_keys();
    }
    peers_.send_control(peer_id, serialize(enter));

    std::vector<std::string> drag_files;
    {
        std::lock_guard<std::mutex> dl(drag_mutex_);
        if (!pending_drag_files_.empty()) {
            drag_files = std::move(pending_drag_files_);
            pending_drag_files_.clear();
        }
    }
    if (!drag_files.empty()) {
        send_files_to_peer(peer_id, drag_files, true);
    }

    if (!headless_) {
        int32_t park_x = 0;
        int32_t park_y = 0;
        bool has_park = false;
        if (has_park_src) {
            if (auto lay = topology_.get_peer_layout(local_id); lay) {
                if (const MonitorRect* best = find_nearest_monitor(lay->monitors, park_src_x, park_src_y)) {
                    if (best->width > 120 && best->height > 120) {
                        park_x = std::clamp(park_src_x, best->x + 48, best->x + best->width - 49);
                        park_y = std::clamp(park_src_y, best->y + 48, best->y + best->height - 49);
                    } else {
                        park_x = best->x + best->width / 2;
                        park_y = best->y + best->height / 2;
                    }
                    has_park = true;
                }
            }
        }
        overlay_.begin_cursor_capture(park_x, park_y, has_park);
    }
    input_hook_.set_remote_capture(true, entry_x, entry_y);
    audio_.set_focused_peer(peer_id);
}

void DeskLinkApp::return_focus_local(int32_t restore_x, int32_t restore_y, bool restore_pos) {
    PeerId prev_peer;
    std::string local_id;
    bool hide_cur = true;
    {
        std::lock_guard<std::mutex> cl(cfg_mutex_);
        local_id = config_.network.local_peer_id;
        hide_cur = config_.input.hide_remote_cursor;
    }
    {
        std::lock_guard<std::mutex> fl(focus_mutex_);
        prev_peer = active_peer_;
        active_peer_ = local_id;
        rem_dx_ = 0.0f;
        rem_dy_ = 0.0f;
        // No explicit landing point (disconnect, hotkey, suspend...): go back to where the cursor was
        // before the capture instead of leaving it parked at the primary monitor center.
        if (!restore_pos && has_pre_capture_ && !prev_peer.empty() && prev_peer != local_id) {
            restore_x = pre_capture_x_;
            restore_y = pre_capture_y_;
            restore_pos = true;
        }
        has_pre_capture_ = false;
    }

    if (restore_pos) {
        if (auto lay = topology_.get_peer_layout(local_id); lay) {
            if (const MonitorRect* best = find_nearest_monitor(lay->monitors, restore_x, restore_y)) {
                if (best->width > 20 && best->height > 20) {
                    restore_x = std::clamp(restore_x, best->x + 6, best->x + best->width - 7);
                    restore_y = std::clamp(restore_y, best->y + 6, best->y + best->height - 7);
                }
            }
        }
    }

    topology_.reset_edge_accumulator();
    int32_t park_x = 0;
    int32_t park_y = 0;
    if (!headless_) {
        overlay_.park_position(park_x, park_y);
        // 1) Release ClipCursor & hide capture window while hook STILL swallows physical input
        overlay_.end_cursor_capture(restore_x, restore_y, false);
    }
    // 2) Synchronously place cursor while capture active, drain hook thread, then release capture + guard stale RIT
    input_hook_.end_remote_capture_at(restore_x, restore_y, park_x, park_y, !headless_ && restore_pos);
    // 3) Arm safety-net verifier on the overlay thread
    if (!headless_ && restore_pos) {
        overlay_.place_cursor(restore_x, restore_y);
    }
    if (!prev_peer.empty() && prev_peer != local_id) {
        FocusLeaveMsg leave;
        leave.hide_cursor = hide_cur;
        peers_.send_control(prev_peer, serialize(leave));
    }
    audio_.set_focused_peer(local_id);
}

void DeskLinkApp::connect_manual_peer(const std::string& ip, uint16_t port, const std::string& label) {
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        bool exists = false;
        for (const auto& mp : config_.network.manual_peers) {
            if (mp.ip == ip && mp.port == port) { exists = true; break; }
        }
        if (!exists) {
            config_.network.manual_peers.push_back({ip, port, label});
        }
    }
    peers_.connect_manual_peer(ip, port);
    save_config();
}

void DeskLinkApp::send_files_to_peer(const PeerId& target, const std::vector<std::string>& paths, bool is_drag_drop) {
    transfers_.send_files(target, paths, is_drag_drop);
}

void DeskLinkApp::trigger_lock_all() {
    SystemActionMsg msg{SystemActionType::LockWorkstation};
    peers_.broadcast_control(serialize(msg));
    lock_local_workstation();
}

void DeskLinkApp::trigger_remote_action(const PeerId& target, SystemActionType action) {
    if (action == SystemActionType::WakeOnLan) {
        trigger_wake_on_lan(target);
        return;
    }
    SystemActionMsg msg{action};
    peers_.send_control(target, serialize(msg));
}

bool DeskLinkApp::trigger_wake_on_lan(const PeerId& target) {
    for (const auto& p : peers_.peers()) {
        if (p.id == target && p.has_mac) {
            const auto bcasts = get_broadcast_addresses();
            bool ok = false;
            for (const auto& b : bcasts) {
                ok |= send_wake_on_lan(p.mac, b);
            }
            log_info("Sent Wake-on-LAN packet to " + p.hostname + " (" + format_mac(p.mac) + ")");
            return ok;
        }
    }
    return false;
}

void DeskLinkApp::begin_edge_drag(const std::vector<std::string>& file_paths) {
    std::lock_guard<std::mutex> lock(drag_mutex_);
    pending_drag_files_ = file_paths;
}

void DeskLinkApp::cancel_edge_drag() {
    std::lock_guard<std::mutex> lock(drag_mutex_);
    pending_drag_files_.clear();
}

void DeskLinkApp::handle_local_mouse_move(int32_t x, int32_t y, int32_t dx, int32_t dy, uint64_t ts_us) {
    if (dx == 0 && dy == 0) return;

    InputSettings in_cfg;
    std::string local_id;
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        in_cfg = config_.input;
        local_id = config_.network.local_peer_id;
    }

    PeerId cur_peer = active_focus_peer();
    if (cur_peer.empty()) cur_peer = local_id;

    if (cur_peer == local_id) {
        const auto cross = topology_.evaluate_crossing(
            local_id, x, y, dx, dy, ts_us, in_cfg, is_cursor_locked());
        if (cross.crossed) {
            switch_focus_to_peer(cross.target_peer, cross.target_os_x, cross.target_os_y, true);
        }
    }
}

void DeskLinkApp::handle_local_mouse_raw(int32_t dx, int32_t dy, uint64_t ts_us) {
    if (dx == 0 && dy == 0) return;

    InputSettings in_cfg;
    std::string local_id;
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        in_cfg = config_.input;
        local_id = config_.network.local_peer_id;
    }

    const PeerId cur = active_focus_peer();
    if (cur.empty() || cur == local_id) return;
    if (!peers_.is_peer_connected(cur)) {
        return_focus_local();
        return;
    }

    const bool gaming = is_gaming_mode();
    float scale = topology_.peer_sensitivity(cur);
    if (!gaming) {
        int32_t cur_rx = 0, cur_ry = 0;
        {
            std::lock_guard<std::mutex> fl(focus_mutex_);
            cur_rx = remote_cursor_x_;
            cur_ry = remote_cursor_y_;
        }
        scale *= topology_.dpi_compensation_ratio(local_id, cur, cur_rx, cur_ry);
    }

    int32_t sdx = 0;
    int32_t sdy = 0;
    {
        std::lock_guard<std::mutex> fl(focus_mutex_);
        rem_dx_ += static_cast<float>(dx) * scale;
        rem_dy_ += static_cast<float>(dy) * scale;
        sdx = static_cast<int32_t>(std::trunc(rem_dx_));
        sdy = static_cast<int32_t>(std::trunc(rem_dy_));
        rem_dx_ -= static_cast<float>(sdx);
        rem_dy_ -= static_cast<float>(sdy);
    }
    if (sdx == 0 && sdy == 0) return;

    if (gaming) {
        MouseMoveRelMsg msg;
        msg.seq = mouse_seq_.fetch_add(1, std::memory_order_relaxed);
        msg.dx = sdx;
        msg.dy = sdy;
        msg.timestamp_us = ts_us;
        peers_.send_realtime(cur, serialize(msg));
        return;
    }

    int32_t rx = 0, ry = 0;
    {
        std::lock_guard<std::mutex> fl(focus_mutex_);
        rx = remote_cursor_x_;
        ry = remote_cursor_y_;
    }

    const auto cross = topology_.evaluate_crossing(
        cur, rx, ry, sdx, sdy, ts_us, in_cfg, is_cursor_locked());
    if (cross.crossed) {
        if (cross.target_peer == local_id) {
            return_focus_local(cross.target_os_x, cross.target_os_y, true);
            if (in_cfg.transition_halo) overlay_.show_halo(cross.target_os_x, cross.target_os_y);
        } else {
            switch_focus_to_peer(cross.target_peer, cross.target_os_x, cross.target_os_y, true);
        }
        return;
    }

    rx += sdx;
    ry += sdy;
    topology_.clamp_to_peer(cur, rx, ry);
    {
        std::lock_guard<std::mutex> fl(focus_mutex_);
        remote_cursor_x_ = rx;
        remote_cursor_y_ = ry;
    }

    MouseMoveAbsMsg msg;
    msg.seq = mouse_seq_.fetch_add(1, std::memory_order_relaxed);
    msg.target_x = rx;
    msg.target_y = ry;
    msg.has_pixel_coords = true;
    msg.timestamp_us = ts_us;
    topology_.to_normalized(cur, rx, ry, msg.norm_x, msg.norm_y);
    peers_.send_realtime(cur, serialize(msg));
}

void DeskLinkApp::handle_local_mouse_button(uint8_t button, bool down, int32_t /*x*/, int32_t /*y*/) {
    const PeerId cur = active_focus_peer();
    MouseButtonMsg msg;
    msg.button = button;
    msg.down = down;
    {
        std::lock_guard<std::mutex> fl(focus_mutex_);
        msg.x = remote_cursor_x_;
        msg.y = remote_cursor_y_;
    }
    peers_.send_control(cur, serialize(msg));
}

void DeskLinkApp::handle_local_mouse_wheel(bool horizontal, int32_t delta) {
    const PeerId cur = active_focus_peer();
    MouseWheelMsg msg{horizontal, delta};
    peers_.send_control(cur, serialize(msg));
}

void DeskLinkApp::handle_local_key(uint16_t vk, uint16_t scan, bool down, bool extended) {
    KeyEventMsg msg;
    msg.vk_code = vk;
    msg.scan_code = scan;
    msg.down = down;
    msg.extended = extended;
    msg.unicode_char = 0;
    handle_local_key_msg(msg);
}

void DeskLinkApp::handle_local_key_msg(const KeyEventMsg& msg) {
    const PeerId cur = active_focus_peer();
    peers_.send_control(cur, serialize(msg));
}

void DeskLinkApp::handle_local_touchpad_gesture(TouchpadGestureType gesture) {
    std::string local_id;
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        local_id = config_.network.local_peer_id;
    }
    const PeerId cur = active_focus_peer();
    if (cur.empty() || cur == local_id) return;
    if (!peers_.is_peer_connected(cur)) {
        return_focus_local();
        return;
    }
    TouchpadGestureMsg msg{gesture};
    peers_.send_control(cur, serialize(msg));
}

void DeskLinkApp::on_realtime_msg(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame) {
    if (type == MsgType::MouseMoveAbs) {
        MouseMoveAbsMsg m;
        if (deserialize(frame.data(), frame.size(), m)) {
            if (m.seq != 0) {
                std::lock_guard<std::mutex> fl(focus_mutex_);
                auto it = last_rx_mouse_seq_.find(from);
                if (it != last_rx_mouse_seq_.end()) {
                    const int32_t diff = static_cast<int32_t>(m.seq - it->second);
                    if (diff <= 0 && diff > -1000) {
                        return; // Drop out-of-order stale UDP mouse packet
                    }
                }
                last_rx_mouse_seq_[from] = m.seq;
            }
            input_injector_.enqueue(m);
        }
    } else if (type == MsgType::MouseMoveRel) {
        MouseMoveRelMsg m;
        if (deserialize(frame.data(), frame.size(), m)) {
            input_injector_.enqueue(m);
        }
    } else if (type == MsgType::AudioFrame) {
        AudioFrameMsg a;
        if (deserialize(frame.data(), frame.size(), a)) {
            audio_.on_remote_audio_frame(from, a);
            const uint64_t now_us = qpc_now_us();
            bool sync_telemetry = false;
            {
                std::lock_guard<std::mutex> fl(focus_mutex_);
                uint64_t& last_sync = last_audio_metrics_us_[from];
                if (last_sync == 0 || (now_us >= last_sync && (now_us - last_sync) >= 500'000ULL)) {
                    last_sync = now_us;
                    sync_telemetry = true;
                }
            }
            if (sync_telemetry) {
                const auto stats = audio_.get_peer_stats(from);
                double rtt_ms = 0.0;
                double loss_pct = 0.0;
                if (peers_.get_peer_telemetry(from, rtt_ms, loss_pct)) {
                    audio_.update_peer_packet_loss(from, static_cast<float>(loss_pct));
                }
                const double frame_ms = a.sample_rate > 0
                    ? (static_cast<double>(a.frame_samples) * 1000.0 / static_cast<double>(a.sample_rate))
                    : 10.0;
                const double e2e_ms = (rtt_ms * 0.5) + frame_ms + stats.jitter_depth_ms + stats.wasapi_period_ms;
                peers_.update_audio_metrics(from, stats.jitter_depth_ms, e2e_ms);
            }
        }
    }
}

void DeskLinkApp::on_control_msg(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame) {
    if (type == MsgType::MouseButton) {
        MouseButtonMsg m;
        if (deserialize(frame.data(), frame.size(), m)) input_injector_.enqueue(m);
    } else if (type == MsgType::MouseWheel) {
        MouseWheelMsg m;
        if (deserialize(frame.data(), frame.size(), m)) input_injector_.enqueue(m);
    } else if (type == MsgType::KeyEvent) {
        KeyEventMsg m;
        if (deserialize(frame.data(), frame.size(), m)) input_injector_.enqueue(m);
    } else if (type == MsgType::LockKeysState) {
        LockKeysStateMsg m;
        if (deserialize(frame.data(), frame.size(), m)) input_injector_.enqueue(m);
    } else if (type == MsgType::TouchpadGesture) {
        TouchpadGestureMsg m;
        if (deserialize(frame.data(), frame.size(), m)) input_injector_.enqueue(m);
    } else if (type == MsgType::FocusEnter) {
        FocusEnterMsg m;
        if (deserialize(frame.data(), frame.size(), m)) {
            std::string local_id;
            bool sync_locks = true;
            bool halo = true;
            {
                std::lock_guard<std::mutex> cl(cfg_mutex_);
                local_id = config_.network.local_peer_id;
                sync_locks = config_.input.sync_lock_keys;
                halo = config_.input.transition_halo;
            }
            PeerId prev_target;
            {
                std::lock_guard<std::mutex> fl(focus_mutex_);
                prev_target = active_peer_;
                active_peer_ = local_id;
                remote_controlling_peer_ = from;
                last_rx_mouse_seq_.erase(from);
            }
            if (input_hook_.is_remote_capture()) {
                topology_.reset_edge_accumulator();
                if (!headless_) overlay_.end_cursor_capture(0, 0, false);
                input_hook_.set_remote_capture(false, 0, 0);
                if (!prev_target.empty() && prev_target != local_id) {
                    FocusLeaveMsg leave{true};
                    peers_.send_control(prev_target, serialize(leave));
                }
            }
            MouseMoveAbsMsg jump;
            jump.target_x = m.entry_x;
            jump.target_y = m.entry_y;
            jump.has_pixel_coords = true;
            topology_.to_normalized(local_id, m.entry_x, m.entry_y, jump.norm_x, jump.norm_y);
            input_injector_.enqueue(jump);
            if (sync_locks) {
                input_injector_.enqueue(m.locks);
            }
            if (!headless_ && halo) {
                overlay_.show_halo(m.entry_x, m.entry_y);
            }
        }
    } else if (type == MsgType::FocusLeave) {
        FocusLeaveMsg m;
        if (deserialize(frame.data(), frame.size(), m)) {
            {
                std::lock_guard<std::mutex> fl(focus_mutex_);
                if (remote_controlling_peer_ == from) {
                    remote_controlling_peer_.clear();
                }
            }
            input_injector_.release_all_keys();
            if (m.hide_cursor && !headless_) {
                overlay_.park_cursor_offscreen();
            }
        }
    } else if (type == MsgType::SystemAction) {
        SystemActionMsg m;
        if (deserialize(frame.data(), frame.size(), m)) {
            if (m.action == SystemActionType::LockWorkstation) lock_local_workstation();
            else if (m.action == SystemActionType::Sleep) suspend_local_workstation();
            else if (m.action == SystemActionType::Shutdown) shutdown_local_workstation();
            else if (m.action == SystemActionType::SendSAS) WinService::trigger_sas_via_service();
        }
    } else if (type == MsgType::ClipboardPayload) {
        ClipboardPayloadMsg m;
        if (deserialize(frame.data(), frame.size(), m)) {
            clipboard_.apply_remote_clipboard(m);
        }
    } else if (type == MsgType::TopologyUpdate) {
        TopologyUpdateMsg m;
        if (deserialize(frame.data(), frame.size(), m)) {
            std::string local_id;
            {
                std::lock_guard<std::mutex> cl(cfg_mutex_);
                local_id = config_.network.local_peer_id;
            }
            if (!m.layouts.empty()) {
                const auto known_peers = peers_.peers();
                std::vector<PeerLayout> filtered;
                bool has_local_pos = false;
                float local_cx = 0.0f;
                float local_cy = 0.0f;
                for (const auto& lay : m.layouts) {
                    if (lay.peer_id == local_id) {
                        local_cx = lay.canvas_x;
                        local_cy = lay.canvas_y;
                        has_local_pos = true;
                        continue;
                    }
                    bool known = false;
                    for (const auto& p : known_peers) {
                        if (p.id == lay.peer_id && p.state == PeerConnectionState::Connected) {
                            known = true;
                            break;
                        }
                    }
                    if (known) filtered.push_back(lay);
                }
                if (!filtered.empty()) {
                    topology_.load_layouts(filtered);
                } else {
                    topology_.upsert_peer(from, "", m.monitors);
                }
                if (has_local_pos) {
                    topology_.set_peer_position(local_id, local_cx, local_cy);
                }
                refresh_edge_strips();
                save_config();
            } else {
                topology_.upsert_peer(from, "", m.monitors);
                refresh_edge_strips();
            }
        }
    }
}

void DeskLinkApp::on_bulk_msg(const PeerId& from, MsgType type, const std::vector<uint8_t>& frame) {
    if (type == MsgType::ClipboardPayload) {
        ClipboardPayloadMsg m;
        if (deserialize(frame.data(), frame.size(), m)) {
            clipboard_.apply_remote_clipboard(m);
        }
    } else {
        transfers_.on_bulk_message(from, type, frame);
    }
}

void DeskLinkApp::on_peer_state(const PeerId& peer_id, const PeerRuntimeInfo& info) {
    if (info.state == PeerConnectionState::Connected) {
        clipboard_.reset_dedup_state();
        topology_.upsert_peer(peer_id, info.hostname, info.monitors);
        sync_topology_connected_peers();
        refresh_edge_strips();

        AudioSettings updated_audio;
        bool added_route = false;
        std::string local_id;
        {
            std::lock_guard<std::mutex> lock(cfg_mutex_);
            local_id = config_.network.local_peer_id;
            if (config_.audio.peer_routes.find(peer_id) == config_.audio.peer_routes.end()) {
                AudioRouteConfig rc;
                rc.receive_from_peer = config_.audio.hub_mode;
                rc.send_to_peer = false;
                rc.codec = config_.audio.default_codec;
                rc.frame_us = config_.audio.frame_us;
                rc.opus_bitrate_kbps = config_.audio.opus_bitrate_kbps;
                config_.audio.peer_routes[peer_id] = rc;
                updated_audio = config_.audio;
                added_route = true;
            }
        }
        if (added_route) {
            audio_.apply_settings(updated_audio);
        }
        if (!local_id.empty() && local_id < peer_id) {
            broadcast_topology();
        }
    } else if (info.state == PeerConnectionState::Disconnected) {
        sync_topology_connected_peers();
        refresh_edge_strips();
        audio_.on_peer_disconnected(peer_id);
        bool was_remote_ctrl = false;
        {
            std::lock_guard<std::mutex> fl(focus_mutex_);
            last_rx_mouse_seq_.erase(peer_id);
            if (remote_controlling_peer_ == peer_id) {
                remote_controlling_peer_.clear();
                was_remote_ctrl = true;
            }
        }
        if (was_remote_ctrl) {
            input_injector_.release_all_keys();
        }
        if (active_focus_peer() == peer_id) {
            return_focus_local();
        }
    }
}

} // namespace desklink
