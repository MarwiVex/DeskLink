#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace desklink {

constexpr size_t kAes256KeySize = 32;
constexpr size_t kGcmNonceSize = 12;
constexpr size_t kGcmTagSize = 16;
constexpr size_t kSha256Size = 32;

struct SessionKeys {
    std::array<uint8_t, kAes256KeySize> tx_key{};
    std::array<uint8_t, kAes256KeySize> rx_key{};
    std::array<uint8_t, 4> tx_salt{};
    std::array<uint8_t, 4> rx_salt{};
};

/**
 * Sliding-window anti-replay tracker for 64-bit packet sequence numbers.
 */
class ReplayWindow {
public:
    bool would_accept(uint64_t seq, bool allow_out_of_order) const;
    void commit(uint64_t seq, bool allow_out_of_order);
    bool check_and_update(uint64_t seq, bool allow_out_of_order);
    void reset();

private:
    bool initialized_ = false;
    uint64_t max_seq_ = 0;
    uint64_t bitmap_ = 0;
};

/**
 * Windows CNG cryptographic engine:
 * - ECDH P-256 ephemeral key agreement
 * - ECDSA P-256 persistent identity signing & verification
 * - RFC 5869 HKDF-SHA256 key derivation
 * - HMAC-SHA256 PIN/PSK mutual authentication
 * - AES-256-GCM AEAD encryption/decryption
 * - SHA-256 hashing & CSPRNG
 */
class CryptoEngine {
public:
    CryptoEngine();
    ~CryptoEngine();

    CryptoEngine(const CryptoEngine&) = delete;
    CryptoEngine& operator=(const CryptoEngine&) = delete;

    static bool random_bytes(uint8_t* out, size_t len);
    static std::array<uint8_t, kSha256Size> sha256(const uint8_t* data, size_t len);
    static std::string sha256_hex(const uint8_t* data, size_t len);
    static std::string format_fingerprint(const std::vector<uint8_t>& pub_blob);

    static std::array<uint8_t, kSha256Size> hmac_sha256(
        const uint8_t* key, size_t key_len,
        const uint8_t* data, size_t data_len);

    static std::vector<uint8_t> hkdf_sha256(
        const uint8_t* ikm, size_t ikm_len,
        const uint8_t* salt, size_t salt_len,
        const uint8_t* info, size_t info_len,
        size_t out_len);

    // Ephemeral ECDH P-256
    bool generate_ecdh_keypair(std::vector<uint8_t>& out_public_blob);
    bool derive_shared_secret(const std::vector<uint8_t>& peer_public_blob,
                              std::vector<uint8_t>& out_shared_secret) const;

    // Persistent ECDSA P-256 (for TOFU identity keys)
    static bool generate_ecdsa_keypair(std::vector<uint8_t>& out_private_blob,
                                       std::vector<uint8_t>& out_public_blob);
    static bool ecdsa_sign(const std::vector<uint8_t>& private_blob,
                           const uint8_t* data, size_t len,
                           std::vector<uint8_t>& out_signature);
    static bool ecdsa_verify(const std::vector<uint8_t>& public_blob,
                             const uint8_t* data, size_t len,
                             const std::vector<uint8_t>& signature);

    // Derive directional session keys from ECDH secret + PIN/TOFU salt + peer IDs
    static SessionKeys derive_session_keys(
        const std::vector<uint8_t>& shared_secret,
        const std::string& salt_context,
        const std::string& local_id,
        const std::string& remote_id);

    // Auth tag for PIN verification over handshake transcript
    static std::array<uint8_t, kSha256Size> compute_pin_proof(
        const std::string& pin,
        const std::vector<uint8_t>& client_pub,
        const std::vector<uint8_t>& server_pub,
        const std::string& signer_id);

    static bool constant_time_equal(const uint8_t* a, const uint8_t* b, size_t len);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

/**
 * Per-peer AEAD cipher context (AES-256-GCM) with thread-safe encrypt/decrypt.
 */
class PeerCipher {
public:
    PeerCipher() = default;
    ~PeerCipher();

    PeerCipher(const PeerCipher&) = delete;
    PeerCipher& operator=(const PeerCipher&) = delete;

    bool init(const SessionKeys& keys);
    bool is_ready() const;

    bool encrypt(uint64_t seq,
                 const uint8_t* aad, size_t aad_len,
                 const uint8_t* plaintext, size_t plain_len,
                 std::vector<uint8_t>& out_packet);

    bool decrypt(const uint8_t* packet, size_t packet_len,
                 const uint8_t* aad, size_t aad_len,
                 bool allow_out_of_order,
                 uint64_t& out_seq,
                 std::vector<uint8_t>& out_plaintext);

private:
    void cleanup();

    mutable std::mutex tx_mutex_;
    mutable std::mutex rx_mutex_;
    void* alg_handle_ = nullptr;
    void* tx_key_handle_ = nullptr;
    void* rx_key_handle_ = nullptr;
    std::array<uint8_t, 4> tx_salt_{};
    std::array<uint8_t, 4> rx_salt_{};
    ReplayWindow udp_replay_;
    ReplayWindow tcp_replay_;
    std::atomic<bool> ready_{false};
};

} // namespace desklink
