#pragma once

#include <string>

namespace desklink {

class WinService {
public:
    static constexpr const wchar_t* kServiceName = L"DeskLinkService";
    static constexpr const wchar_t* kDisplayName = L"DeskLink Privileged Input Agent Service";

    static bool is_installed();
    static bool is_running();
    static bool install(std::string& out_error);
    static bool uninstall(std::string& out_error);

    // Invoked when launched with --service by Windows SCM (spawns --agent in active session)
    static int run_service_main(const std::string& config_path);

    // Trigger Ctrl+Alt+Del via SessionAgent or direct SendSAS
    static bool trigger_sas_via_service();
};

} // namespace desklink
