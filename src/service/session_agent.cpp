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
#include "common/logger.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace desklink {

namespace {
constexpr DWORD kMaxPipeInstances = 4;
constexpr uint32_t kMaxInputBatch = 256;

enum class AgentCmd : uint8_t {
    SendSas = 1,
    SendInputs = 2
};

struct ClientWorker {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
};

struct ClientPipeHolder {
    std::mutex mutex;
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::atomic<uint64_t> last_miss_tick_ms{0};

    ~ClientPipeHolder() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }
};

ClientPipeHolder& client_pipe_holder() {
    static ClientPipeHolder holder;
    return holder;
}

void close_client_pipe_locked(ClientPipeHolder& holder) {
    if (holder.handle != INVALID_HANDLE_VALUE) {
        CloseHandle(holder.handle);
        holder.handle = INVALID_HANDLE_VALUE;
    }
}

bool ensure_client_pipe_locked(ClientPipeHolder& holder) {
    if (holder.handle != INVALID_HANDLE_VALUE) {
        return true;
    }
    holder.handle = CreateFileW(
        SessionAgent::kPipeName,
        GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        0,
        nullptr);
    return holder.handle != INVALID_HANDLE_VALUE;
}

bool write_packet_with_retry_locked(ClientPipeHolder& holder, const uint8_t* data, DWORD size) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!ensure_client_pipe_locked(holder)) {
            return false;
        }
        DWORD written = 0;
        if (WriteFile(holder.handle, data, size, &written, nullptr) && written == size) {
            return true;
        }
        close_client_pipe_locked(holder);
    }
    return false;
}

// Returns: 0 = io_ev signaled, 1 = stop_ev signaled, 2 = timeout, -1 = error
int wait_io_or_stop(HANDLE io_ev, HANDLE stop_ev, DWORD timeout_ms) {
    if (stop_ev) {
        HANDLE waits[2] = {stop_ev, io_ev};
        const DWORD r = WaitForMultipleObjects(2, waits, FALSE, timeout_ms);
        if (r == WAIT_OBJECT_0) return 1;
        if (r == WAIT_OBJECT_0 + 1) return 0;
        if (r == WAIT_TIMEOUT) return 2;
        return -1;
    }
    const DWORD r = WaitForSingleObject(io_ev, timeout_ms);
    if (r == WAIT_OBJECT_0) return 0;
    if (r == WAIT_TIMEOUT) return 2;
    return -1;
}

bool read_exact_overlapped(HANDLE pipe, void* dst, DWORD len, HANDLE stop_ev, HANDLE read_ev) {
    DWORD total_read = 0;
    auto* out = static_cast<uint8_t*>(dst);
    while (total_read < len) {
        if (stop_ev && WaitForSingleObject(stop_ev, 0) == WAIT_OBJECT_0) {
            return false;
        }
        ResetEvent(read_ev);
        OVERLAPPED ov{};
        ov.hEvent = read_ev;
        DWORD chunk = 0;
        const BOOL ok = ReadFile(pipe, out + total_read, len - total_read, &chunk, &ov);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            while (true) {
                const int w = wait_io_or_stop(read_ev, stop_ev, 500);
                if (w == 0) {
                    if (!GetOverlappedResult(pipe, &ov, &chunk, FALSE)) {
                        return false;
                    }
                    break;
                }
                if (w == 2) {
                    continue;
                }
                CancelIoEx(pipe, &ov);
                return false;
            }
        }
        if (chunk == 0) {
            return false;
        }
        total_read += chunk;
    }
    return true;
}

bool switch_to_active_input_desktop() {
    HDESK desk = OpenInputDesktop(0, FALSE,
                                  DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS |
                                  DESKTOP_CREATEWINDOW | DESKTOP_HOOKCONTROL);
    if (!desk) {
        return false;
    }
    const BOOL ok = SetThreadDesktop(desk);
    if (!ok) {
        log_warn("SessionAgent: SetThreadDesktop failed, err=" + std::to_string(GetLastError()));
    }
    CloseDesktop(desk);
    return ok != FALSE;
}

void handle_pipe_client(HANDLE pipe, HANDLE stop_ev, std::shared_ptr<std::atomic<bool>> done) {
    HANDLE read_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (read_ev) {
        while (true) {
            uint8_t cmd_raw = 0;
            if (!read_exact_overlapped(pipe, &cmd_raw, 1, stop_ev, read_ev)) {
                break;
            }
            const auto cmd = static_cast<AgentCmd>(cmd_raw);
            if (cmd == AgentCmd::SendSas) {
                SendSAS(FALSE);
            } else if (cmd == AgentCmd::SendInputs) {
                uint32_t count = 0;
                if (!read_exact_overlapped(pipe, &count, sizeof(count), stop_ev, read_ev)) {
                    break;
                }
                if (count == 0 || count > kMaxInputBatch) {
                    break;
                }

                std::vector<INPUT> inputs(count);
                const DWORD bytes_needed = count * static_cast<DWORD>(sizeof(INPUT));
                if (!read_exact_overlapped(pipe, inputs.data(), bytes_needed, stop_ev, read_ev)) {
                    break;
                }
                if (switch_to_active_input_desktop()) {
                    SendInput(count, inputs.data(), sizeof(INPUT));
                }
            } else {
                break;
            }
        }
        CloseHandle(read_ev);
    }
    CancelIo(pipe);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    done->store(true, std::memory_order_release);
}

void reap_finished_workers(std::vector<ClientWorker>& workers) {
    for (auto it = workers.begin(); it != workers.end();) {
        if (it->done->load(std::memory_order_acquire)) {
            if (it->thread.joinable()) {
                it->thread.join();
            }
            it = workers.erase(it);
        } else {
            ++it;
        }
    }
}
} // namespace

int SessionAgent::run_agent_main() {
    // Restrict pipe access strictly to LocalSystem (SY) and Built-in Administrators (BA)
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;SY)(A;;GA;;;BA)",
            SDDL_REVISION_1, &sd, nullptr) || !sd) {
        log_error("SessionAgent: failed to build pipe security descriptor, err=" + std::to_string(GetLastError()));
        return 1;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    sa.lpSecurityDescriptor = sd;

    HANDLE stop_ev = OpenEventW(SYNCHRONIZE, FALSE, L"Global\\DeskLinkAgentStopEvent");
    HANDLE connect_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!connect_ev) {
        if (stop_ev) CloseHandle(stop_ev);
        LocalFree(sd);
        return 1;
    }

    std::vector<ClientWorker> workers;
    workers.reserve(kMaxPipeInstances);

    while (true) {
        reap_finished_workers(workers);

        if (stop_ev && WaitForSingleObject(stop_ev, 0) == WAIT_OBJECT_0) {
            break;
        }

        if (workers.size() >= kMaxPipeInstances) {
            if (stop_ev) {
                if (WaitForSingleObject(stop_ev, 50) == WAIT_OBJECT_0) {
                    break;
                }
            } else {
                Sleep(50);
            }
            continue;
        }

        DWORD open_mode = PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED;
        if (workers.empty()) {
            open_mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
        }

        HANDLE pipe = CreateNamedPipeW(
            kPipeName,
            open_mode,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            kMaxPipeInstances,
            4096, 32768, 1000,
            &sa);

        if (pipe == INVALID_HANDLE_VALUE) {
            if (stop_ev) {
                if (WaitForSingleObject(stop_ev, 250) == WAIT_OBJECT_0) {
                    break;
                }
            } else {
                Sleep(250);
            }
            continue;
        }

        ResetEvent(connect_ev);
        OVERLAPPED ov{};
        ov.hEvent = connect_ev;

        bool connected = false;
        bool stop_requested = false;
        const BOOL conn_ok = ConnectNamedPipe(pipe, &ov);
        if (conn_ok) {
            connected = true;
        } else {
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (err == ERROR_IO_PENDING) {
                while (true) {
                    const int w = wait_io_or_stop(connect_ev, stop_ev, 250);
                    if (w == 0) {
                        DWORD dummy = 0;
                        connected = (GetOverlappedResult(pipe, &ov, &dummy, FALSE) != FALSE);
                        break;
                    }
                    if (w == 2) {
                        reap_finished_workers(workers);
                        continue;
                    }
                    CancelIoEx(pipe, &ov);
                    stop_requested = (w == 1);
                    break;
                }
            }
        }

        if (stop_requested) {
            CloseHandle(pipe);
            break;
        }

        if (connected) {
            auto done = std::make_shared<std::atomic<bool>>(false);
            std::thread th(handle_pipe_client, pipe, stop_ev, done);
            workers.push_back(ClientWorker{std::move(th), std::move(done)});
        } else {
            CloseHandle(pipe);
        }
    }

    for (auto& w : workers) {
        if (w.thread.joinable()) {
            w.thread.join();
        }
    }
    workers.clear();

    CloseHandle(connect_ev);
    if (stop_ev) CloseHandle(stop_ev);
    LocalFree(sd);
    return 0;
}

bool SessionAgent::is_agent_available() {
    return WaitNamedPipeW(kPipeName, 50) != 0 || GetLastError() == ERROR_SEM_TIMEOUT;
}

bool SessionAgent::try_send_inputs(const tagINPUT* inputs, uint32_t count) {
    if (!inputs || count == 0) return false;

    auto& holder = client_pipe_holder();
    const uint64_t now_ms = GetTickCount64();
    const uint64_t miss_ms = holder.last_miss_tick_ms.load(std::memory_order_relaxed);
    if (miss_ms != 0 && (now_ms - miss_ms) < 2000ULL) {
        return false;
    }

    std::lock_guard<std::mutex> lock(holder.mutex);

    uint32_t offset = 0;
    while (offset < count) {
        const uint32_t batch = std::min(kMaxInputBatch, count - offset);
        const size_t payload_bytes = static_cast<size_t>(batch) * sizeof(INPUT);
        const size_t total_sz = 1 + sizeof(uint32_t) + payload_bytes;

        std::vector<uint8_t> pkt(total_sz);
        pkt[0] = static_cast<uint8_t>(AgentCmd::SendInputs);
        std::memcpy(pkt.data() + 1, &batch, sizeof(uint32_t));
        std::memcpy(pkt.data() + 1 + sizeof(uint32_t), inputs + offset, payload_bytes);

        if (!write_packet_with_retry_locked(holder, pkt.data(), static_cast<DWORD>(pkt.size()))) {
            holder.last_miss_tick_ms.store(GetTickCount64(), std::memory_order_relaxed);
            return false;
        }
        offset += batch;
    }
    holder.last_miss_tick_ms.store(0, std::memory_order_relaxed);
    return true;
}

bool SessionAgent::try_send_sas() {
    auto& holder = client_pipe_holder();
    std::lock_guard<std::mutex> lock(holder.mutex);

    const uint8_t cmd = static_cast<uint8_t>(AgentCmd::SendSas);
    return write_packet_with_retry_locked(holder, &cmd, 1);
}

} // namespace desklink
