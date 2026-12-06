#pragma once

#include "common/types.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace desklink {

using EdgeDropTriggeredCallback = std::function<void(const PeerId& target_peer,
                                                     int32_t drop_x, int32_t drop_y,
                                                     const std::vector<std::string>& file_paths)>;

/**
 * Native OLE Edge Drag & Drop bridge:
 * - Creates 2px invisible IDropTarget edge strips along active shared screen edges
 * - Detects files dragged onto a shared edge, extracts CF_HDROP paths, and triggers transfer + focus jump
 * - Provides OLE DoDragDrop launcher on target PC with CF_HDROP + CFSTR_FILEDESCRIPTORW + IStream
 */
class EdgeDragDropManager {
public:
    EdgeDragDropManager() = default;
    ~EdgeDragDropManager();

    bool start(EdgeDropTriggeredCallback on_edge_drop);
    void stop();

    void update_edge_strips(const PeerId& local_peer_id, const std::vector<SharedEdgeSegment>& edges);

    // Launches native OLE drag operation on target PC when files finish arriving via edge drop
    void trigger_received_drop(const std::vector<std::string>& saved_paths);

private:
    void thread_proc();
    void rebuild_windows_on_thread();
    void update_strip_hit_test(bool allow_drop_hit);
    static intptr_t __stdcall strip_wnd_proc(void* hwnd, unsigned int msg, uintptr_t wparam, intptr_t lparam);

    EdgeDropTriggeredCallback on_edge_drop_;
    std::mutex mutex_;
    std::vector<SharedEdgeSegment> pending_edges_;
    std::vector<std::string> pending_drop_paths_;

    std::atomic<bool> running_{false};
    std::atomic<bool> ole_drag_active_{false};
    std::atomic<bool> drag_from_outside_{false};
    bool strips_clickable_ = false;
    bool prev_lbutton_down_ = false;
    unsigned long thread_id_ = 0;
    void* ready_event_ = nullptr;
    std::thread worker_;
    std::vector<void*> strip_hwnds_;
};

} // namespace desklink
