#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <bcrypt.h>

#include "transfer/file_transfer.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "crypto/crypto_engine.h"
#include "protocol/serializer.h"

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <thread>

namespace desklink {

namespace fs = std::filesystem;

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

class StreamingSha256 {
public:
    StreamingSha256() = default;
    ~StreamingSha256() { reset(); }

    StreamingSha256(const StreamingSha256&) = delete;
    StreamingSha256& operator=(const StreamingSha256&) = delete;

    bool init() {
        reset();
        if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
            alg_ = nullptr;
            return false;
        }
        if (!NT_SUCCESS(BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0))) {
            hash_ = nullptr;
            reset();
            return false;
        }
        return true;
    }

    bool update(const uint8_t* data, size_t len) {
        if (!hash_) return false;
        if (len == 0) return true;
        if (!data) return false;
        size_t pos = 0;
        while (pos < len) {
            const ULONG chunk = static_cast<ULONG>(std::min<size_t>(len - pos, 0x40000000ULL));
            if (!NT_SUCCESS(BCryptHashData(hash_, const_cast<PUCHAR>(data + pos), chunk, 0))) {
                return false;
            }
            pos += chunk;
        }
        return true;
    }

    bool finish(std::array<uint8_t, 32>& out_hash) {
        if (!hash_) return false;
        const bool ok = NT_SUCCESS(BCryptFinishHash(hash_, out_hash.data(),
                                                     static_cast<ULONG>(out_hash.size()), 0));
        reset();
        return ok;
    }

private:
    void reset() {
        if (hash_) {
            BCryptDestroyHash(hash_);
            hash_ = nullptr;
        }
        if (alg_) {
            BCryptCloseAlgorithmProvider(alg_, 0);
            alg_ = nullptr;
        }
    }

    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

FileTransferManager::IncomingState::~IncomingState() = default;

namespace {
constexpr size_t kChunkSize = 256 * 1024;       // 256 KB network chunks
constexpr size_t kHashBufSize = 1024 * 1024;    // 1 MB streaming SHA-256 chunks

fs::path utf8_path(const std::string& utf8) {
    return fs::path(utf8_to_wide(utf8));
}

std::string path_to_utf8(const fs::path& p) {
    return wide_to_utf8(p.wstring());
}

bool compute_file_sha256(const fs::path& p, std::array<uint8_t, 32>& out_hash, uint64_t& out_size) {
    std::error_code ec;
    out_size = fs::file_size(p, ec);
    if (ec) return false;

    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return false;

    StreamingSha256 hasher;
    if (!hasher.init()) return false;

    std::vector<uint8_t> buf(kHashBufSize);
    uint64_t total_read = 0;
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = ifs.gcount();
        if (got > 0) {
            if (!hasher.update(buf.data(), static_cast<size_t>(got))) {
                return false;
            }
            total_read += static_cast<uint64_t>(got);
        }
    }
    if (ifs.bad() || total_read != out_size) {
        return false;
    }
    return hasher.finish(out_hash);
}

bool is_windows_reserved_device_name(const std::wstring& stem) {
    if (stem.empty() || stem.size() > 4) return false;
    std::wstring upper;
    upper.reserve(stem.size());
    for (wchar_t ch : stem) {
        if (ch > 0x7F) return false;
        upper.push_back(static_cast<wchar_t>(std::towupper(ch)));
    }
    if (upper == L"CON" || upper == L"PRN" || upper == L"AUX" || upper == L"NUL") {
        return true;
    }
    if (upper.size() == 4 &&
        (upper.rfind(L"COM", 0) == 0 || upper.rfind(L"LPT", 0) == 0) &&
        upper[3] >= L'1' && upper[3] <= L'9') {
        return true;
    }
    return false;
}

std::string sanitize_windows_filename(const std::string& raw_name) {
    const size_t slash = raw_name.find_last_of("/\\");
    const std::string leaf = (slash == std::string::npos) ? raw_name : raw_name.substr(slash + 1);

    std::wstring w = utf8_to_wide(leaf);
    for (wchar_t& ch : w) {
        if (ch < 0x20 || ch == 0x7F ||
            ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' ||
            ch == L'/' || ch == L'\\' || ch == L'|' || ch == L'?' || ch == L'*') {
            ch = L'_';
        }
    }

    while (!w.empty() && (w.back() == L' ' || w.back() == L'.')) {
        w.pop_back();
    }
    while (!w.empty() && w.front() == L' ') {
        w.erase(w.begin());
    }

    if (w.empty() || w == L"." || w == L"..") {
        w = L"unnamed_file";
    }

    const size_t dot_pos = w.find(L'.');
    const std::wstring base_stem = (dot_pos == std::wstring::npos) ? w : w.substr(0, dot_pos);
    if (is_windows_reserved_device_name(base_stem)) {
        w.insert(w.begin(), L'_');
    }

    constexpr size_t kMaxNameChars = 200;
    if (w.size() > kMaxNameChars) {
        const size_t ext_pos = w.rfind(L'.');
        if (ext_pos != std::wstring::npos && ext_pos > 0 && (w.size() - ext_pos) <= 24) {
            const std::wstring ext = w.substr(ext_pos);
            w = w.substr(0, kMaxNameChars - ext.size()) + ext;
        } else {
            w.resize(kMaxNameChars);
        }
        while (!w.empty() && (w.back() == L' ' || w.back() == L'.')) {
            w.pop_back();
        }
        if (w.empty()) w = L"unnamed_file";
    }

    return wide_to_utf8(w);
}

bool paths_equal_icase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

template <typename IncomingMap>
std::pair<std::string, fs::path> resolve_unique_dest_path(
    const fs::path& dir,
    const std::string& sanitized_name,
    const IncomingMap& incoming) {

    auto is_taken = [&](const fs::path& candidate) -> bool {
        std::error_code ec;
        if (fs::exists(candidate, ec)) return true;
        const std::wstring cand_norm = candidate.lexically_normal().wstring();
        for (const auto& [id, st] : incoming) {
            (void)id;
            if (st.item.status == TransferStatus::Rejected ||
                st.item.status == TransferStatus::Failed ||
                st.item.status == TransferStatus::Cancelled) {
                continue;
            }
            const std::wstring existing_norm = utf8_path(st.item.local_path).lexically_normal().wstring();
            if (paths_equal_icase(cand_norm, existing_norm)) return true;
        }
        return false;
    };

    const fs::path initial_rel = utf8_path(sanitized_name);
    const fs::path initial_dst = dir / initial_rel;
    if (!is_taken(initial_dst)) {
        return {sanitized_name, initial_dst};
    }

    const std::wstring wname = initial_rel.wstring();
    const size_t dot_pos = wname.rfind(L'.');
    std::wstring stem;
    std::wstring ext;
    if (dot_pos != std::wstring::npos && dot_pos > 0) {
        stem = wname.substr(0, dot_pos);
        ext = wname.substr(dot_pos);
    } else {
        stem = wname;
    }

    for (uint32_t idx = 1; idx < 100000; ++idx) {
        const std::wstring candidate_w = stem + L" (" + std::to_wstring(idx) + L")" + ext;
        const fs::path candidate_dst = dir / fs::path(candidate_w);
        if (!is_taken(candidate_dst)) {
            return {wide_to_utf8(candidate_w), candidate_dst};
        }
    }

    return {sanitized_name, initial_dst};
}
} // namespace

FileTransferManager::~FileTransferManager() {
    shutting_down_.store(true, std::memory_order_release);

    std::vector<WorkerEntry> to_join;
    {
        std::lock_guard<std::mutex> wlock(workers_mutex_);
        to_join = std::move(workers_);
        workers_.clear();
    }
    for (auto& w : to_join) {
        if (w.thread.joinable()) {
            w.thread.join();
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [id, st] : incoming_) {
        (void)id;
        if (st.ofs && st.ofs->is_open()) {
            st.ofs->close();
        }
        st.ofs.reset();
        st.hasher.reset();
    }
}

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
    std::vector<fs::path> collected_files;
    for (const auto& path_str : file_paths) {
        const fs::path p = utf8_path(path_str);
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) {
            collected_files.push_back(p);
        } else if (fs::is_directory(p, ec)) {
            fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec);
            fs::recursive_directory_iterator end;
            for (; it != end && !ec; it.increment(ec)) {
                std::error_code entry_ec;
                if (it->is_regular_file(entry_ec)) {
                    collected_files.push_back(it->path());
                }
            }
        }
    }

    BulkPacketSender sender_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sender_copy = sender_;
    }

    for (const auto& file_path : collected_files) {
        FileOfferMsg offer;
        offer.transfer_id = next_id_.fetch_add(1, std::memory_order_relaxed);
        offer.filename = sanitize_windows_filename(wide_to_utf8(file_path.filename().wstring()));
        offer.is_drag_drop = is_drag_drop;
        if (!compute_file_sha256(file_path, offer.sha256, offer.total_bytes)) continue;

        const std::string utf8_src = path_to_utf8(file_path);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            OutgoingState st;
            st.item.transfer_id = offer.transfer_id;
            st.item.peer_id = target_peer;
            st.item.filename = offer.filename;
            st.item.local_path = utf8_src;
            st.item.total_bytes = offer.total_bytes;
            st.item.outgoing = true;
            st.item.is_drag_drop = is_drag_drop;
            st.item.status = TransferStatus::PendingApproval;
            st.source_path = utf8_src;
            outgoing_[offer.transfer_id] = std::move(st);
        }

        if (sender_copy) {
            sender_copy(target_peer, serialize(offer));
        }
    }
}

void FileTransferManager::reap_finished_workers() {
    std::vector<WorkerEntry> done;
    {
        std::lock_guard<std::mutex> wlock(workers_mutex_);
        auto it = workers_.begin();
        while (it != workers_.end()) {
            if (it->finished && it->finished->load(std::memory_order_acquire)) {
                done.push_back(std::move(*it));
                it = workers_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& w : done) {
        if (w.thread.joinable()) {
            w.thread.join();
        }
    }
}

void FileTransferManager::start_sending_chunks(uint64_t transfer_id) {
    if (shutting_down_.load(std::memory_order_acquire)) return;
    reap_finished_workers();

    auto finished = std::make_shared<std::atomic<bool>>(false);
    std::lock_guard<std::mutex> wlock(workers_mutex_);
    if (shutting_down_.load(std::memory_order_acquire)) return;

    std::thread thr([this, transfer_id, finished]() {
        struct DoneGuard {
            std::shared_ptr<std::atomic<bool>> flag;
            ~DoneGuard() {
                if (flag) flag->store(true, std::memory_order_release);
            }
        } guard{finished};

        PeerId target;
        std::string src_path;
        uint64_t total = 0;
        BulkPacketSender sender_copy;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = outgoing_.find(transfer_id);
            if (it == outgoing_.end() || it->second.item.status == TransferStatus::Cancelled) {
                return;
            }
            it->second.item.status = TransferStatus::InProgress;
            target = it->second.item.peer_id;
            src_path = it->second.source_path;
            total = it->second.item.total_bytes;
            sender_copy = sender_;
        }

        std::ifstream ifs(utf8_path(src_path), std::ios::binary);
        if (!ifs) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (auto it = outgoing_.find(transfer_id); it != outgoing_.end()) {
                if (it->second.item.status != TransferStatus::Cancelled) {
                    it->second.item.status = TransferStatus::Failed;
                }
            }
            if (sender_copy) {
                FileCompleteMsg fail_msg{transfer_id, false};
                sender_copy(target, serialize(fail_msg));
            }
            return;
        }

        std::vector<uint8_t> buf(kChunkSize);
        uint64_t offset = 0;
        bool ok = true;
        bool cancelled = false;

        while (offset < total) {
            if (shutting_down_.load(std::memory_order_acquire)) {
                cancelled = true;
                ok = false;
                break;
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto it = outgoing_.find(transfer_id);
                if (it == outgoing_.end() || it->second.item.status == TransferStatus::Cancelled) {
                    cancelled = true;
                    ok = false;
                    break;
                }
            }

            const size_t to_read = static_cast<size_t>(std::min<uint64_t>(kChunkSize, total - offset));
            ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(to_read));
            const size_t got = static_cast<size_t>(ifs.gcount());
            if (got == 0 || ifs.bad()) {
                ok = false;
                break;
            }

            FileChunkMsg chunk;
            chunk.transfer_id = transfer_id;
            chunk.offset = offset;
            chunk.data.assign(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(got));

            if (!sender_copy || !sender_copy(target, serialize(chunk))) {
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

        if (offset != total) {
            ok = false;
        }

        if (!shutting_down_.load(std::memory_order_acquire) && sender_copy) {
            FileCompleteMsg done;
            done.transfer_id = transfer_id;
            done.ok = ok && !cancelled;
            sender_copy(target, serialize(done));
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (auto it = outgoing_.find(transfer_id); it != outgoing_.end()) {
            if (it->second.item.status != TransferStatus::Cancelled) {
                it->second.item.status = ok ? TransferStatus::Completed : TransferStatus::Failed;
            }
        }
    });

    workers_.push_back(WorkerEntry{std::move(thr), std::move(finished)});
}

void FileTransferManager::fail_incoming_locked(IncomingState& st) {
    if (st.ofs && st.ofs->is_open()) {
        st.ofs->close();
    }
    st.ofs.reset();
    st.hasher.reset();
    if (st.item.status != TransferStatus::Cancelled) {
        st.item.status = TransferStatus::Failed;
    }
    if (!st.item.local_path.empty()) {
        std::error_code ec;
        fs::remove(utf8_path(st.item.local_path), ec);
    }
}

void FileTransferManager::respond_to_offer(uint64_t transfer_id, bool accept) {
    PeerId from_peer;
    BulkPacketSender sender_copy;
    bool actual_accept = accept;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = incoming_.find(transfer_id);
        if (it == incoming_.end()) return;
        if (it->second.item.status != TransferStatus::PendingApproval) return;

        from_peer = it->second.item.peer_id;
        sender_copy = sender_;

        if (accept) {
            fs::path dst = utf8_path(it->second.item.local_path);
            std::error_code ec;
            if (fs::exists(dst, ec)) {
                const fs::path dir = dst.parent_path();
                auto [new_name, new_dst] = resolve_unique_dest_path(dir, it->second.item.filename, incoming_);
                it->second.item.filename = std::move(new_name);
                it->second.item.local_path = path_to_utf8(new_dst);
                dst = std::move(new_dst);
            }

            if (dst.has_parent_path()) {
                fs::create_directories(dst.parent_path(), ec);
            }

            auto ofs = std::make_unique<std::ofstream>(dst, std::ios::binary | std::ios::trunc);
            auto hasher = std::make_unique<StreamingSha256>();
            if (!*ofs || !hasher->init()) {
                log_error("FileTransferManager: failed to create output file or SHA-256 context for " +
                          it->second.item.local_path);
                it->second.item.status = TransferStatus::Failed;
                actual_accept = false;
            } else {
                it->second.ofs = std::move(ofs);
                it->second.hasher = std::move(hasher);
                it->second.write_cursor = 0;
                it->second.out_of_order = false;
                it->second.item.status = TransferStatus::InProgress;
            }
        } else {
            it->second.item.status = TransferStatus::Rejected;
        }
    }

    FileDecisionMsg dec;
    dec.transfer_id = transfer_id;
    dec.accepted = actual_accept;
    if (sender_copy) {
        sender_copy(from_peer, serialize(dec));
    }
}

void FileTransferManager::cancel_transfer(uint64_t transfer_id) {
    PeerId peer_to_notify;
    bool send_decision_reject = false;
    BulkPacketSender sender_copy;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        sender_copy = sender_;

        if (auto it = outgoing_.find(transfer_id); it != outgoing_.end()) {
            auto& st = it->second;
            if (st.item.status == TransferStatus::PendingApproval ||
                st.item.status == TransferStatus::InProgress) {
                st.item.status = TransferStatus::Cancelled;
            }
        }

        if (auto it = incoming_.find(transfer_id); it != incoming_.end()) {
            auto& st = it->second;
            if (st.item.status == TransferStatus::PendingApproval) {
                st.item.status = TransferStatus::Cancelled;
                peer_to_notify = st.item.peer_id;
                send_decision_reject = true;
            } else if (st.item.status == TransferStatus::InProgress) {
                st.item.status = TransferStatus::Cancelled;
                fail_incoming_locked(st);
            }
        }
    }

    if (send_decision_reject && sender_copy) {
        FileDecisionMsg dec{transfer_id, false};
        sender_copy(peer_to_notify, serialize(dec));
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

        const fs::path dir = utf8_path(s.download_dir.empty() ? "DeskLink_Received" : s.download_dir);
        std::error_code ec;
        fs::create_directories(dir, ec);

        const std::string sanitized = sanitize_windows_filename(offer.filename);
        const uint64_t threshold_bytes = static_cast<uint64_t>(s.confirm_threshold_mb) * 1024ULL * 1024ULL;
        const bool need_confirm = s.confirm_large_transfers && (offer.total_bytes > threshold_bytes);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (incoming_.find(offer.transfer_id) != incoming_.end()) {
                return;
            }
            auto [unique_name, dst] = resolve_unique_dest_path(dir, sanitized, incoming_);

            IncomingState st;
            st.item.transfer_id = offer.transfer_id;
            st.item.peer_id = from_peer;
            st.item.filename = std::move(unique_name);
            st.item.local_path = path_to_utf8(dst);
            st.item.total_bytes = offer.total_bytes;
            st.item.outgoing = false;
            st.item.is_drag_drop = offer.is_drag_drop;
            st.item.status = TransferStatus::PendingApproval;
            st.expected_sha256 = offer.sha256;
            incoming_.emplace(offer.transfer_id, std::move(st));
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
                if (it->second.item.status != TransferStatus::Cancelled) {
                    it->second.item.status = TransferStatus::Rejected;
                }
            }
        }
    } else if (type == MsgType::FileChunk) {
        FileChunkMsg chunk;
        if (!deserialize(frame.data(), frame.size(), chunk)) return;

        std::lock_guard<std::mutex> lock(mutex_);
        auto it = incoming_.find(chunk.transfer_id);
        if (it == incoming_.end()) return;

        IncomingState& st = it->second;
        if (st.item.status != TransferStatus::InProgress || !st.ofs || !st.ofs->is_open()) return;

        if (chunk.offset > st.item.total_bytes ||
            chunk.data.size() > st.item.total_bytes - chunk.offset) {
            log_warn("FileTransferManager: invalid chunk bounds for transfer " +
                     std::to_string(chunk.transfer_id));
            fail_incoming_locked(st);
            return;
        }

        if (chunk.data.empty()) return;

        if (st.item.transferred_bytes > st.item.total_bytes - chunk.data.size()) {
            log_warn("FileTransferManager: chunk byte count overflow for transfer " +
                     std::to_string(chunk.transfer_id));
            fail_incoming_locked(st);
            return;
        }

        if (chunk.offset != st.write_cursor) {
            st.ofs->seekp(static_cast<std::streamoff>(chunk.offset));
            if (!st.ofs->good()) {
                fail_incoming_locked(st);
                return;
            }
            st.out_of_order = true;
        }

        st.ofs->write(reinterpret_cast<const char*>(chunk.data.data()),
                      static_cast<std::streamsize>(chunk.data.size()));
        if (!st.ofs->good()) {
            log_error("FileTransferManager: write failed for " + st.item.local_path);
            fail_incoming_locked(st);
            return;
        }

        if (!st.out_of_order && st.hasher) {
            if (!st.hasher->update(chunk.data.data(), chunk.data.size())) {
                fail_incoming_locked(st);
                return;
            }
        }

        st.write_cursor = chunk.offset + chunk.data.size();
        st.item.transferred_bytes += chunk.data.size();
    } else if (type == MsgType::FileComplete) {
        FileCompleteMsg done;
        if (!deserialize(frame.data(), frame.size(), done)) return;

        std::string local_path;
        bool is_dnd = false;
        FilesReceivedCallback cb;
        bool verified = false;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = incoming_.find(done.transfer_id);
            if (it == incoming_.end()) return;

            IncomingState& st = it->second;
            if (st.item.status == TransferStatus::Cancelled ||
                st.item.status == TransferStatus::Rejected ||
                st.item.status == TransferStatus::Failed) {
                if (st.ofs && st.ofs->is_open()) {
                    st.ofs->close();
                }
                st.ofs.reset();
                st.hasher.reset();
                return;
            }

            bool io_ok = false;
            if (st.ofs && st.ofs->is_open()) {
                st.ofs->flush();
                io_ok = st.ofs->good();
                st.ofs->close();
                io_ok = io_ok && !st.ofs->fail();
            }
            st.ofs.reset();

            const fs::path dst = utf8_path(st.item.local_path);
            std::array<uint8_t, 32> actual_sha256{};
            bool hash_ok = false;
            if (done.ok && io_ok && st.item.transferred_bytes == st.item.total_bytes) {
                std::error_code ec;
                const uint64_t disk_size = fs::file_size(dst, ec);
                if (!ec && disk_size == st.item.total_bytes) {
                    if (!st.out_of_order && st.hasher) {
                        hash_ok = st.hasher->finish(actual_sha256);
                    } else {
                        uint64_t tmp_sz = 0;
                        hash_ok = compute_file_sha256(dst, actual_sha256, tmp_sz) &&
                                  tmp_sz == st.item.total_bytes;
                    }
                }
            }
            st.hasher.reset();

            if (hash_ok && CryptoEngine::constant_time_equal(
                    actual_sha256.data(), st.expected_sha256.data(), actual_sha256.size())) {
                st.item.status = TransferStatus::Completed;
                local_path = st.item.local_path;
                is_dnd = st.item.is_drag_drop;
                cb = on_received_;
                verified = true;
            } else {
                log_warn("FileTransferManager: integrity/SHA-256 verification failed for " +
                         st.item.local_path);
                fail_incoming_locked(st);
            }
        }

        if (verified && cb && !local_path.empty()) {
            cb(from_peer, {local_path}, is_dnd);
        }
    }
}

std::vector<FileTransferItem> FileTransferManager::transfers() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<FileTransferItem> list;
    list.reserve(outgoing_.size() + incoming_.size());
    for (const auto& [id, st] : outgoing_) {
        (void)id;
        list.push_back(st.item);
    }
    for (const auto& [id, st] : incoming_) {
        (void)id;
        list.push_back(st.item);
    }
    return list;
}

} // namespace desklink
