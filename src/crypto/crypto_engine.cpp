#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <bcrypt.h>

#include "crypto/crypto_engine.h"
#include "common/logger.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace desklink {

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

bool ReplayWindow::would_accept(uint64_t seq, bool allow_out_of_order) const {
    if (!initialized_) {
        return true;
    }

    if (!allow_out_of_order) {
        return seq > max_seq_;
    }

    if (seq > max_seq_) {
        return true;
    }

    const uint64_t diff = max_seq_ - seq;
    if (diff >= 64) {
        return false;
    }
    const uint64_t bit = 1ULL << diff;
    return (bitmap_ & bit) == 0;
}

void ReplayWindow::commit(uint64_t seq, bool allow_out_of_order) {
    if (!initialized_) {
        initialized_ = true;
        max_seq_ = seq;
        bitmap_ = 1ULL;
        return;
    }

    if (!allow_out_of_order) {
        if (seq > max_seq_) {
            max_seq_ = seq;
        }
        return;
    }

    if (seq > max_seq_) {
        const uint64_t shift = seq - max_seq_;
        if (shift >= 64) {
            bitmap_ = 1ULL;
        } else {
            bitmap_ = (bitmap_ << shift) | 1ULL;
        }
        max_seq_ = seq;
        return;
    }

    const uint64_t diff = max_seq_ - seq;
    if (diff < 64) {
        bitmap_ |= (1ULL << diff);
    }
}

bool ReplayWindow::check_and_update(uint64_t seq, bool allow_out_of_order) {
    if (!would_accept(seq, allow_out_of_order)) {
        return false;
    }
    commit(seq, allow_out_of_order);
    return true;
}

void ReplayWindow::reset() {
    initialized_ = false;
    max_seq_ = 0;
    bitmap_ = 0;
}

struct CryptoEngine::Impl {
    BCRYPT_ALG_HANDLE ecdh_alg = nullptr;
    BCRYPT_KEY_HANDLE key_handle = nullptr;
};

CryptoEngine::CryptoEngine() : impl_(new Impl()) {
    BCryptOpenAlgorithmProvider(&impl_->ecdh_alg, BCRYPT_ECDH_P256_ALGORITHM, nullptr, 0);
}

CryptoEngine::~CryptoEngine() {
    if (impl_) {
        if (impl_->key_handle) BCryptDestroyKey(impl_->key_handle);
        if (impl_->ecdh_alg) BCryptCloseAlgorithmProvider(impl_->ecdh_alg, 0);
        delete impl_;
    }
}

bool CryptoEngine::random_bytes(uint8_t* out, size_t len) {
    if (len == 0) return true;
    return NT_SUCCESS(BCryptGenRandom(nullptr, out, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

std::array<uint8_t, kSha256Size> CryptoEngine::sha256(const uint8_t* data, size_t len) {
    std::array<uint8_t, kSha256Size> digest{};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
        return digest;
    }
    if (NT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0))) {
        if (len > 0 && data) {
            BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0);
        }
        BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return digest;
}

std::string CryptoEngine::sha256_hex(const uint8_t* data, size_t len) {
    const auto d = sha256(data, len);
    std::string hex;
    hex.reserve(kSha256Size * 2);
    char buf[3]{};
    for (uint8_t b : d) {
        std::snprintf(buf, sizeof(buf), "%02x", b);
        hex.append(buf, 2);
    }
    return hex;
}

std::string CryptoEngine::format_fingerprint(const std::vector<uint8_t>& pub_blob) {
    if (pub_blob.empty()) return "";
    const auto d = sha256(pub_blob.data(), pub_blob.size());
    std::string fp;
    char buf[4]{};
    for (size_t i = 0; i < 12 && i < d.size(); ++i) {
        if (i > 0) fp.push_back(':');
        std::snprintf(buf, sizeof(buf), "%02X", d[i]);
        fp.append(buf, 2);
    }
    return fp;
}

std::array<uint8_t, kSha256Size> CryptoEngine::hmac_sha256(
    const uint8_t* key, size_t key_len,
    const uint8_t* data, size_t data_len) {
    std::array<uint8_t, kSha256Size> mac{};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG))) {
        return mac;
    }
    if (NT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0,
                                    const_cast<PUCHAR>(key), static_cast<ULONG>(key_len), 0))) {
        if (data_len > 0 && data) {
            BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(data_len), 0);
        }
        BCryptFinishHash(hash, mac.data(), static_cast<ULONG>(mac.size()), 0);
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return mac;
}

std::vector<uint8_t> CryptoEngine::hkdf_sha256(
    const uint8_t* ikm, size_t ikm_len,
    const uint8_t* salt, size_t salt_len,
    const uint8_t* info, size_t info_len,
    size_t out_len) {
    std::array<uint8_t, kSha256Size> zero_salt{};
    const uint8_t* actual_salt = (salt && salt_len > 0) ? salt : zero_salt.data();
    const size_t actual_salt_len = (salt && salt_len > 0) ? salt_len : zero_salt.size();

    const auto prk = hmac_sha256(actual_salt, actual_salt_len, ikm, ikm_len);

    std::vector<uint8_t> okm;
    okm.reserve(out_len);
    std::vector<uint8_t> t_prev;
    uint8_t counter = 1;
    while (okm.size() < out_len) {
        std::vector<uint8_t> msg;
        msg.reserve(t_prev.size() + info_len + 1);
        msg.insert(msg.end(), t_prev.begin(), t_prev.end());
        if (info && info_len > 0) {
            msg.insert(msg.end(), info, info + info_len);
        }
        msg.push_back(counter++);

        const auto t_cur = hmac_sha256(prk.data(), prk.size(), msg.data(), msg.size());
        t_prev.assign(t_cur.begin(), t_cur.end());
        const size_t copy_len = std::min(out_len - okm.size(), t_cur.size());
        okm.insert(okm.end(), t_cur.begin(), t_cur.begin() + static_cast<std::ptrdiff_t>(copy_len));
    }
    return okm;
}

bool CryptoEngine::generate_ecdh_keypair(std::vector<uint8_t>& out_public_blob) {
    if (!impl_->ecdh_alg) return false;
    if (impl_->key_handle) {
        BCryptDestroyKey(impl_->key_handle);
        impl_->key_handle = nullptr;
    }
    if (!NT_SUCCESS(BCryptGenerateKeyPair(impl_->ecdh_alg, &impl_->key_handle, 256, 0))) {
        return false;
    }
    if (!NT_SUCCESS(BCryptFinalizeKeyPair(impl_->key_handle, 0))) {
        return false;
    }

    ULONG blob_sz = 0;
    if (!NT_SUCCESS(BCryptExportKey(impl_->key_handle, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &blob_sz, 0))) {
        return false;
    }
    out_public_blob.resize(blob_sz);
    return NT_SUCCESS(BCryptExportKey(impl_->key_handle, nullptr, BCRYPT_ECCPUBLIC_BLOB,
                                      out_public_blob.data(), blob_sz, &blob_sz, 0));
}

bool CryptoEngine::derive_shared_secret(const std::vector<uint8_t>& peer_public_blob,
                                        std::vector<uint8_t>& out_shared_secret) const {
    if (!impl_->ecdh_alg || !impl_->key_handle || peer_public_blob.empty()) return false;

    BCRYPT_KEY_HANDLE peer_key = nullptr;
    if (!NT_SUCCESS(BCryptImportKeyPair(impl_->ecdh_alg, nullptr, BCRYPT_ECCPUBLIC_BLOB,
                                        &peer_key, const_cast<PUCHAR>(peer_public_blob.data()),
                                        static_cast<ULONG>(peer_public_blob.size()), 0))) {
        return false;
    }

    BCRYPT_SECRET_HANDLE secret = nullptr;
    NTSTATUS st = BCryptSecretAgreement(impl_->key_handle, peer_key, &secret, 0);
    BCryptDestroyKey(peer_key);
    if (!NT_SUCCESS(st) || !secret) {
        return false;
    }

    BCryptBuffer kdf_params[1]{};
    kdf_params[0].BufferType = KDF_HASH_ALGORITHM;
    kdf_params[0].cbBuffer = static_cast<ULONG>((wcslen(BCRYPT_SHA256_ALGORITHM) + 1) * sizeof(wchar_t));
    kdf_params[0].pvBuffer = const_cast<wchar_t*>(BCRYPT_SHA256_ALGORITHM);

    BCryptBufferDesc param_desc{};
    param_desc.ulVersion = BCRYPTBUFFER_VERSION;
    param_desc.cBuffers = 1;
    param_desc.pBuffers = kdf_params;

    ULONG derived_len = 0;
    st = BCryptDeriveKey(secret, BCRYPT_KDF_HASH, &param_desc, nullptr, 0, &derived_len, 0);
    if (NT_SUCCESS(st) && derived_len > 0) {
        out_shared_secret.resize(derived_len);
        st = BCryptDeriveKey(secret, BCRYPT_KDF_HASH, &param_desc,
                             out_shared_secret.data(), derived_len, &derived_len, 0);
    }
    BCryptDestroySecret(secret);
    return NT_SUCCESS(st);
}

bool CryptoEngine::generate_ecdsa_keypair(std::vector<uint8_t>& out_private_blob,
                                          std::vector<uint8_t>& out_public_blob) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return false;
    }
    bool ok = false;
    if (NT_SUCCESS(BCryptGenerateKeyPair(alg, &key, 256, 0)) &&
        NT_SUCCESS(BCryptFinalizeKeyPair(key, 0))) {
        ULONG priv_sz = 0, pub_sz = 0;
        if (NT_SUCCESS(BCryptExportKey(key, nullptr, BCRYPT_ECCPRIVATE_BLOB, nullptr, 0, &priv_sz, 0)) &&
            NT_SUCCESS(BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &pub_sz, 0))) {
            out_private_blob.resize(priv_sz);
            out_public_blob.resize(pub_sz);
            if (NT_SUCCESS(BCryptExportKey(key, nullptr, BCRYPT_ECCPRIVATE_BLOB, out_private_blob.data(), priv_sz, &priv_sz, 0)) &&
                NT_SUCCESS(BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, out_public_blob.data(), pub_sz, &pub_sz, 0))) {
                ok = true;
            }
        }
    }
    if (key) BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool CryptoEngine::ecdsa_sign(const std::vector<uint8_t>& private_blob,
                              const uint8_t* data, size_t len,
                              std::vector<uint8_t>& out_signature) {
    if (private_blob.empty()) return false;
    const auto digest = sha256(data, len);

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return false;
    }
    bool ok = false;
    if (NT_SUCCESS(BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPRIVATE_BLOB, &key,
                                       const_cast<PUCHAR>(private_blob.data()),
                                       static_cast<ULONG>(private_blob.size()), 0))) {
        ULONG sig_sz = 0;
        if (NT_SUCCESS(BCryptSignHash(key, nullptr, const_cast<PUCHAR>(digest.data()),
                                      static_cast<ULONG>(digest.size()), nullptr, 0, &sig_sz, 0))) {
            out_signature.resize(sig_sz);
            if (NT_SUCCESS(BCryptSignHash(key, nullptr, const_cast<PUCHAR>(digest.data()),
                                          static_cast<ULONG>(digest.size()), out_signature.data(), sig_sz, &sig_sz, 0))) {
                out_signature.resize(sig_sz);
                ok = true;
            }
        }
    }
    if (key) BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool CryptoEngine::ecdsa_verify(const std::vector<uint8_t>& public_blob,
                                const uint8_t* data, size_t len,
                                const std::vector<uint8_t>& signature) {
    if (public_blob.empty() || signature.empty()) return false;
    const auto digest = sha256(data, len);

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return false;
    }
    bool ok = false;
    if (NT_SUCCESS(BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key,
                                       const_cast<PUCHAR>(public_blob.data()),
                                       static_cast<ULONG>(public_blob.size()), 0))) {
        const NTSTATUS st = BCryptVerifySignature(
            key, nullptr,
            const_cast<PUCHAR>(digest.data()), static_cast<ULONG>(digest.size()),
            const_cast<PUCHAR>(signature.data()), static_cast<ULONG>(signature.size()), 0);
        ok = NT_SUCCESS(st);
    }
    if (key) BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

SessionKeys CryptoEngine::derive_session_keys(
    const std::vector<uint8_t>& shared_secret,
    const std::string& salt_context,
    const std::string& local_id,
    const std::string& remote_id) {
    SessionKeys sk{};

    const bool local_first = local_id < remote_id;
    const std::string& id_a = local_first ? local_id : remote_id;
    const std::string& id_b = local_first ? remote_id : local_id;

    std::string salt_str = "DeskLink-v2:" + salt_context;
    std::string info_a2b = "A->B:" + id_a + "->" + id_b;
    std::string info_b2a = "B->A:" + id_b + "->" + id_a;

    const auto mat_a2b = hkdf_sha256(
        shared_secret.data(), shared_secret.size(),
        reinterpret_cast<const uint8_t*>(salt_str.data()), salt_str.size(),
        reinterpret_cast<const uint8_t*>(info_a2b.data()), info_a2b.size(),
        kAes256KeySize + 4);

    const auto mat_b2a = hkdf_sha256(
        shared_secret.data(), shared_secret.size(),
        reinterpret_cast<const uint8_t*>(salt_str.data()), salt_str.size(),
        reinterpret_cast<const uint8_t*>(info_b2a.data()), info_b2a.size(),
        kAes256KeySize + 4);

    if (local_first) {
        std::memcpy(sk.tx_key.data(), mat_a2b.data(), kAes256KeySize);
        std::memcpy(sk.tx_salt.data(), mat_a2b.data() + kAes256KeySize, 4);
        std::memcpy(sk.rx_key.data(), mat_b2a.data(), kAes256KeySize);
        std::memcpy(sk.rx_salt.data(), mat_b2a.data() + kAes256KeySize, 4);
    } else {
        std::memcpy(sk.tx_key.data(), mat_b2a.data(), kAes256KeySize);
        std::memcpy(sk.tx_salt.data(), mat_b2a.data() + kAes256KeySize, 4);
        std::memcpy(sk.rx_key.data(), mat_a2b.data(), kAes256KeySize);
        std::memcpy(sk.rx_salt.data(), mat_a2b.data() + kAes256KeySize, 4);
    }
    return sk;
}

std::array<uint8_t, kSha256Size> CryptoEngine::compute_pin_proof(
    const std::string& pin,
    const std::vector<uint8_t>& client_pub,
    const std::vector<uint8_t>& server_pub,
    const std::string& signer_id) {
    std::vector<uint8_t> msg;
    msg.reserve(client_pub.size() + server_pub.size() + signer_id.size() + 16);
    const char prefix[] = "DLK_PIN_PROOF_V2";
    msg.insert(msg.end(), prefix, prefix + sizeof(prefix) - 1);
    msg.insert(msg.end(), client_pub.begin(), client_pub.end());
    msg.insert(msg.end(), server_pub.begin(), server_pub.end());
    msg.insert(msg.end(), signer_id.begin(), signer_id.end());
    return hmac_sha256(reinterpret_cast<const uint8_t*>(pin.data()), pin.size(), msg.data(), msg.size());
}

bool CryptoEngine::constant_time_equal(const uint8_t* a, const uint8_t* b, size_t len) {
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

PeerCipher::~PeerCipher() {
    cleanup();
}

void PeerCipher::cleanup() {
    if (tx_key_handle_) {
        BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(tx_key_handle_));
        tx_key_handle_ = nullptr;
    }
    if (rx_key_handle_) {
        BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(rx_key_handle_));
        rx_key_handle_ = nullptr;
    }
    if (alg_handle_) {
        BCryptCloseAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(alg_handle_), 0);
        alg_handle_ = nullptr;
    }
    ready_.store(false, std::memory_order_release);
}

bool PeerCipher::init(const SessionKeys& keys) {
    std::lock_guard<std::mutex> lock_tx(tx_mutex_);
    std::lock_guard<std::mutex> lock_rx(rx_mutex_);
    cleanup();

    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0))) {
        return false;
    }
    if (!NT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE,
                                      reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                                      static_cast<ULONG>((wcslen(BCRYPT_CHAIN_MODE_GCM) + 1) * sizeof(wchar_t)), 0))) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }

    BCRYPT_KEY_HANDLE tx_kh = nullptr;
    BCRYPT_KEY_HANDLE rx_kh = nullptr;
    if (!NT_SUCCESS(BCryptGenerateSymmetricKey(alg, &tx_kh, nullptr, 0,
                                               const_cast<PUCHAR>(keys.tx_key.data()),
                                               static_cast<ULONG>(keys.tx_key.size()), 0)) ||
        !NT_SUCCESS(BCryptGenerateSymmetricKey(alg, &rx_kh, nullptr, 0,
                                               const_cast<PUCHAR>(keys.rx_key.data()),
                                               static_cast<ULONG>(keys.rx_key.size()), 0))) {
        if (tx_kh) BCryptDestroyKey(tx_kh);
        if (rx_kh) BCryptDestroyKey(rx_kh);
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }

    alg_handle_ = alg;
    tx_key_handle_ = tx_kh;
    rx_key_handle_ = rx_kh;
    tx_salt_ = keys.tx_salt;
    rx_salt_ = keys.rx_salt;
    udp_replay_.reset();
    tcp_replay_.reset();
    ready_.store(true, std::memory_order_release);
    return true;
}

bool PeerCipher::is_ready() const {
    return ready_.load(std::memory_order_acquire);
}

bool PeerCipher::encrypt(uint64_t seq,
                         const uint8_t* aad, size_t aad_len,
                         const uint8_t* plaintext, size_t plain_len,
                         std::vector<uint8_t>& out_packet) {
    std::lock_guard<std::mutex> lock(tx_mutex_);
    if (!ready_.load(std::memory_order_acquire) || !tx_key_handle_) return false;

    std::array<uint8_t, kGcmNonceSize> nonce{};
    std::memcpy(nonce.data(), tx_salt_.data(), 4);
    std::memcpy(nonce.data() + 4, &seq, sizeof(seq));

    out_packet.resize(sizeof(seq) + kGcmTagSize + plain_len);
    std::memcpy(out_packet.data(), &seq, sizeof(seq));

    uint8_t* tag_ptr = out_packet.data() + sizeof(seq);
    uint8_t* cipher_ptr = tag_ptr + kGcmTagSize;

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth_info{};
    BCRYPT_INIT_AUTH_MODE_INFO(auth_info);
    auth_info.pbNonce = nonce.data();
    auth_info.cbNonce = static_cast<ULONG>(nonce.size());
    auth_info.pbAuthData = const_cast<PUCHAR>(aad);
    auth_info.cbAuthData = static_cast<ULONG>(aad_len);
    auth_info.pbTag = tag_ptr;
    auth_info.cbTag = kGcmTagSize;

    ULONG out_bytes = 0;
    const NTSTATUS st = BCryptEncrypt(
        static_cast<BCRYPT_KEY_HANDLE>(tx_key_handle_),
        const_cast<PUCHAR>(plaintext), static_cast<ULONG>(plain_len),
        &auth_info, nullptr, 0,
        cipher_ptr, static_cast<ULONG>(plain_len), &out_bytes, 0);
    return NT_SUCCESS(st);
}

bool PeerCipher::decrypt(const uint8_t* packet, size_t packet_len,
                         const uint8_t* aad, size_t aad_len,
                         bool allow_out_of_order,
                         uint64_t& out_seq,
                         std::vector<uint8_t>& out_plaintext) {
    std::lock_guard<std::mutex> lock(rx_mutex_);
    if (!ready_.load(std::memory_order_acquire) || !rx_key_handle_) return false;
    if (packet_len < sizeof(uint64_t) + kGcmTagSize) return false;

    uint64_t seq = 0;
    std::memcpy(&seq, packet, sizeof(seq));

    // Enforce plane bit separation: bit 63 set for UDP (out-of-order), clear for TCP (ordered)
    const bool is_udp_plane = (seq & (1ULL << 63)) != 0;
    if (allow_out_of_order != is_udp_plane) {
        return false;
    }

    ReplayWindow& rw = allow_out_of_order ? udp_replay_ : tcp_replay_;
    if (!rw.would_accept(seq, allow_out_of_order)) {
        return false;
    }

    std::array<uint8_t, kGcmNonceSize> nonce{};
    std::memcpy(nonce.data(), rx_salt_.data(), 4);
    std::memcpy(nonce.data() + 4, &seq, sizeof(seq));

    const uint8_t* tag_ptr = packet + sizeof(seq);
    const uint8_t* cipher_ptr = tag_ptr + kGcmTagSize;
    const size_t cipher_len = packet_len - sizeof(seq) - kGcmTagSize;

    out_plaintext.resize(cipher_len);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth_info{};
    BCRYPT_INIT_AUTH_MODE_INFO(auth_info);
    auth_info.pbNonce = nonce.data();
    auth_info.cbNonce = static_cast<ULONG>(nonce.size());
    auth_info.pbAuthData = const_cast<PUCHAR>(aad);
    auth_info.cbAuthData = static_cast<ULONG>(aad_len);
    auth_info.pbTag = const_cast<PUCHAR>(tag_ptr);
    auth_info.cbTag = kGcmTagSize;

    ULONG out_bytes = 0;
    const NTSTATUS st = BCryptDecrypt(
        static_cast<BCRYPT_KEY_HANDLE>(rx_key_handle_),
        const_cast<PUCHAR>(cipher_ptr), static_cast<ULONG>(cipher_len),
        &auth_info, nullptr, 0,
        out_plaintext.data(), static_cast<ULONG>(cipher_len), &out_bytes, 0);
    if (!NT_SUCCESS(st)) {
        out_plaintext.clear();
        return false;
    }

    rw.commit(seq, allow_out_of_order);
    out_seq = seq;
    return true;
}

} // namespace desklink
