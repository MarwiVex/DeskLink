#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <sddl.h>
#include <sas.h>

#include "service/session_agent.h"

#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

namespace desklink {

namespace {
enum class AgentCmd : uint8_t {
    SendSas = 1,
    SendInputs = 2
};

void switch_to_active_input_desktop() {
    HDESK desk = OpenInputDesktop(0, FALSE,
                                  DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS |
                                  DESKTOP_CREATEWINDOW | DESKTOP_HOOKCONTROL);
    if (desk) {
        SetThreadDesktop(desk);
        CloseHandle(desk);
    }
}

void handle_pipe_client(HANDLE pipe) {
    while (true) {
        uint8_t cmd_raw = 0;
        DWORD rd = 0;
        if (!ReadFile(pipe, &cmd_raw, 1, &rd, nullptr) || rd != 1) {
            break;
        }
        const auto cmd = static_cast<AgentCmd>(cmd_raw);
        if (cmd == AgentCmd::SendSas) {
            SendSAS(FALSE);
        } else if (cmd == AgentCmd::SendInputs) {
            uint32_t count = 0;
            if (!ReadFile(pipe, &count, sizeof(count), &rd, nullptr) || rd != sizeof(count)) {
                break;
            }
            if (count == 0 || count > 256) break;

            std::vector<INPUT> inputs(count);
            const DWORD bytes_needed = count * static_cast<DWORD>(sizeof(INPUT));
            if (!ReadFile(pipe, inputs.data(), bytes_needed, &rd, nullptr) || rd != bytes_needed) {
                break;
            }
            switch_to_active_input_desktop();
            SendInput(count, inputs.data(), sizeof(INPUT));
        }
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
}
} // namespace

int SessionAgent::run_agent_main() {
    // Allow interactive users (Authenticated Users: AU) to connect to SYSTEM's pipe
    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)",
            SDDL_REVISION_1, &sd, nullptr)) {
        sa.lpSecurityDescriptor = sd;
    }

    HANDLE stop_ev = OpenEventW(SYNCHRONIZE, FALSE, L"Global\\DeskLinkAgentStopEvent");

    while (true) {
        if (stop_ev && WaitForSingleObject(stop_ev, 0) == WAIT_OBJECT_0) {
            break;
        }
        HANDLE pipe = CreateNamedPipeW(
            kPipeName,
            PIPE_ACCESS_INBOUND,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            4096, 16384, 1000,
            sa.lpSecurityDescriptor ? &sa : nullptr);

        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(250);
            continue;
        }

        if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            std::thread(handle_pipe_client, pipe).detach();
        } else {
            CloseHandle(pipe);
        }
    }

    if (stop_ev) CloseHandle(stop_ev);
    if (sd) LocalFree(sd);
    return 0;
}

bool SessionAgent::is_agent_available() {
    return WaitNamedPipeW(kPipeName, 50) != 0 || GetLastError() == ERROR_SEM_TIMEOUT;
}

bool SessionAgent::try_send_inputs(const tagINPUT* inputs, uint32_t count) {
    if (!inputs || count == 0 || count > 256) return false;

    static thread_local HANDLE cached_pipe = INVALID_HANDLE_VALUE;
    if (cached_pipe == INVALID_HANDLE_VALUE) {
        cached_pipe = CreateFileW(kPipeName, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (cached_pipe == INVALID_HANDLE_VALUE) {
            return false;
        }
    }

    const size_t total_sz = 1 + sizeof(uint32_t) + static_cast<size_t>(count) * sizeof(INPUT);
    std::vector<uint8_t> pkt(total_sz);
    pkt[0] = static_cast<uint8_t>(AgentCmd::SendInputs);
    std::memcpy(pkt.data() + 1, &count, sizeof(uint32_t));
    std::memcpy(pkt.data() + 1 + sizeof(uint32_t), inputs, static_cast<size_t>(count) * sizeof(INPUT));

    DWORD written = 0;
    if (!WriteFile(cached_pipe, pkt.data(), static_cast<DWORD>(pkt.size()), &written, nullptr) ||
        written != pkt.size()) {
        CloseHandle(cached_pipe);
        cached_pipe = INVALID_HANDLE_VALUE;
        return false;
    }
    return true;
}

bool SessionAgent::try_send_sas() {
    HANDLE pipe = CreateFileW(kPipeName, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        return false;
    }
    const uint8_t cmd = static_cast<uint8_t>(AgentCmd::SendSas);
    DWORD written = 0;
    const BOOL ok = WriteFile(pipe, &cmd, 1, &written, nullptr);
    CloseHandle(pipe);
    return ok && written == 1;
}

} // namespace desklink
