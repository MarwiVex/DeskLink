#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>

#include "common/config.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "core/desklink_app.h"
#include "service/session_agent.h"
#include "service/win_service.h"
#include "ui/ui_window.h"

#include <atomic>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace {
std::atomic<bool> g_headless_stop{false};

BOOL WINAPI headless_ctrl_handler(DWORD ctrl_type) {
    switch (ctrl_type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        g_headless_stop.store(true, std::memory_order_release);
        return TRUE;
    default:
        return FALSE;
    }
}

void attach_parent_console_if_needed() {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
        freopen_s(&f, "CONOUT$", "w", stderr);
    }
}

void print_help() {
    attach_parent_console_if_needed();
    std::cout << "DeskLink - Low-Latency P2P Windows Software KVM & LAN Audio Matrix\n\n"
              << "Usage: DeskLink.exe [options]\n"
              << "  --help                Show this help message and exit\n"
              << "  --minimized           Start minimized in the Windows System Tray\n"
              << "  --headless            Run background engine without GUI window\n"
              << "  --config <path>       Use custom JSON configuration file\n"
              << "  --service             Internal flag used by Windows SCM\n"
              << "  --agent               Internal Session Agent for UAC / Lock Screen desktop\n"
              << "  --install-service     Install & start DeskLinkService (requires Admin)\n"
              << "  --uninstall-service   Stop & remove DeskLinkService (requires Admin)\n"
              << "  --setup-firewall      Add Windows Firewall inbound rules (requires Admin)\n";
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool minimized = false;
    bool headless = false;
    bool run_service = false;
    bool run_agent = false;
    bool install_service = false;
    bool uninstall_service = false;
    bool setup_fw = false;
    bool show_help = false;
    std::string config_path = desklink::AppConfig::default_config_path();

    for (int i = 1; i < argc; ++i) {
        const std::string arg = desklink::wide_to_utf8(argv[i]);
        if (arg == "--help" || arg == "-h") show_help = true;
        else if (arg == "--minimized") minimized = true;
        else if (arg == "--headless") headless = true;
        else if (arg == "--service") run_service = true;
        else if (arg == "--agent") run_agent = true;
        else if (arg == "--install-service") install_service = true;
        else if (arg == "--uninstall-service") uninstall_service = true;
        else if (arg == "--setup-firewall") setup_fw = true;
        else if (arg == "--config" && i + 1 < argc) {
            config_path = desklink::wide_to_utf8(argv[++i]);
        }
    }
    if (argv) LocalFree(argv);

    if (show_help) {
        print_help();
        return 0;
    }

    desklink::init_dpi_awareness();

    if (install_service) {
        attach_parent_console_if_needed();
        std::string err;
        if (!desklink::WinService::install(err)) {
            std::cerr << "Error: " << err << "\n";
            return 1;
        }
        std::cout << "DeskLinkService installed and started.\n";
        return 0;
    }

    if (uninstall_service) {
        attach_parent_console_if_needed();
        std::string err;
        if (!desklink::WinService::uninstall(err)) {
            std::cerr << "Error: " << err << "\n";
            return 1;
        }
        std::cout << "DeskLinkService uninstalled.\n";
        return 0;
    }

    if (setup_fw) {
        attach_parent_console_if_needed();
        desklink::AppConfig cfg = desklink::AppConfig::create_default();
        cfg.load(config_path);
        const bool ok = desklink::setup_firewall_rules(
            cfg.network.realtime_port, cfg.network.discovery_port, cfg.network.bulk_port);
        std::cout << (ok ? "Firewall rules configured.\n" : "Failed to configure firewall rules.\n");
        return ok ? 0 : 1;
    }

    if (run_service) {
        return desklink::WinService::run_service_main(config_path);
    }

    if (run_agent) {
        return desklink::SessionAgent::run_agent_main();
    }

    HANDLE single_mutex = nullptr;
    if (!headless) {
        single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\DeskLinkSingleInstanceMutex");
        if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND existing = FindWindowW(L"DeskLinkMainWindow", nullptr);
            if (existing) {
                PostMessageW(existing, WM_APP + 100, 0, WM_LBUTTONUP);
            } else {
                MessageBoxW(nullptr,
                            L"DeskLink is already running in the background or System Tray.",
                            L"DeskLink", MB_OK | MB_ICONINFORMATION);
            }
            CloseHandle(single_mutex);
            return 0;
        }
    }

    desklink::Logger::instance().set_file_output(desklink::get_exe_dir() + "\\desklink.log");

    desklink::DeskLinkApp app;
    if (!app.start(config_path, headless)) {
        desklink::log_error("Failed to start DeskLink engine");
        if (!headless) {
            MessageBoxW(nullptr,
                        L"Failed to start DeskLink network engine (ports 24800/24802 may be in use).\nSee desklink.log for details.",
                        L"DeskLink Error", MB_OK | MB_ICONERROR);
        }
        if (single_mutex) CloseHandle(single_mutex);
        return 1;
    }

    const auto cfg = app.config_copy();
    if (headless) {
        attach_parent_console_if_needed();
        SetConsoleCtrlHandler(headless_ctrl_handler, TRUE);
        desklink::Logger::instance().set_console_output(true);
        std::cout << "DeskLink running headless. Press Ctrl+C to stop.\n";
        while (!g_headless_stop.load(std::memory_order_acquire)) {
            Sleep(100);
        }
        app.stop();
        if (single_mutex) CloseHandle(single_mutex);
        return 0;
    }

    desklink::UiWindow ui(app);
    const int rc = ui.run(minimized || cfg.start_minimized);
    app.stop();
    if (single_mutex) CloseHandle(single_mutex);
    return rc;
}
