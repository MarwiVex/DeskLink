#pragma once

#include <cstdint>
#include <vector>

struct tagINPUT;

namespace desklink {

/**
 * Privileged Session Agent (--agent) spawned by DeskLinkService into the active
 * console session as SYSTEM, dynamically switching between Default and Winlogon
 * desktops via OpenInputDesktop / SetThreadDesktop.
 */
class SessionAgent {
public:
    static constexpr const wchar_t* kPipeName = L"\\\\.\\pipe\\DeskLinkPrivilegedIPC";

    static int run_agent_main();

    // Client-side helpers used by InputInjector / DeskLinkApp
    static bool is_agent_available();
    static bool try_send_inputs(const tagINPUT* inputs, uint32_t count);
    static bool try_send_sas();
};

} // namespace desklink
