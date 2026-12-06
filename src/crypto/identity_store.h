#pragma once

#include "common/types.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace desklink {

enum class TofuCheckResult : uint8_t {
    UnknownPeer = 0,    // First time seeing this peer_id -> require PIN, then trust
    TrustedMatch = 1,   // Known peer_id + exact matching public key -> skip PIN
    KeyMismatch = 2     // Known peer_id + DIFFERENT public key -> MITM warning, reject!
};

/**
 * Persistent TOFU (Trust On First Use) identity & peer keystore:
 * - Local ECDSA P-256 identity keypair protected at rest via Windows DPAPI (CryptProtectData)
 * - Trusted peer public key registry persisted to JSON with revocation support
 */
class IdentityStore {
public:
    IdentityStore() = default;

    bool init(const std::string& storage_dir);

    std::vector<uint8_t> local_public_key() const;
    std::string local_fingerprint() const;
    bool sign_transcript(const uint8_t* data, size_t len, std::vector<uint8_t>& out_sig) const;

    TofuCheckResult check_peer_identity(const PeerId& peer_id,
                                        const std::vector<uint8_t>& peer_pub_blob) const;

    bool trust_peer(const PeerId& peer_id,
                    const std::string& hostname,
                    const std::vector<uint8_t>& peer_pub_blob);

    bool revoke_peer(const PeerId& peer_id);
    std::vector<TrustedPeerRecord> trusted_peers() const;

private:
    bool load_or_create_local_identity();
    bool load_trusted_peers();
    bool save_trusted_peers() const;

    mutable std::mutex mutex_;
    std::string identity_path_;
    std::string trusted_path_;
    std::vector<uint8_t> local_priv_blob_;
    std::vector<uint8_t> local_pub_blob_;
    std::string local_fingerprint_;
    std::map<PeerId, TrustedPeerRecord> trusted_;
};

} // namespace desklink
