#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <dpapi.h>

#include "crypto/identity_store.h"
#include "crypto/crypto_engine.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace desklink {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {
std::string bytes_to_hex(const std::vector<uint8_t>& b) {
    std::string s;
    s.reserve(b.size() * 2);
    char buf[3]{};
    for (uint8_t x : b) {
        std::snprintf(buf, sizeof(buf), "%02x", x);
        s.append(buf, 2);
    }
    return s;
}

std::vector<uint8_t> hex_to_bytes(const std::string& s) {
    std::vector<uint8_t> out;
    if (s.size() % 2 != 0) return out;
    out.reserve(s.size() / 2);
    for (size_t i = 0; i < s.size(); i += 2) {
        unsigned int v = 0;
        if (sscanf_s(s.c_str() + i, "%2x", &v) != 1) return {};
        out.push_back(static_cast<uint8_t>(v));
    }
    return out;
}

std::string utc_now_iso() {
    const std::time_t t = std::time(nullptr);
    std::tm tm_val{};
    gmtime_s(&tm_val, &t);
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_val);
    return buf;
}

bool atomic_write_file(const std::string& target_path, const void* data, size_t len) {
    const std::string tmp_path = target_path + ".tmp";
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        if (len > 0 && data) {
            ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
        }
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            DeleteFileW(utf8_to_wide(tmp_path).c_str());
            return false;
        }
    }

    const std::wstring wtmp = utf8_to_wide(tmp_path);
    const std::wstring wdst = utf8_to_wide(target_path);
    if (!MoveFileExW(wtmp.c_str(), wdst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(wtmp.c_str());
        return false;
    }
    return true;
}
} // namespace

bool IdentityStore::init(const std::string& storage_dir) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::error_code ec;
    fs::create_directories(storage_dir, ec);
    identity_path_ = (fs::path(storage_dir) / "desklink_identity.dat").string();
    trusted_path_ = (fs::path(storage_dir) / "desklink_trusted_peers.json").string();

    if (!load_or_create_local_identity()) {
        return false;
    }
    load_trusted_peers();
    return true;
}

bool IdentityStore::load_or_create_local_identity() {
    std::error_code ec;
    const bool exists = fs::exists(identity_path_, ec);
    if (ec) {
        log_error("IdentityStore: failed to query identity path '" + identity_path_ + "': " + ec.message());
        return false;
    }

    if (exists) {
        std::ifstream ifs(identity_path_, std::ios::binary);
        if (!ifs) {
            log_error("IdentityStore: existing identity file is unreadable; refusing to overwrite: " + identity_path_);
            return false;
        }
        std::vector<uint8_t> enc((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        ifs.close();

        DWORD unprotect_err = ERROR_SUCCESS;
        if (!enc.empty()) {
            DATA_BLOB in_blob{static_cast<DWORD>(enc.size()), enc.data()};
            DATA_BLOB out_blob{};
            if (CryptUnprotectData(&in_blob, nullptr, nullptr, nullptr, nullptr,
                                   CRYPTPROTECT_UI_FORBIDDEN, &out_blob)) {
                if (out_blob.cbData > 8) {
                    uint32_t priv_sz = 0, pub_sz = 0;
                    std::memcpy(&priv_sz, out_blob.pbData, 4);
                    std::memcpy(&pub_sz, out_blob.pbData + 4, 4);
                    if (8ULL + priv_sz + pub_sz == out_blob.cbData) {
                        local_priv_blob_.assign(out_blob.pbData + 8, out_blob.pbData + 8 + priv_sz);
                        local_pub_blob_.assign(out_blob.pbData + 8 + priv_sz, out_blob.pbData + 8 + priv_sz + pub_sz);
                        local_fingerprint_ = CryptoEngine::format_fingerprint(local_pub_blob_);
                        SecureZeroMemory(out_blob.pbData, out_blob.cbData);
                        LocalFree(out_blob.pbData);
                        return true;
                    }
                }
                SecureZeroMemory(out_blob.pbData, out_blob.cbData);
                LocalFree(out_blob.pbData);
            } else {
                unprotect_err = GetLastError();
            }
        }

        // Preserve corrupt/unreadable-by-DPAPI identity file instead of silently overwriting it
        const std::string bak_path = identity_path_ + ".corrupt.bak";
        if (!MoveFileExW(utf8_to_wide(identity_path_).c_str(),
                         utf8_to_wide(bak_path).c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            log_error("IdentityStore: CryptUnprotectData failed (err=" + std::to_string(unprotect_err) +
                      ") and backup to '" + bak_path + "' failed; refusing to overwrite");
            return false;
        }
        log_error("IdentityStore: CryptUnprotectData failed (err=" + std::to_string(unprotect_err) +
                  ") for existing identity; backed up to '" + bak_path + "' before regenerating");
    }

    if (!CryptoEngine::generate_ecdsa_keypair(local_priv_blob_, local_pub_blob_)) {
        log_error("IdentityStore: failed to generate ECDSA P-256 identity keypair");
        return false;
    }
    local_fingerprint_ = CryptoEngine::format_fingerprint(local_pub_blob_);

    const uint32_t priv_sz = static_cast<uint32_t>(local_priv_blob_.size());
    const uint32_t pub_sz = static_cast<uint32_t>(local_pub_blob_.size());
    std::vector<uint8_t> raw(8 + priv_sz + pub_sz);
    std::memcpy(raw.data(), &priv_sz, 4);
    std::memcpy(raw.data() + 4, &pub_sz, 4);
    std::memcpy(raw.data() + 8, local_priv_blob_.data(), priv_sz);
    std::memcpy(raw.data() + 8 + priv_sz, local_pub_blob_.data(), pub_sz);

    DATA_BLOB in_blob{static_cast<DWORD>(raw.size()), raw.data()};
    DATA_BLOB out_blob{};
    if (CryptProtectData(&in_blob, L"DeskLink Identity Key", nullptr, nullptr, nullptr,
                         CRYPTPROTECT_UI_FORBIDDEN, &out_blob)) {
        if (!atomic_write_file(identity_path_, out_blob.pbData, out_blob.cbData)) {
            log_warn("IdentityStore: failed to persist protected identity file atomically");
        }
        LocalFree(out_blob.pbData);
    } else {
        log_warn("IdentityStore: CryptProtectData failed, identity kept in memory only");
    }
    SecureZeroMemory(raw.data(), raw.size());
    return true;
}

bool IdentityStore::load_trusted_peers() {
    trusted_.clear();
    std::ifstream ifs(trusted_path_);
    if (!ifs) return false;
    try {
        json j;
        ifs >> j;
        if (j.is_array()) {
            for (const auto& item : j) {
                TrustedPeerRecord rec;
                rec.peer_id = item.value("peer_id", "");
                rec.hostname = item.value("hostname", "");
                rec.identity_public_blob = hex_to_bytes(item.value("public_key_hex", ""));
                rec.fingerprint = item.value("fingerprint", "");
                rec.trusted_at = item.value("trusted_at", "");
                if (!rec.peer_id.empty() && !rec.identity_public_blob.empty()) {
                    trusted_[rec.peer_id] = std::move(rec);
                }
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool IdentityStore::save_trusted_peers() const {
    try {
        json arr = json::array();
        for (const auto& [pid, rec] : trusted_) {
            arr.push_back({
                {"peer_id", rec.peer_id},
                {"hostname", rec.hostname},
                {"public_key_hex", bytes_to_hex(rec.identity_public_blob)},
                {"fingerprint", rec.fingerprint},
                {"trusted_at", rec.trusted_at}
            });
        }
        const std::string payload = arr.dump(2);
        return atomic_write_file(trusted_path_, payload.data(), payload.size());
    } catch (...) {
        return false;
    }
}

std::vector<uint8_t> IdentityStore::local_public_key() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return local_pub_blob_;
}

std::string IdentityStore::local_fingerprint() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return local_fingerprint_;
}

bool IdentityStore::sign_transcript(const uint8_t* data, size_t len, std::vector<uint8_t>& out_sig) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return CryptoEngine::ecdsa_sign(local_priv_blob_, data, len, out_sig);
}

TofuCheckResult IdentityStore::check_peer_identity(const PeerId& peer_id,
                                                   const std::vector<uint8_t>& peer_pub_blob) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = trusted_.find(peer_id);
    if (it == trusted_.end()) {
        return TofuCheckResult::UnknownPeer;
    }
    if (it->second.identity_public_blob.size() == peer_pub_blob.size() &&
        CryptoEngine::constant_time_equal(it->second.identity_public_blob.data(),
                                          peer_pub_blob.data(),
                                          peer_pub_blob.size())) {
        return TofuCheckResult::TrustedMatch;
    }
    return TofuCheckResult::KeyMismatch;
}

bool IdentityStore::trust_peer(const PeerId& peer_id,
                               const std::string& hostname,
                               const std::vector<uint8_t>& peer_pub_blob) {
    if (peer_id.empty() || peer_pub_blob.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    TrustedPeerRecord rec;
    rec.peer_id = peer_id;
    rec.hostname = hostname;
    rec.identity_public_blob = peer_pub_blob;
    rec.fingerprint = CryptoEngine::format_fingerprint(peer_pub_blob);
    rec.trusted_at = utc_now_iso();
    trusted_[peer_id] = std::move(rec);
    return save_trusted_peers();
}

bool IdentityStore::revoke_peer(const PeerId& peer_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t erased = trusted_.erase(peer_id);
    if (erased > 0) {
        save_trusted_peers();
        return true;
    }
    return false;
}

std::vector<TrustedPeerRecord> IdentityStore::trusted_peers() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<TrustedPeerRecord> out;
    out.reserve(trusted_.size());
    for (const auto& [pid, rec] : trusted_) {
        out.push_back(rec);
    }
    return out;
}

} // namespace desklink
