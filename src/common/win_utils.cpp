#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commdlg.h>
#include <iphlpapi.h>
#include <powrprof.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include "common/win_utils.h"
#include "common/logger.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <sstream>

namespace desklink {

namespace {
double qpc_freq_inv_us() {
    static const double inv = []() {
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        return freq.QuadPart > 0 ? 1'000'000.0 / static_cast<double>(freq.QuadPart) : 1.0;
    }();
    return inv;
}
} // namespace

uint64_t qpc_now_us() {
    LARGE_INTEGER cnt{};
    QueryPerformanceCounter(&cnt);
    return static_cast<uint64_t>(static_cast<double>(cnt.QuadPart) * qpc_freq_inv_us());
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

void init_dpi_awareness() {
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        SetProcessDPIAware();
    }
}

bool is_process_elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elev{};
    DWORD ret_len = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &ret_len);
    CloseHandle(token);
    return ok && elev.TokenIsElevated != 0;
}

std::string get_local_hostname() {
    wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD sz = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(buf, &sz)) {
        return wide_to_utf8(std::wstring(buf, sz));
    }
    return "Windows-PC";
}

std::string get_exe_path() {
    std::wstring buf(MAX_PATH, L'\0');
    while (buf.size() <= 32768) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            return wide_to_utf8(std::wstring(buf.data(), len));
        }
        buf.resize(buf.size() * 2);
    }
    return {};
}

std::string get_exe_dir() {
    const std::string p = get_exe_path();
    const auto pos = p.find_last_of("\\/");
    return pos == std::string::npos ? "." : p.substr(0, pos);
}

bool get_primary_mac_address(std::array<uint8_t, 6>& out_mac) {
    ULONG buf_len = 16384;
    std::vector<uint8_t> buf(buf_len);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    }
    if (ret != NO_ERROR) return false;

    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus == IfOperStatusUp &&
            a->IfType != IF_TYPE_SOFTWARE_LOOPBACK &&
            a->PhysicalAddressLength == 6) {
            std::memcpy(out_mac.data(), a->PhysicalAddress, 6);
            return true;
        }
    }
    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (a->IfType != IF_TYPE_SOFTWARE_LOOPBACK && a->PhysicalAddressLength == 6) {
            std::memcpy(out_mac.data(), a->PhysicalAddress, 6);
            return true;
        }
    }
    return false;
}

std::vector<std::string> get_local_ipv4_addresses() {
    std::vector<std::string> result;
    ULONG buf_len = 16384;
    std::vector<uint8_t> buf(buf_len);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    }
    if (ret != NO_ERROR) return result;

    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET) {
                auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
                char ip_buf[INET_ADDRSTRLEN]{};
                if (inet_ntop(AF_INET, &sin->sin_addr, ip_buf, sizeof(ip_buf))) {
                    result.emplace_back(ip_buf);
                }
            }
        }
    }
    return result;
}

std::vector<std::string> get_local_ipv6_addresses(bool include_link_local) {
    std::vector<std::string> result;
    ULONG buf_len = 32768;
    std::vector<uint8_t> buf(buf_len);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG ret = GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        ret = GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    }
    if (ret != NO_ERROR) return result;

    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET6) {
                auto* sin6 = reinterpret_cast<sockaddr_in6*>(u->Address.lpSockaddr);
                const bool is_ll = (IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr) != 0);
                if (is_ll && !include_link_local) continue;
                char ip_buf[INET6_ADDRSTRLEN]{};
                if (inet_ntop(AF_INET6, &sin6->sin6_addr, ip_buf, sizeof(ip_buf))) {
                    std::string s(ip_buf);
                    if (is_ll && sin6->sin6_scope_id != 0) {
                        s += "%" + std::to_string(sin6->sin6_scope_id);
                    }
                    result.emplace_back(std::move(s));
                }
            }
        }
    }
    return result;
}

std::vector<std::string> get_broadcast_addresses() {
    std::set<std::string> bcasts;
    bcasts.insert("255.255.255.255");

    ULONG buf_len = 16384;
    std::vector<uint8_t> buf(buf_len);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    }
    if (ret == NO_ERROR) {
        for (auto* a = addrs; a != nullptr; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (auto* u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
                if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET) {
                    auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
                    const uint32_t ip_host = ntohl(sin->sin_addr.s_addr);
                    const uint8_t plen = u->OnLinkPrefixLength;
                    if (plen > 0 && plen <= 32) {
                        const uint32_t mask = plen == 32 ? 0xFFFFFFFFu : (~0u << (32 - plen));
                        const uint32_t bcast_host = (ip_host & mask) | ~mask;
                        in_addr ba{};
                        ba.s_addr = htonl(bcast_host);
                        char ip_buf[INET_ADDRSTRLEN]{};
                        if (inet_ntop(AF_INET, &ba, ip_buf, sizeof(ip_buf))) {
                            bcasts.insert(ip_buf);
                        }
                    }
                }
            }
        }
    }
    return {bcasts.begin(), bcasts.end()};
}

std::string format_mac(const std::array<uint8_t, 6>& mac) {
    char buf[24]{};
    std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return buf;
}

bool parse_mac(const std::string& str, std::array<uint8_t, 6>& out_mac) {
    unsigned int b[6]{};
    if (sscanf_s(str.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x",
                 &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        if (sscanf_s(str.c_str(), "%2x-%2x-%2x-%2x-%2x-%2x",
                     &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
            return false;
        }
    }
    for (int i = 0; i < 6; ++i) out_mac[i] = static_cast<uint8_t>(b[i]);
    return true;
}

std::string format_hotkey_label(const HotkeyBinding& hb) {
    if (hb.vk_code == 0) return "Unbound";
    std::string s;
    if (hb.modifiers & MOD_CONTROL) s += "Ctrl+";
    if (hb.modifiers & MOD_ALT) s += "Alt+";
    if (hb.modifiers & MOD_SHIFT) s += "Shift+";
    if (hb.modifiers & MOD_WIN) s += "Win+";

    if (hb.vk_code == VK_XBUTTON1) return s + "Mouse XButton1";
    if (hb.vk_code == VK_XBUTTON2) return s + "Mouse XButton2";
    if (hb.vk_code == VK_HOME) return s + "Home";
    if (hb.vk_code == VK_END) return s + "End";
    if (hb.vk_code == VK_PAUSE) return s + "Pause";
    if (hb.vk_code == VK_SPACE) return s + "Space";
    if (hb.vk_code >= VK_F1 && hb.vk_code <= VK_F12) {
        return s + "F" + std::to_string(hb.vk_code - VK_F1 + 1);
    }
    if ((hb.vk_code >= '0' && hb.vk_code <= '9') || (hb.vk_code >= 'A' && hb.vk_code <= 'Z')) {
        s.push_back(static_cast<char>(hb.vk_code));
        return s;
    }

    const UINT scan = MapVirtualKeyW(hb.vk_code, MAPVK_VK_TO_VSC);
    wchar_t name_buf[64]{};
    if (scan > 0 && GetKeyNameTextW(static_cast<LONG>(scan << 16), name_buf, 64) > 0) {
        return s + wide_to_utf8(name_buf);
    }
    return s + "VK_" + std::to_string(hb.vk_code);
}

bool send_wake_on_lan(const std::array<uint8_t, 6>& mac, const std::string& broadcast_ip) {
    std::array<uint8_t, 102> packet{};
    for (int i = 0; i < 6; ++i) packet[i] = 0xFF;
    for (int r = 0; r < 16; ++r) {
        std::memcpy(packet.data() + 6 + r * 6, mac.data(), 6);
    }

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    BOOL bcast = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bcast), sizeof(bcast));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(9);
    inet_pton(AF_INET, broadcast_ip.c_str(), &addr.sin_addr);

    const int sent = sendto(s, reinterpret_cast<const char*>(packet.data()),
                            static_cast<int>(packet.size()), 0,
                            reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    closesocket(s);
    return sent == static_cast<int>(packet.size());
}

namespace {
constexpr wchar_t kRunRegPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValName[] = L"DeskLink";
} // namespace

bool is_autostart_enabled() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD sz = 0;
    const LSTATUS st = RegQueryValueExW(key, kRunValName, nullptr, &type, nullptr, &sz);
    RegCloseKey(key);
    return st == ERROR_SUCCESS && sz > 0;
}

bool set_autostart_enabled(bool enabled, bool start_minimized) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = false;
    if (enabled) {
        std::wstring cmd = L"\"" + utf8_to_wide(get_exe_path()) + L"\"";
        if (start_minimized) {
            cmd += L" --minimized";
        }
        const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        ok = RegSetValueExW(key, kRunValName, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(cmd.c_str()), bytes) == ERROR_SUCCESS;
    } else {
        const LSTATUS st = RegDeleteValueW(key, kRunValName);
        ok = (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(key);
    return ok;
}

bool setup_firewall_rules(uint16_t realtime_port, uint16_t discovery_port, uint16_t bulk_port) {
    const std::wstring exe = utf8_to_wide(get_exe_path());
    auto run_netsh = [](const std::wstring& args) -> bool {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.lpVerb = L"open";
        sei.lpFile = L"netsh.exe";
        sei.lpParameters = args.c_str();
        sei.nShow = SW_HIDE;
        if (!ShellExecuteExW(&sei) || !sei.hProcess) return false;
        WaitForSingleObject(sei.hProcess, 10000);
        DWORD code = 1;
        GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
        return code == 0;
    };

    run_netsh(L"advfirewall firewall delete rule name=\"DeskLink Realtime\"");
    run_netsh(L"advfirewall firewall delete rule name=\"DeskLink Discovery\"");
    run_netsh(L"advfirewall firewall delete rule name=\"DeskLink Bulk\"");
    run_netsh(L"advfirewall firewall delete rule name=\"DeskLink mDNS\"");

    bool ok1 = run_netsh(L"advfirewall firewall add rule name=\"DeskLink Realtime\" dir=in action=allow protocol=UDP localport=" + std::to_wstring(realtime_port) + L" program=\"" + exe + L"\"");
    bool ok2 = run_netsh(L"advfirewall firewall add rule name=\"DeskLink Realtime\" dir=in action=allow protocol=TCP localport=" + std::to_wstring(realtime_port) + L" program=\"" + exe + L"\"");
    bool ok3 = run_netsh(L"advfirewall firewall add rule name=\"DeskLink Discovery\" dir=in action=allow protocol=UDP localport=" + std::to_wstring(discovery_port) + L" program=\"" + exe + L"\"");
    bool ok4 = run_netsh(L"advfirewall firewall add rule name=\"DeskLink Bulk\" dir=in action=allow protocol=TCP localport=" + std::to_wstring(bulk_port) + L" program=\"" + exe + L"\"");
    bool ok5 = run_netsh(L"advfirewall firewall add rule name=\"DeskLink mDNS\" dir=in action=allow protocol=UDP localport=5353 program=\"" + exe + L"\"");
    return ok1 && ok2 && ok3 && ok4 && ok5;
}

std::vector<ProcessAudioItem> enumerate_running_processes() {
    std::vector<ProcessAudioItem> items;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return items;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID > 4) {
                items.push_back({pe.th32ProcessID, wide_to_utf8(pe.szExeFile)});
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    std::sort(items.begin(), items.end(), [](const ProcessAudioItem& a, const ProcessAudioItem& b) {
        return a.name < b.name;
    });
    return items;
}

namespace {
bool enable_shutdown_privilege() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_PRIVILEGES tp{};
    if (!LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid)) {
        CloseHandle(token);
        return false;
    }
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    const BOOL ok = AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr);
    CloseHandle(token);
    return ok && GetLastError() == ERROR_SUCCESS;
}
} // namespace

bool lock_local_workstation() {
    return ::LockWorkStation() != 0;
}

bool suspend_local_workstation() {
    enable_shutdown_privilege();
    return SetSuspendState(FALSE, FALSE, FALSE) != 0;
}

bool shutdown_local_workstation() {
    enable_shutdown_privilege();
    return ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF, SHTDN_REASON_MAJOR_OTHER) != 0;
}

std::string open_file_dialog(void* owner_hwnd) {
    wchar_t file_buf[4096]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = static_cast<HWND>(owner_hwnd);
    ofn.lpstrFilter = L"All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        return wide_to_utf8(file_buf);
    }
    return {};
}

namespace {
int CALLBACK browse_cb(HWND hwnd, UINT uMsg, LPARAM, LPARAM lpData) {
    if (uMsg == BFFM_INITIALIZED && lpData) {
        SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, lpData);
    }
    return 0;
}
} // namespace

std::string browse_folder_dialog(void* owner_hwnd, const std::string& initial_dir) {
    const std::wstring init_w = utf8_to_wide(initial_dir);
    wchar_t display_name[MAX_PATH]{};
    BROWSEINFOW bi{};
    bi.hwndOwner = static_cast<HWND>(owner_hwnd);
    bi.pszDisplayName = display_name;
    bi.lpszTitle = L"Select Download Folder / Seleccionar Carpeta de Descargas";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    if (!init_w.empty()) {
        bi.lpfn = browse_cb;
        bi.lParam = reinterpret_cast<LPARAM>(init_w.c_str());
    }
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return {};
    wchar_t path_buf[4096]{};
    std::string out;
    if (SHGetPathFromIDListW(pidl, path_buf)) {
        out = wide_to_utf8(path_buf);
    }
    CoTaskMemFree(pidl);
    return out;
}

} // namespace desklink
