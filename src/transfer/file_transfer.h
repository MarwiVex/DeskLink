#pragma once

#include "common/config.h"
#include "protocol/messages.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace desklink {

class StreamingSha256;

enum class TransferStatus : uint8_t {
    PendingApproval = 0,
    InProgress = 1,
    Completed = 2,
    Rejected = 3,
    Failed = 4,
    Cancelled = 5
};

struct FileTransferItem {
    uint64_t transfer_id = 0;
    PeerId peer_id;
    std::string filename;
    std::string local_path;
    uint64_t total_bytes = 0;
    uint64_t transferred_bytes = 0;
    bool outgoing = false;
    bool is_drag_drop = false;
    TransferStatus status = TransferStatus::InProgress;
};

using BulkPacketSender = std::function<bool(const PeerId& target, const std::vector<uint8_t>& frame)>;
using FilesReceivedCallback = std::function<void(const PeerId& from, const std::vector<std::string>& saved_paths, bool is_drag_drop)>;

/**
 * Chunked background file transfer engine over encrypted Bulk TCP.
 * Supports Ctrl+C/Ctrl+V file transfers, edge Drag & Drop staging,
 * streaming SHA-256 verification, and large-transfer user confirmation.
 */
class FileTransferManager {
public:
    FileTransferManager() = default;
    ~FileTransferManager();

    FileTransferManager(const FileTransferManager&) = delete;
    FileTransferManager& operator=(const FileTransferManager&) = delete;

    void init(const TransferSettings& settings,
              BulkPacketSender sender,
              FilesReceivedCallback on_received);
    void update_settings(const TransferSettings& settings);

    void send_files(const PeerId& target_peer,
                    const std::vector<std::string>& file_paths,
                    bool is_drag_drop);

    void on_bulk_message(const PeerId& from_peer, MsgType type, const std::vector<uint8_t>& frame);

    void respond_to_offer(uint64_t transfer_id, bool accept);
    void cancel_transfer(uint64_t transfer_id);
    std::vector<FileTransferItem> transfers() const;

private:
    struct OutgoingState {
        FileTransferItem item;
        std::string source_path;
    };
    struct IncomingState {
        IncomingState() = default;
        ~IncomingState();
        IncomingState(IncomingState&&) noexcept = default;
        IncomingState& operator=(IncomingState&&) noexcept = default;

        FileTransferItem item;
        std::array<uint8_t, 32> expected_sha256{};
        std::unique_ptr<std::ofstream> ofs;
        std::unique_ptr<StreamingSha256> hasher;
        uint64_t write_cursor = 0;
        bool out_of_order = false;
    };
    struct WorkerEntry {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> finished;
    };

    void start_sending_chunks(uint64_t transfer_id);
    void reap_finished_workers();
    static void fail_incoming_locked(IncomingState& st);

    mutable std::mutex mutex_;
    TransferSettings settings_;
    BulkPacketSender sender_;
    FilesReceivedCallback on_received_;
    std::atomic<uint64_t> next_id_{1};

    std::map<uint64_t, OutgoingState> outgoing_;
    std::map<uint64_t, IncomingState> incoming_;

    std::mutex workers_mutex_;
    std::vector<WorkerEntry> workers_;
    std::atomic<bool> shutting_down_{false};
};

} // namespace desklink
