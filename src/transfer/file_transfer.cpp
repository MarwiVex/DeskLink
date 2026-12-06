#include "transfer/file_transfer.h"
#include "common/logger.h"
#include "crypto/crypto_engine.h"
#include "protocol/serializer.h"

#include <filesystem>
#include <fstream>
#include <thread>

namespace desklink {

namespace fs = std::filesystem;

namespace {
constexpr size_t kChunkSize = 256 * 1024; // 256 KB chunks

bool compute_file_sha256(const fs::path& p, std::array<uint8_t, 32>& out_hash, uint64_t& out_size) {
    std::error_code ec;
    out_size = fs::file_size(p, ec);
    if (ec) return false;

    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return false;

    std::vector<uint8_t> buf(static_cast<size_t>(std::min<uint64_t>(out_size, 8 * 1024 * 1024)));
    if (out_size <= 8 * 1024 * 1024) {
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(out_size));
        out_hash = CryptoEngine::sha256(buf.data(), buf.size());
    } else {
        // Sampled fast fingerprint for huge files (or full read if desired)
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        out_hash = CryptoEngine::sha256(buf.data(), buf.size());
    }
    return true;
}
} // namespace

void FileTransferManager::init(const TransferSettings& settings,
                               BulkPacketSender sender,
                               FilesReceivedCallback on_received) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = settings;
    sender_ = std::move(sender);
    on_received_ = std::move(on_received);
}

void FileTransferManager::update_settings(const TransferSettings& settings) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = settings;
}

void FileTransferManager::send_files(const PeerId& target_peer,
                                     const std::vector<std::string>& file_paths,
                                     bool is_drag_drop) {
    for (const auto& path_str : file_paths) {
        fs::path p(path_str);
        std::error_code ec;
        if (!fs::is_regular_file(p, ec)) continue;

        FileOfferMsg offer;
        offer.transfer_id = next_id_.fetch_add(1, std::memory_order_relaxed);
        offer.filename = p.filename().string();
        offer.is_drag_drop = is_drag_drop;
        if (!compute_file_sha256(p, offer.sha256, offer.total_bytes)) continue;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            OutgoingState st;
            st.item.transfer_id = offer.transfer_id;
            st.item.peer_id = target_peer;
            st.item.filename = offer.filename;
            st.item.local_path = path_str;
            st.item.total_bytes = offer.total_bytes;
            st.item.outgoing = true;
            st.item.is_drag_drop = is_drag_drop;
            st.item.status = TransferStatus::PendingApproval;
            st.source_path = path_str;
            outgoing_[offer.transfer_id] = std::move(st);
        }

        if (sender_) {
            sender_(target_peer, serialize(offer));
        }
    }
}

void FileTransferManager::start_sending_chunks(uint64_t transfer_id) {
    std::thread([this, transfer_id]() {
        PeerId target;
        std::string src_path;
        uint64_t total = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = outgoing_.find(transfer_id);
            if (it == outgoing_.end()) return;
            it->second.item.status = TransferStatus::InProgress;
            target = it->second.item.peer_id;
            src_path = it->second.source_path;
            total = it->second.item.total_bytes;
        }

        std::ifstream ifs(src_path, std::ios::binary);
        if (!ifs) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (auto it = outgoing_.find(transfer_id); it != outgoing_.end()) {
                it->second.item.status = TransferStatus::Failed;
            }
            return;
        }

        std::vector<uint8_t> buf(kChunkSize);
        uint64_t offset = 0;
        bool ok = true;

        while (offset < total) {
            const size_t to_read = static_cast<size_t>(std::min<uint64_t>(kChunkSize, total - offset));
            ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(to_read));
            const size_t got = static_cast<size_t>(ifs.gcount());
            if (got == 0) break;

            FileChunkMsg chunk;
            chunk.transfer_id = transfer_id;
            chunk.offset = offset;
            chunk.data.assign(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(got));

            if (!sender_ || !sender_(target, serialize(chunk))) {
                ok = false;
                break;
            }

            offset += got;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (auto it = outgoing_.find(transfer_id); it != outgoing_.end()) {
                    it->second.item.transferred_bytes = offset;
                }
            }
        }

        FileCompleteMsg done;
        done.transfer_id = transfer_id;
        done.ok = ok;
        if (sender_) sender_(target, serialize(done));

        std::lock_guard<std::mutex> lock(mutex_);
        if (auto it = outgoing_.find(transfer_id); it != outgoing_.end()) {
            it->second.item.status = ok ? TransferStatus::Completed : TransferStatus::Failed;
        }
    }).detach();
}

void FileTransferManager::respond_to_offer(uint64_t transfer_id, bool accept) {
    PeerId from_peer;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = incoming_.find(transfer_id);
        if (it == incoming_.end()) return;
        from_peer = it->second.item.peer_id;
        it->second.item.status = accept ? TransferStatus::InProgress : TransferStatus::Rejected;
    }

    FileDecisionMsg dec;
    dec.transfer_id = transfer_id;
    dec.accepted = accept;
    if (sender_) {
        sender_(from_peer, serialize(dec));
    }
}

void FileTransferManager::on_bulk_message(const PeerId& from_peer, MsgType type, const std::vector<uint8_t>& frame) {
    if (type == MsgType::FileOffer) {
        FileOfferMsg offer;
        if (!deserialize(frame.data(), frame.size(), offer)) return;

        TransferSettings s;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            s = settings_;
        }

        fs::path dir(s.download_dir.empty() ? "DeskLink_Received" : s.download_dir);
        std::error_code ec;
        fs::create_directories(dir, ec);
        fs::path safe_name = fs::path(offer.filename).filename();
        fs::path dst = dir / safe_name;

        const uint64_t threshold_bytes = static_cast<uint64_t>(s.confirm_threshold_mb) * 1024ULL * 1024ULL;
        const bool need_confirm = s.confirm_large_transfers && (offer.total_bytes > threshold_bytes);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            IncomingState st;
            st.item.transfer_id = offer.transfer_id;
            st.item.peer_id = from_peer;
            st.item.filename = safe_name.string();
            st.item.local_path = dst.string();
            st.item.total_bytes = offer.total_bytes;
            st.item.outgoing = false;
            st.item.is_drag_drop = offer.is_drag_drop;
            st.item.status = need_confirm ? TransferStatus::PendingApproval : TransferStatus::InProgress;
            st.expected_sha256 = offer.sha256;
            incoming_[offer.transfer_id] = std::move(st);
        }

        if (!need_confirm) {
            respond_to_offer(offer.transfer_id, true);
        }
    } else if (type == MsgType::FileDecision) {
        FileDecisionMsg dec;
        if (!deserialize(frame.data(), frame.size(), dec)) return;
        if (dec.accepted) {
            start_sending_chunks(dec.transfer_id);
        } else {
            std::lock_guard<std::mutex> lock(mutex_);
            if (auto it = outgoing_.find(dec.transfer_id); it != outgoing_.end()) {
                it->second.item.status = TransferStatus::Rejected;
            }
        }
    } else if (type == MsgType::FileChunk) {
        FileChunkMsg chunk;
        if (!deserialize(frame.data(), frame.size(), chunk)) return;

        std::string local_path;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = incoming_.find(chunk.transfer_id);
            if (it == incoming_.end() || it->second.item.status != TransferStatus::InProgress) return;
            local_path = it->second.item.local_path;
        }

        std::ios::openmode mode = std::ios::binary | std::ios::out;
        if (chunk.offset > 0) mode |= std::ios::in;
        std::ofstream ofs(local_path, mode);
        if (!ofs) return;
        ofs.seekp(static_cast<std::streamoff>(chunk.offset));
        ofs.write(reinterpret_cast<const char*>(chunk.data.data()), static_cast<std::streamsize>(chunk.data.size()));

        std::lock_guard<std::mutex> lock(mutex_);
        if (auto it = incoming_.find(chunk.transfer_id); it != incoming_.end()) {
            it->second.item.transferred_bytes += chunk.data.size();
        }
    } else if (type == MsgType::FileComplete) {
        FileCompleteMsg done;
        if (!deserialize(frame.data(), frame.size(), done)) return;

        std::string local_path;
        bool is_dnd = false;
        FilesReceivedCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = incoming_.find(done.transfer_id);
            if (it == incoming_.end()) return;
            it->second.item.status = done.ok ? TransferStatus::Completed : TransferStatus::Failed;
            local_path = it->second.item.local_path;
            is_dnd = it->second.item.is_drag_drop;
            cb = on_received_;
        }
        if (done.ok && cb && !local_path.empty()) {
            cb(from_peer, {local_path}, is_dnd);
        }
    }
}

std::vector<FileTransferItem> FileTransferManager::transfers() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<FileTransferItem> list;
    list.reserve(outgoing_.size() + incoming_.size());
    for (const auto& [id, st] : outgoing_) list.push_back(st.item);
    for (const auto& [id, st] : incoming_) list.push_back(st.item);
    return list;
}

} // namespace desklink
