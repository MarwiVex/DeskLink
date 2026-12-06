#pragma once

#include "common/types.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace desklink {

// High-resolution QPC clock in microseconds
uint64_t qpc_now_us();

// UTF-8 <-> UTF-16 helpers
std::wstring utf8_to_wide(const std::string& s);
std::string wide_to_utf8(const std::wstring& w);

// Process & OS initialization
void init_dpi_awareness();
bool is_process_elevated();
std::string get_local_hostname();
std::string get_exe_path();
std::string get_exe_dir();

// Primary physical NIC MAC address & local IPv4/IPv6 addresses
bool get_primary_mac_address(std::array<uint8_t, 6>& out_mac);
std::vector<std::string> get_local_ipv4_addresses();
std::vector<std::string> get_local_ipv6_addresses(bool include_link_local = false);
std::vector<std::string> get_broadcast_addresses();

// Native Windows file/folder pickers (UTF-8 paths)
std::string open_file_dialog(void* owner_hwnd);
std::string browse_folder_dialog(void* owner_hwnd, const std::string& initial_dir = "");
std::string format_mac(const std::array<uint8_t, 6>& mac);
bool parse_mac(const std::string& str, std::array<uint8_t, 6>& out_mac);

// Human-readable Hotkey formatter (supports Ctrl/Alt/Shift/Win + keys & XButton1/2)
std::string format_hotkey_label(const HotkeyBinding& hb);

// Wake-on-LAN Magic Packet (UDP port 9 broadcast)
bool send_wake_on_lan(const std::array<uint8_t, 6>& mac, const std::string& broadcast_ip = "255.255.255.255");

// Autostart registry (HKCU\Software\Microsoft\Windows\CurrentVersion\Run)
bool is_autostart_enabled();
bool set_autostart_enabled(bool enabled, bool start_minimized = true);

// Windows Firewall rules (via netsh advfirewall, includes mDNS 5353)
bool setup_firewall_rules(uint16_t realtime_port, uint16_t discovery_port, uint16_t bulk_port);

// Active processes (for Process Loopback audio picker)
std::vector<ProcessAudioItem> enumerate_running_processes();

// Power actions
bool lock_local_workstation();
bool suspend_local_workstation();
bool shutdown_local_workstation();

} // namespace desklink
