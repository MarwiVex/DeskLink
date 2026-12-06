#include "common/config.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <nlohmann/json.hpp>

#include <windows.h>

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>

namespace desklink {

using json = nlohmann::json;

namespace {
std::string generate_peer_id() {
    std::array<uint8_t, 6> mac{};
    std::random_device rd;
    uint64_t val = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
    if (get_primary_mac_address(mac)) {
        uint64_t m = 0;
        for (uint8_t b : mac) m = (m << 8) | b;
        val ^= (m << 16);
    }
    char buf[20]{};
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(val));
    return buf;
}

json hotkey_to_json(const HotkeyBinding& hb) {
    return json{{"modifiers", hb.modifiers}, {"vk_code", hb.vk_code}};
}

HotkeyBinding json_to_hotkey(const json& j, const HotkeyBinding& fallback) {
    if (!j.is_object()) return fallback;
    HotkeyBinding hb;
    hb.modifiers = j.value("modifiers", fallback.modifiers);
    hb.vk_code = j.value("vk_code", fallback.vk_code);
    return hb;
}
} // namespace

void AppConfig::apply_preset(NetworkPreset preset) {
    network.preset = preset;
    switch (preset) {
    case NetworkPreset::EthernetUltraLow:
        input.mouse_coalesce_us = 0;
        audio.default_codec = AudioCodecType::PCM24;
        audio.sample_rate = 48000;
        audio.bit_depth = 24;
        audio.frame_us = 2500;
        audio.initial_jitter_ms = 5;
        network.dscp_qos = true;
        break;
    case NetworkPreset::WiFiResilient:
        input.mouse_coalesce_us = 2500;
        audio.default_codec = AudioCodecType::Opus;
        audio.sample_rate = 48000;
        audio.bit_depth = 16;
        audio.frame_us = 10000;
        audio.opus_bitrate_kbps = 128;
        audio.initial_jitter_ms = 20;
        network.dscp_qos = true;
        break;
    case NetworkPreset::MixedLAN:
        input.mouse_coalesce_us = 1000;
        audio.default_codec = AudioCodecType::Opus;
        audio.sample_rate = 48000;
        audio.bit_depth = 16;
        audio.frame_us = 10000;
        audio.opus_bitrate_kbps = 256;
        audio.initial_jitter_ms = 20;
        network.dscp_qos = true;
        break;
    }
}

AppConfig AppConfig::create_default() {
    AppConfig cfg;
    cfg.network.local_peer_id = generate_peer_id();
    cfg.network.hostname = get_local_hostname();
    cfg.input.hotkey_lock_all = {0x0002 | 0x0001, 'K'};
    for (int i = 0; i < 9; ++i) {
        cfg.input.peer_hotkeys.push_back({0x0002 | 0x0001, static_cast<uint32_t>('1' + i)});
    }
    cfg.transfer.download_dir = get_exe_dir() + "\\DeskLink_Received";
    cfg.apply_preset(NetworkPreset::MixedLAN);
    return cfg;
}

std::string AppConfig::default_config_path() {
    return get_exe_dir() + "\\desklink_config.json";
}

bool AppConfig::load(const std::string& path) {
    std::ifstream ifs(std::filesystem::path(utf8_to_wide(path)));
    if (!ifs) return false;
    try {
        json j;
        ifs >> j;

        if (j.contains("start_minimized")) start_minimized = j["start_minimized"].get<bool>();
        if (j.contains("language")) {
            const std::string lang = j["language"].get<std::string>();
            if (lang == "es" || lang == "en") language = lang;
        }

        if (j.contains("network")) {
            const auto& n = j["network"];
            network.local_peer_id = n.value("local_peer_id", network.local_peer_id);
            network.hostname = n.value("hostname", network.hostname);
            network.pairing_pin = n.value("pairing_pin", network.pairing_pin);
            network.realtime_port = n.value("realtime_port", network.realtime_port);
            network.discovery_port = n.value("discovery_port", network.discovery_port);
            network.bulk_port = n.value("bulk_port", network.bulk_port);
            network.auto_discovery = n.value("auto_discovery", network.auto_discovery);
            network.mdns_enabled = n.value("mdns_enabled", network.mdns_enabled);
            network.ipv6_enabled = n.value("ipv6_enabled", network.ipv6_enabled);
            network.tofu_require_pin_first_pair = n.value("tofu_require_pin_first_pair", network.tofu_require_pin_first_pair);
            network.dscp_qos = n.value("dscp_qos", network.dscp_qos);
            network.preset = static_cast<NetworkPreset>(n.value("preset", static_cast<int>(network.preset)));
            if (n.contains("manual_peers") && n["manual_peers"].is_array()) {
                network.manual_peers.clear();
                for (const auto& mp : n["manual_peers"]) {
                    ManualPeerEntry entry;
                    entry.ip = mp.value("ip", "");
                    entry.port = mp.value("port", kDefaultRealtimePort);
                    entry.label = mp.value("label", "");
                    if (!entry.ip.empty()) network.manual_peers.push_back(entry);
                }
            }
        }

        if (j.contains("input")) {
            const auto& in = j["input"];
            input.mouse_coalesce_us = in.value("mouse_coalesce_us", input.mouse_coalesce_us);
            input.edge_delay_ms = in.value("edge_delay_ms", input.edge_delay_ms);
            input.edge_push_px = in.value("edge_push_px", input.edge_push_px);
            input.dead_corner_px = in.value("dead_corner_px", input.dead_corner_px);
            input.wrap_around = in.value("wrap_around", input.wrap_around);
            input.sync_lock_keys = in.value("sync_lock_keys", input.sync_lock_keys);
            input.hide_remote_cursor = in.value("hide_remote_cursor", input.hide_remote_cursor);
            input.transition_halo = in.value("transition_halo", input.transition_halo);
            input.gaming_relative_mode = in.value("gaming_relative_mode", input.gaming_relative_mode);
            input.magnetic_snap_enabled = in.value("magnetic_snap_enabled", input.magnetic_snap_enabled);
            input.touchpad_gestures_enabled = in.value("touchpad_gestures_enabled", input.touchpad_gestures_enabled);

            if (in.contains("hotkey_cursor_lock")) input.hotkey_cursor_lock = json_to_hotkey(in["hotkey_cursor_lock"], input.hotkey_cursor_lock);
            if (in.contains("hotkey_gaming_mode")) input.hotkey_gaming_mode = json_to_hotkey(in["hotkey_gaming_mode"], input.hotkey_gaming_mode);
            if (in.contains("hotkey_mic_ptt")) input.hotkey_mic_ptt = json_to_hotkey(in["hotkey_mic_ptt"], input.hotkey_mic_ptt);
            if (in.contains("hotkey_lock_all")) input.hotkey_lock_all = json_to_hotkey(in["hotkey_lock_all"], input.hotkey_lock_all);
            if (in.contains("peer_hotkeys") && in["peer_hotkeys"].is_array()) {
                for (size_t i = 0; i < in["peer_hotkeys"].size() && i < input.peer_hotkeys.size(); ++i) {
                    input.peer_hotkeys[i] = json_to_hotkey(in["peer_hotkeys"][i], input.peer_hotkeys[i]);
                }
            }
        }

        if (j.contains("audio")) {
            const auto& a = j["audio"];
            audio.enabled = a.value("enabled", audio.enabled);
            audio.hub_mode = a.value("hub_mode", audio.hub_mode);
            audio.capture_source = static_cast<AudioCaptureSource>(a.value("capture_source", static_cast<int>(audio.capture_source)));
            audio.target_process_pid = a.value("target_process_pid", audio.target_process_pid);
            audio.process_loopback_exclude = a.value("process_loopback_exclude", audio.process_loopback_exclude);
            audio.default_codec = static_cast<AudioCodecType>(a.value("default_codec", static_cast<int>(audio.default_codec)));
            audio.sample_rate = a.value("sample_rate", audio.sample_rate);
            audio.bit_depth = static_cast<uint8_t>(a.value("bit_depth", static_cast<int>(audio.bit_depth)));
            audio.exclusive_mode = a.value("exclusive_mode", audio.exclusive_mode);
            audio.frame_us = a.value("frame_us", audio.frame_us);
            audio.opus_bitrate_kbps = a.value("opus_bitrate_kbps", audio.opus_bitrate_kbps);
            audio.initial_jitter_ms = a.value("initial_jitter_ms", audio.initial_jitter_ms);
            audio.vad_enabled = a.value("vad_enabled", audio.vad_enabled);
            audio.vad_threshold_dbfs = a.value("vad_threshold_dbfs", audio.vad_threshold_dbfs);
            audio.vad_hold_ms = a.value("vad_hold_ms", audio.vad_hold_ms);
            audio.comfort_noise_enabled = a.value("comfort_noise_enabled", audio.comfort_noise_enabled);
            audio.auto_ducking_follow_focus = a.value("auto_ducking_follow_focus", audio.auto_ducking_follow_focus);
            audio.ducking_factor = a.value("ducking_factor", audio.ducking_factor);
            audio.mic_enabled = a.value("mic_enabled", audio.mic_enabled);
            audio.mic_follow_focus = a.value("mic_follow_focus", audio.mic_follow_focus);
            audio.mic_ptt_only = a.value("mic_ptt_only", audio.mic_ptt_only);
            audio.output_device_id = a.value("output_device_id", audio.output_device_id);
            audio.mic_output_device_id = a.value("mic_output_device_id", audio.mic_output_device_id);
            if (a.contains("peer_routes") && a["peer_routes"].is_object()) {
                audio.peer_routes.clear();
                for (auto it = a["peer_routes"].begin(); it != a["peer_routes"].end(); ++it) {
                    AudioRouteConfig rc;
                    rc.send_to_peer = it.value().value("send_to_peer", false);
                    rc.receive_from_peer = it.value().value("receive_from_peer", true);
                    rc.codec = static_cast<AudioCodecType>(it.value().value("codec", static_cast<int>(audio.default_codec)));
                    rc.frame_us = it.value().value("frame_us", audio.frame_us);
                    rc.opus_bitrate_kbps = it.value().value("opus_bitrate_kbps", audio.opus_bitrate_kbps);
                    rc.gain = it.value().value("gain", 1.0f);
                    rc.muted = it.value().value("muted", false);
                    audio.peer_routes[it.key()] = rc;
                }
            }
        }

        if (j.contains("transfer")) {
            const auto& t = j["transfer"];
            transfer.sync_clipboard = t.value("sync_clipboard", transfer.sync_clipboard);
            transfer.sync_images = t.value("sync_images", transfer.sync_images);
            transfer.sync_html_rtf = t.value("sync_html_rtf", transfer.sync_html_rtf);
            transfer.sync_files_copy_paste = t.value("sync_files_copy_paste", transfer.sync_files_copy_paste);
            transfer.drag_drop_enabled = t.value("drag_drop_enabled", transfer.drag_drop_enabled);
            transfer.max_auto_clipboard_mb = t.value("max_auto_clipboard_mb", transfer.max_auto_clipboard_mb);
            transfer.confirm_large_transfers = t.value("confirm_large_transfers", transfer.confirm_large_transfers);
            transfer.confirm_threshold_mb = t.value("confirm_threshold_mb", transfer.confirm_threshold_mb);
            transfer.bulk_bandwidth_limit_mbps = t.value("bulk_bandwidth_limit_mbps", transfer.bulk_bandwidth_limit_mbps);
            transfer.download_dir = t.value("download_dir", transfer.download_dir);
        }

        if (j.contains("topology") && j["topology"].is_array()) {
            topology.clear();
            for (const auto& tp : j["topology"]) {
                PeerLayout pl;
                pl.peer_id = tp.value("peer_id", "");
                pl.hostname = tp.value("hostname", "");
                pl.canvas_x = tp.value("canvas_x", 0.0f);
                pl.canvas_y = tp.value("canvas_y", 0.0f);
                pl.sensitivity = tp.value("sensitivity", 1.0f);
                if (tp.contains("monitors") && tp["monitors"].is_array()) {
                    for (const auto& m : tp["monitors"]) {
                        MonitorRect mr;
                        mr.id = m.value("id", 0u);
                        mr.name = m.value("name", "Display");
                        mr.x = m.value("x", 0);
                        mr.y = m.value("y", 0);
                        mr.width = m.value("width", 1920);
                        mr.height = m.value("height", 1080);
                        mr.dpi = m.value("dpi", 96u);
                        mr.primary = m.value("primary", false);
                        pl.monitors.push_back(mr);
                    }
                }
                if (!pl.peer_id.empty()) topology.push_back(std::move(pl));
            }
        }
        return true;
    } catch (const std::exception& e) {
        log_error(std::string("Failed to load config: ") + e.what());
        return false;
    }
}

bool AppConfig::save(const std::string& path) const {
    try {
        json j;
        j["start_minimized"] = start_minimized;
        j["language"] = language;

        json mp_arr = json::array();
        for (const auto& mp : network.manual_peers) {
            mp_arr.push_back({{"ip", mp.ip}, {"port", mp.port}, {"label", mp.label}});
        }
        j["network"] = {
            {"local_peer_id", network.local_peer_id},
            {"hostname", network.hostname},
            {"pairing_pin", network.pairing_pin},
            {"realtime_port", network.realtime_port},
            {"discovery_port", network.discovery_port},
            {"bulk_port", network.bulk_port},
            {"auto_discovery", network.auto_discovery},
            {"mdns_enabled", network.mdns_enabled},
            {"ipv6_enabled", network.ipv6_enabled},
            {"tofu_require_pin_first_pair", network.tofu_require_pin_first_pair},
            {"dscp_qos", network.dscp_qos},
            {"preset", static_cast<int>(network.preset)},
            {"manual_peers", mp_arr}
        };

        json peer_hk_arr = json::array();
        for (const auto& hb : input.peer_hotkeys) {
            peer_hk_arr.push_back(hotkey_to_json(hb));
        }
        j["input"] = {
            {"mouse_coalesce_us", input.mouse_coalesce_us},
            {"edge_delay_ms", input.edge_delay_ms},
            {"edge_push_px", input.edge_push_px},
            {"dead_corner_px", input.dead_corner_px},
            {"wrap_around", input.wrap_around},
            {"sync_lock_keys", input.sync_lock_keys},
            {"hide_remote_cursor", input.hide_remote_cursor},
            {"transition_halo", input.transition_halo},
            {"gaming_relative_mode", input.gaming_relative_mode},
            {"magnetic_snap_enabled", input.magnetic_snap_enabled},
            {"touchpad_gestures_enabled", input.touchpad_gestures_enabled},
            {"hotkey_cursor_lock", hotkey_to_json(input.hotkey_cursor_lock)},
            {"hotkey_gaming_mode", hotkey_to_json(input.hotkey_gaming_mode)},
            {"hotkey_mic_ptt", hotkey_to_json(input.hotkey_mic_ptt)},
            {"hotkey_lock_all", hotkey_to_json(input.hotkey_lock_all)},
            {"peer_hotkeys", peer_hk_arr}
        };

        json routes_obj = json::object();
        for (const auto& [pid, rc] : audio.peer_routes) {
            routes_obj[pid] = {
                {"send_to_peer", rc.send_to_peer},
                {"receive_from_peer", rc.receive_from_peer},
                {"codec", static_cast<int>(rc.codec)},
                {"frame_us", rc.frame_us},
                {"opus_bitrate_kbps", rc.opus_bitrate_kbps},
                {"gain", rc.gain},
                {"muted", rc.muted}
            };
        }
        j["audio"] = {
            {"enabled", audio.enabled},
            {"hub_mode", audio.hub_mode},
            {"capture_source", static_cast<int>(audio.capture_source)},
            {"target_process_pid", audio.target_process_pid},
            {"process_loopback_exclude", audio.process_loopback_exclude},
            {"default_codec", static_cast<int>(audio.default_codec)},
            {"sample_rate", audio.sample_rate},
            {"bit_depth", static_cast<int>(audio.bit_depth)},
            {"exclusive_mode", audio.exclusive_mode},
            {"frame_us", audio.frame_us},
            {"opus_bitrate_kbps", audio.opus_bitrate_kbps},
            {"initial_jitter_ms", audio.initial_jitter_ms},
            {"vad_enabled", audio.vad_enabled},
            {"vad_threshold_dbfs", audio.vad_threshold_dbfs},
            {"vad_hold_ms", audio.vad_hold_ms},
            {"comfort_noise_enabled", audio.comfort_noise_enabled},
            {"auto_ducking_follow_focus", audio.auto_ducking_follow_focus},
            {"ducking_factor", audio.ducking_factor},
            {"mic_enabled", audio.mic_enabled},
            {"mic_follow_focus", audio.mic_follow_focus},
            {"mic_ptt_only", audio.mic_ptt_only},
            {"output_device_id", audio.output_device_id},
            {"mic_output_device_id", audio.mic_output_device_id},
            {"peer_routes", routes_obj}
        };

        j["transfer"] = {
            {"sync_clipboard", transfer.sync_clipboard},
            {"sync_images", transfer.sync_images},
            {"sync_html_rtf", transfer.sync_html_rtf},
            {"sync_files_copy_paste", transfer.sync_files_copy_paste},
            {"drag_drop_enabled", transfer.drag_drop_enabled},
            {"max_auto_clipboard_mb", transfer.max_auto_clipboard_mb},
            {"confirm_large_transfers", transfer.confirm_large_transfers},
            {"confirm_threshold_mb", transfer.confirm_threshold_mb},
            {"bulk_bandwidth_limit_mbps", transfer.bulk_bandwidth_limit_mbps},
            {"download_dir", transfer.download_dir}
        };

        json topo_arr = json::array();
        for (const auto& pl : topology) {
            json mon_arr = json::array();
            for (const auto& m : pl.monitors) {
                mon_arr.push_back({
                    {"id", m.id},
                    {"name", m.name},
                    {"x", m.x},
                    {"y", m.y},
                    {"width", m.width},
                    {"height", m.height},
                    {"dpi", m.dpi},
                    {"primary", m.primary}
                });
            }
            topo_arr.push_back({
                {"peer_id", pl.peer_id},
                {"hostname", pl.hostname},
                {"canvas_x", pl.canvas_x},
                {"canvas_y", pl.canvas_y},
                {"sensitivity", pl.sensitivity},
                {"monitors", mon_arr}
            });
        }
        j["topology"] = topo_arr;

        const std::wstring wpath = utf8_to_wide(path);
        const std::wstring wtmp = wpath + L".tmp";
        {
            std::ofstream ofs(std::filesystem::path(wtmp), std::ios::trunc | std::ios::binary);
            if (!ofs) return false;
            ofs << j.dump(2);
            ofs.flush();
            if (!ofs.good()) return false;
        }
        if (!MoveFileExW(wtmp.c_str(), wpath.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(wtmp.c_str());
            std::ofstream ofs(std::filesystem::path(wpath), std::ios::trunc | std::ios::binary);
            if (!ofs) return false;
            ofs << j.dump(2);
            return ofs.good();
        }
        return true;
    } catch (const std::exception& e) {
        log_error(std::string("Failed to save config: ") + e.what());
        return false;
    }
}

} // namespace desklink
