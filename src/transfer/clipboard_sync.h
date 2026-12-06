#pragma once

#include "common/config.h"
#include "protocol/messages.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace desklink {

struct ClipboardCallbacks {
    std::function<void(const ClipboardPayloadMsg&)> on_local_clipboard_changed;
    std::function<void(const std::vector<std::string>& file_paths)> on_local_files_copied;
};

/**
 * Windows clipboard listener & synchronizer:
 * - UTF-8 text, HTML, RTF, PNG / CF_DIBV5 (alpha-preserving via WIC), and CF_HDROP files
 * - SHA-256 loop guard & 5-attempt OpenClipboard retry
 */
class ClipboardSync {
public:
    ClipboardSync() = default;
    ~ClipboardSync();

    bool start(const TransferSettings& settings, ClipboardCallbacks callbacks);
    void stop();
    void update_settings(const TransferSettings& settings);

    void apply_remote_clipboard(const ClipboardPayloadMsg& msg);
    void set_local_file_drop(const std::vector<std::string>& file_paths);

private:
    void thread_proc();
    void handle_clipboard_update();
    static intptr_t __stdcall wnd_proc(void* hwnd, unsigned int msg, uintptr_t wparam, intptr_t lparam);

    TransferSettings settings_;
    std::mutex mutex_;
    ClipboardCallbacks callbacks_;

    uint64_t last_hash_ = 0;
    std::atomic<bool> suppress_next_{false};
    std::atomic<bool> running_{false};
    unsigned long thread_id_ = 0;
    void* hwnd_ = nullptr;
    std::thread worker_;

    uint32_t cf_html_ = 0;
    uint32_t cf_rtf_ = 0;
    uint32_t cf_png_ = 0;
    static ClipboardSync* instance_;
};

} // namespace desklink
