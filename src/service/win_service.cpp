#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <wtsapi32.h>
#include <sas.h>

#include "service/win_service.h"
#include "service/session_agent.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <atomic>
#include <string>

namespace desklink {

namespace {
SERVICE_STATUS g_svc_status{};
SERVICE_STATUS_HANDLE g_svc_handle = nullptr;
HANDLE g_stop_event = nullptr;
HANDLE g_session_change_event = nullptr;

void report_svc_status(DWORD state, DWORD exit_code, DWORD wait_hint) {
    static DWORD check_point = 1;
    g_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status.dwCurrentState = state;
    g_svc_status.dwWin32ExitCode = exit_code;
    g_svc_status.dwWaitHint = wait_hint;
    g_svc_status.dwControlsAccepted = (state == SERVICE_START_PENDING)
        ? 0
        : (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE);
    g_svc_status.dwCheckPoint = (state == SERVICE_RUNNING || state == SERVICE_STOPPED) ? 0 : check_point++;
    if (g_svc_handle) {
        SetServiceStatus(g_svc_handle, &g_svc_status);
    }
}

DWORD WINAPI service_ctrl_handler(DWORD ctrl, DWORD /*event_type*/, void* /*event_data*/, void* /*ctx*/) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        report_svc_status(SERVICE_STOP_PENDING, NO_ERROR, 3000);
        if (g_stop_event) SetEvent(g_stop_event);
        return NO_ERROR;
    }
    if (ctrl == SERVICE_CONTROL_SESSIONCHANGE) {
        if (g_session_change_event) SetEvent(g_session_change_event);
        return NO_ERROR;
    }
    return NO_ERROR;
}

HANDLE spawn_agent_in_session(DWORD session_id) {
    if (session_id == 0xFFFFFFFF) return nullptr;

    HANDLE sys_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &sys_token)) {
        return nullptr;
    }

    HANDLE dup_token = nullptr;
    const BOOL dup_ok = DuplicateTokenEx(
        sys_token, MAXIMUM_ALLOWED, nullptr,
        SecurityIdentification, TokenPrimary, &dup_token);
    CloseHandle(sys_token);
    if (!dup_ok || !dup_token) return nullptr;

    SetTokenInformation(dup_token, TokenSessionId, &session_id, sizeof(session_id));

    std::wstring cmd = L"\"" + utf8_to_wide(get_exe_path()) + L"\" --agent";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");

    PROCESS_INFORMATION pi{};
    const BOOL created = CreateProcessAsUserW(
        dup_token, nullptr, cmd.data(),
        nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW | HIGH_PRIORITY_CLASS,
        nullptr, nullptr, &si, &pi);
    CloseHandle(dup_token);

    if (!created) return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

void WINAPI service_main(DWORD /*argc*/, LPWSTR* /*argv*/) {
    g_svc_handle = RegisterServiceCtrlHandlerExW(WinService::kServiceName, service_ctrl_handler, nullptr);
    if (!g_svc_handle) return;

    report_svc_status(SERVICE_START_PENDING, NO_ERROR, 3000);
    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_session_change_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE agent_stop_ev = CreateEventW(nullptr, TRUE, FALSE, L"Global\\DeskLinkAgentStopEvent");

    report_svc_status(SERVICE_RUNNING, NO_ERROR, 0);

    DWORD current_session = 0xFFFFFFFF;
    HANDLE agent_proc = nullptr;

    while (WaitForSingleObject(g_stop_event, 0) != WAIT_OBJECT_0) {
        const DWORD active_session = WTSGetActiveConsoleSessionId();

        bool need_respawn = (active_session != 0xFFFFFFFF && active_session != current_session);
        if (agent_proc && WaitForSingleObject(agent_proc, 0) == WAIT_OBJECT_0) {
            CloseHandle(agent_proc);
            agent_proc = nullptr;
            need_respawn = true;
        }
        if (!agent_proc && active_session != 0xFFFFFFFF) {
            need_respawn = true;
        }

        if (need_respawn) {
            if (agent_proc) {
                TerminateProcess(agent_proc, 0);
                CloseHandle(agent_proc);
                agent_proc = nullptr;
            }
            if (agent_stop_ev) ResetEvent(agent_stop_ev);
            current_session = active_session;
            agent_proc = spawn_agent_in_session(current_session);
        }

        HANDLE waits[2] = {g_stop_event, g_session_change_event};
        WaitForMultipleObjects(2, waits, FALSE, 2000);
    }

    if (agent_stop_ev) SetEvent(agent_stop_ev);
    if (agent_proc) {
        if (WaitForSingleObject(agent_proc, 1500) != WAIT_OBJECT_0) {
            TerminateProcess(agent_proc, 0);
        }
        CloseHandle(agent_proc);
    }
    if (agent_stop_ev) CloseHandle(agent_stop_ev);
    if (g_session_change_event) { CloseHandle(g_session_change_event); g_session_change_event = nullptr; }
    if (g_stop_event) { CloseHandle(g_stop_event); g_stop_event = nullptr; }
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
            if (svc) {
                ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                                     SERVICE_ERROR_NORMAL, bin_path.c_str(),
                                     nullptr, nullptr, nullptr, nullptr, nullptr, kDisplayName);
            }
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

int WinService::run_service_main(const std::string& /*config_path*/) {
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
    if (SessionAgent::try_send_sas()) return true;
    SendSAS(FALSE);
    return true;
}

} // namespace desklink
