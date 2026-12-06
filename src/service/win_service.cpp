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
#include <chrono>
#include <mutex>
#include <string>

namespace desklink {

namespace {
std::mutex g_svc_status_mutex;
SERVICE_STATUS g_svc_status{};
SERVICE_STATUS_HANDLE g_svc_handle = nullptr;
HANDLE g_stop_event = nullptr;
HANDLE g_session_change_event = nullptr;

void report_svc_status(DWORD state, DWORD exit_code, DWORD wait_hint) {
    std::lock_guard<std::mutex> lock(g_svc_status_mutex);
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

DWORD find_active_session_id() {
    const DWORD console_sid = WTSGetActiveConsoleSessionId();
    PWTS_SESSION_INFOW sessions = nullptr;
    DWORD count = 0;
    if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count) && sessions) {
        DWORD active_fallback = 0xFFFFFFFF;
        bool console_is_active = false;
        for (DWORD i = 0; i < count; ++i) {
            if (sessions[i].State == WTSActive) {
                if (sessions[i].SessionId == console_sid) {
                    console_is_active = true;
                    break;
                }
                if (active_fallback == 0xFFFFFFFF) {
                    active_fallback = sessions[i].SessionId;
                }
            }
        }
        WTSFreeMemory(sessions);
        if (console_is_active && console_sid != 0xFFFFFFFF) {
            return console_sid;
        }
        if (active_fallback != 0xFFFFFFFF) {
            return active_fallback;
        }
    }
    return console_sid;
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

    if (!SetTokenInformation(dup_token, TokenSessionId, &session_id, sizeof(session_id))) {
        log_error("WinService: SetTokenInformation(TokenSessionId) failed, err=" + std::to_string(GetLastError()));
        CloseHandle(dup_token);
        return nullptr;
    }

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
    {
        std::lock_guard<std::mutex> lock(g_svc_status_mutex);
        g_svc_handle = RegisterServiceCtrlHandlerExW(WinService::kServiceName, service_ctrl_handler, nullptr);
    }
    if (!g_svc_handle) return;

    report_svc_status(SERVICE_START_PENDING, NO_ERROR, 3000);
    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_session_change_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE agent_stop_ev = CreateEventW(nullptr, TRUE, FALSE, L"Global\\DeskLinkAgentStopEvent");

    report_svc_status(SERVICE_RUNNING, NO_ERROR, 0);

    DWORD current_session = 0xFFFFFFFF;
    HANDLE agent_proc = nullptr;

    while (WaitForSingleObject(g_stop_event, 0) != WAIT_OBJECT_0) {
        const DWORD active_session = find_active_session_id();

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
                if (agent_stop_ev) SetEvent(agent_stop_ev);
                if (WaitForSingleObject(agent_proc, 1000) != WAIT_OBJECT_0) {
                    TerminateProcess(agent_proc, 0);
                }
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

bool has_direct_sas_privilege() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    bool allowed = false;
    DWORD ui_access = 0;
    DWORD ret_len = 0;
    if (GetTokenInformation(token, TokenUIAccess, &ui_access, sizeof(ui_access), &ret_len) && ui_access != 0) {
        allowed = true;
    }
    if (!allowed) {
        BYTE sid_buf[SECURITY_MAX_SID_SIZE]{};
        DWORD sid_sz = sizeof(sid_buf);
        if (CreateWellKnownSid(WinLocalSystemSid, nullptr, sid_buf, &sid_sz)) {
            BYTE user_buf[256]{};
            if (GetTokenInformation(token, TokenUser, user_buf, sizeof(user_buf), &ret_len)) {
                const auto* tu = reinterpret_cast<const TOKEN_USER*>(user_buf);
                if (EqualSid(tu->User.Sid, sid_buf)) {
                    allowed = true;
                }
            }
        }
    }
    CloseHandle(token);
    return allowed;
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
            if (!svc) {
                out_error = "OpenServiceW failed with error " + std::to_string(GetLastError());
                CloseServiceHandle(scm);
                return false;
            }
            if (!ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                                      SERVICE_ERROR_NORMAL, bin_path.c_str(),
                                      nullptr, nullptr, nullptr, nullptr, nullptr, kDisplayName)) {
                out_error = "ChangeServiceConfigW failed with error " + std::to_string(GetLastError());
                CloseServiceHandle(svc);
                CloseServiceHandle(scm);
                return false;
            }
        } else {
            out_error = "CreateServiceW failed with error " + std::to_string(GetLastError());
            CloseServiceHandle(scm);
            return false;
        }
    }

    bool started = true;
    if (!StartServiceW(svc, 0, nullptr)) {
        const DWORD err = GetLastError();
        if (err != ERROR_SERVICE_ALREADY_RUNNING) {
            out_error = "StartServiceW failed with error " + std::to_string(err);
            started = false;
        }
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return started;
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

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        SERVICE_STATUS cur{};
        if (QueryServiceStatus(svc, &cur) && cur.dwCurrentState == SERVICE_STOPPED) {
            break;
        }
        Sleep(100);
    }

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
    if (SessionAgent::try_send_sas()) {
        return true;
    }
    if (has_direct_sas_privilege()) {
        SendSAS(FALSE);
        return true;
    }
    log_warn("WinService: SAS injection unavailable (DeskLinkService/SessionAgent not active)");
    return false;
}

} // namespace desklink
