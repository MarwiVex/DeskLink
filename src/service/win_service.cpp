#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <sas.h>

#include "service/win_service.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "core/desklink_app.h"

#include <atomic>
#include <thread>

namespace desklink {

namespace {
constexpr wchar_t kSasPipeName[] = L"\\\\.\\pipe\\DeskLinkServiceSAS";
SERVICE_STATUS g_svc_status{};
SERVICE_STATUS_HANDLE g_svc_handle = nullptr;
HANDLE g_stop_event = nullptr;
std::string g_service_cfg_path;

void report_svc_status(DWORD state, DWORD exit_code, DWORD wait_hint) {
    static DWORD check_point = 1;
    g_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status.dwCurrentState = state;
    g_svc_status.dwWin32ExitCode = exit_code;
    g_svc_status.dwWaitHint = wait_hint;
    g_svc_status.dwControlsAccepted = (state == SERVICE_START_PENDING) ? 0 : (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN);
    g_svc_status.dwCheckPoint = (state == SERVICE_RUNNING || state == SERVICE_STOPPED) ? 0 : check_point++;
    if (g_svc_handle) {
        SetServiceStatus(g_svc_handle, &g_svc_status);
    }
}

void WINAPI service_ctrl_handler(DWORD ctrl) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        report_svc_status(SERVICE_STOP_PENDING, NO_ERROR, 3000);
        if (g_stop_event) SetEvent(g_stop_event);
    }
}

void sas_pipe_loop(std::atomic<bool>& running) {
    while (running.load(std::memory_order_acquire)) {
        HANDLE pipe = CreateNamedPipeW(
            kSasPipeName,
            PIPE_ACCESS_INBOUND,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            4, 64, 64, 1000, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(250);
            continue;
        }
        if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            uint8_t cmd = 0;
            DWORD rd = 0;
            if (ReadFile(pipe, &cmd, 1, &rd, nullptr) && rd == 1 && cmd == 1) {
                SendSAS(FALSE);
            }
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

void WINAPI service_main(DWORD /*argc*/, LPWSTR* /*argv*/) {
    g_svc_handle = RegisterServiceCtrlHandlerW(WinService::kServiceName, service_ctrl_handler);
    if (!g_svc_handle) return;

    report_svc_status(SERVICE_START_PENDING, NO_ERROR, 3000);
    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    DeskLinkApp app;
    app.start(g_service_cfg_path.empty() ? AppConfig::default_config_path() : g_service_cfg_path, true);

    std::atomic<bool> pipe_running{true};
    std::thread pipe_thread(sas_pipe_loop, std::ref(pipe_running));

    report_svc_status(SERVICE_RUNNING, NO_ERROR, 0);
    WaitForSingleObject(g_stop_event, INFINITE);

    pipe_running.store(false, std::memory_order_release);
    // Unblock CreateNamedPipe/ConnectNamedPipe
    HANDLE wake = CreateFileW(kSasPipeName, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (wake != INVALID_HANDLE_VALUE) CloseHandle(wake);
    if (pipe_thread.joinable()) pipe_thread.join();

    app.stop();
    if (g_stop_event) {
        CloseHandle(g_stop_event);
        g_stop_event = nullptr;
    }
    report_svc_status(SERVICE_STOPPED, NO_ERROR, 0);
}
} // namespace

bool WinService::is_installed() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, kServiceName, SERVICE_QUERY_STATUS);
    const bool ok = (svc != nullptr);
    if (svc) CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok;
}

bool WinService::is_running() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, kServiceName, SERVICE_QUERY_STATUS);
    bool running = false;
    if (svc) {
        SERVICE_STATUS st{};
        if (QueryServiceStatus(svc, &st)) {
            running = (st.dwCurrentState == SERVICE_RUNNING);
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return running;
}

bool WinService::install(std::string& out_error) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        out_error = "Requires Administrator privileges to open Service Control Manager.";
        return false;
    }

    const std::wstring bin_path = L"\"" + utf8_to_wide(get_exe_path()) + L"\" --service";
    SC_HANDLE svc = CreateServiceW(
        scm, kServiceName, kDisplayName,
        SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
        SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
        bin_path.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);

    if (!svc) {
        if (GetLastError() == ERROR_SERVICE_EXISTS) {
            svc = OpenServiceW(scm, kServiceName, SERVICE_ALL_ACCESS);
        } else {
            out_error = "CreateServiceW failed with error " + std::to_string(GetLastError());
            CloseServiceHandle(scm);
            return false;
        }
    }

    if (svc) {
        StartServiceW(svc, 0, nullptr);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return true;
}

bool WinService::uninstall(std::string& out_error) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        out_error = "Requires Administrator privileges.";
        return false;
    }
    SC_HANDLE svc = OpenServiceW(scm, kServiceName, SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
    if (!svc) {
        out_error = "Service is not installed.";
        CloseServiceHandle(scm);
        return false;
    }
    SERVICE_STATUS st{};
    ControlService(svc, SERVICE_CONTROL_STOP, &st);
    Sleep(300);
    const BOOL ok = DeleteService(svc);
    if (!ok) {
        out_error = "DeleteService failed with error " + std::to_string(GetLastError());
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok != 0;
}

int WinService::run_service_main(const std::string& config_path) {
    g_service_cfg_path = config_path;
    SERVICE_TABLE_ENTRYW table[] = {
        {const_cast<LPWSTR>(kServiceName), service_main},
        {nullptr, nullptr}
    };
    if (!StartServiceCtrlDispatcherW(table)) {
        return 1;
    }
    return 0;
}

bool WinService::trigger_sas_via_service() {
    HANDLE pipe = CreateFileW(kSasPipeName, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe != INVALID_HANDLE_VALUE) {
        uint8_t cmd = 1;
        DWORD written = 0;
        const BOOL ok = WriteFile(pipe, &cmd, 1, &written, nullptr);
        CloseHandle(pipe);
        if (ok && written == 1) return true;
    }
    SendSAS(FALSE);
    return true;
}

} // namespace desklink
