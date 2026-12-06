#include "crypto/crypto_engine.h"
#include "crypto/identity_store.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;
    namespace fs = std::filesystem;

    // 1. Ephemeral ECDH P-256 key exchange
    CryptoEngine alice, bob;
    std::vector<uint8_t> pub_a, pub_b;
    CHECK(alice.generate_ecdh_keypair(pub_a));
    CHECK(bob.generate_ecdh_keypair(pub_b));

    std::vector<uint8_t> sec_a, sec_b;
    CHECK(alice.derive_shared_secret(pub_b, sec_a));
    CHECK(bob.derive_shared_secret(pub_a, sec_b));
    CHECK(sec_a == sec_b);

    // 2. Persistent ECDSA P-256 identity sign/verify + fingerprint
    std::vector<uint8_t> id_priv, id_pub;
    CHECK(CryptoEngine::generate_ecdsa_keypair(id_priv, id_pub));
    const std::string fp = CryptoEngine::format_fingerprint(id_pub);
    CHECK(!fp.empty() && fp.find(':') != std::string::npos);

    const std::string transcript = "DeskLink-v2-Transcript";
    std::vector<uint8_t> sig;
    CHECK(CryptoEngine::ecdsa_sign(id_priv, reinterpret_cast<const uint8_t*>(transcript.data()), transcript.size(), sig));
    CHECK(CryptoEngine::ecdsa_verify(id_pub, reinterpret_cast<const uint8_t*>(transcript.data()), transcript.size(), sig));
    sig[0] ^= 0x5A;
    CHECK(!CryptoEngine::ecdsa_verify(id_pub, reinterpret_cast<const uint8_t*>(transcript.data()), transcript.size(), sig));

    // 3. DPAPI IdentityStore + TOFU trust & mismatch detection
    const fs::path tmp_dir = fs::temp_directory_path() / "desklink_v2_test_identity";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    {
        IdentityStore store;
        CHECK(store.init(tmp_dir.string()));
        CHECK(!store.local_public_key().empty());
        CHECK(!store.local_fingerprint().empty());

        CHECK(store.check_peer_identity("peer_remote_1", id_pub) == TofuCheckResult::UnknownPeer);
        CHECK(store.trust_peer("peer_remote_1", "LAPTOP-TEST", id_pub));
        CHECK(store.check_peer_identity("peer_remote_1", id_pub) == TofuCheckResult::TrustedMatch);

        std::vector<uint8_t> rogue_priv, rogue_pub;
        CHECK(CryptoEngine::generate_ecdsa_keypair(rogue_priv, rogue_pub));
        CHECK(store.check_peer_identity("peer_remote_1", rogue_pub) == TofuCheckResult::KeyMismatch);
    }
    // Re-open store to confirm DPAPI & trusted peers JSON persistence
    {
        IdentityStore store2;
        CHECK(store2.init(tmp_dir.string()));
        CHECK(store2.check_peer_identity("peer_remote_1", id_pub) == TofuCheckResult::TrustedMatch);
        CHECK(store2.revoke_peer("peer_remote_1"));
        CHECK(store2.check_peer_identity("peer_remote_1", id_pub) == TofuCheckResult::UnknownPeer);
    }
    fs::remove_all(tmp_dir, ec);

    // 3b. Corrupt desklink_identity.dat is backed up to .corrupt.bak, not silently clobbered
    {
        const fs::path corrupt_dir = fs::temp_directory_path() / "desklink_v2_test_corrupt_id";
        fs::remove_all(corrupt_dir, ec);
        fs::create_directories(corrupt_dir, ec);
        {
            std::ofstream ofs(corrupt_dir / "desklink_identity.dat", std::ios::binary);
            const std::string garbage = "CORRUPT_DPAPI_PAYLOAD";
            ofs.write(garbage.data(), static_cast<std::streamsize>(garbage.size()));
        }
        IdentityStore store_corrupt;
        CHECK(store_corrupt.init(corrupt_dir.string()));
        CHECK(!store_corrupt.local_public_key().empty());
        CHECK(fs::exists(corrupt_dir / "desklink_identity.dat.corrupt.bak"));
        fs::remove_all(corrupt_dir, ec);
    }

    // 4. PIN proof verification
    const std::string pin = "482910";
    const auto proof_a = CryptoEngine::compute_pin_proof(pin, pub_a, pub_b, "peer_a");
    const auto proof_a_expected = CryptoEngine::compute_pin_proof(pin, pub_a, pub_b, "peer_a");
    const auto proof_bad_pin = CryptoEngine::compute_pin_proof("000000", pub_a, pub_b, "peer_a");
    CHECK(CryptoEngine::constant_time_equal(proof_a.data(), proof_a_expected.data(), 32));
    CHECK(!CryptoEngine::constant_time_equal(proof_a.data(), proof_bad_pin.data(), 32));

    // 5. Session key derivation symmetry (A.tx == B.rx, A.rx == B.tx)
    const SessionKeys ka = CryptoEngine::derive_session_keys(sec_a, pin, "peer_a", "peer_b");
    const SessionKeys kb = CryptoEngine::derive_session_keys(sec_b, pin, "peer_b", "peer_a");
    CHECK(ka.tx_key == kb.rx_key);
    CHECK(ka.rx_key == kb.tx_key);
    CHECK(ka.tx_salt == kb.rx_salt);
    CHECK(ka.rx_salt == kb.tx_salt);

    // 6. AES-256-GCM encryption/decryption, replay protection, and plane separation
    PeerCipher ca, cb;
    CHECK(ca.init(ka));
    CHECK(cb.init(kb));

    constexpr uint64_t kUdpPlaneBit = (1ULL << 63);
    const uint8_t aad[4] = {0x44, 0x4C, 0x4B, 0x32};
    const std::string msg = "Low-latency encrypted KVM payload v2";
    std::vector<uint8_t> pkt1, pkt2, plain;
    CHECK(ca.encrypt(kUdpPlaneBit | 10ULL, aad, sizeof(aad), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pkt1));
    CHECK(ca.encrypt(kUdpPlaneBit | 12ULL, aad, sizeof(aad), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pkt2));

    uint64_t out_seq = 0;
    CHECK(cb.decrypt(pkt2.data(), pkt2.size(), aad, sizeof(aad), true, out_seq, plain));
    CHECK(out_seq == (kUdpPlaneBit | 12ULL));
    CHECK(std::string(plain.begin(), plain.end()) == msg);

    CHECK(cb.decrypt(pkt1.data(), pkt1.size(), aad, sizeof(aad), true, out_seq, plain));
    CHECK(out_seq == (kUdpPlaneBit | 10ULL));

    // Replay rejection
    CHECK(!cb.decrypt(pkt2.data(), pkt2.size(), aad, sizeof(aad), true, out_seq, plain));

    // Tampered ciphertext rejection
    std::vector<uint8_t> pkt3;
    CHECK(ca.encrypt(kUdpPlaneBit | 13ULL, aad, sizeof(aad), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pkt3));
    pkt3.back() ^= 0x01;
    CHECK(!cb.decrypt(pkt3.data(), pkt3.size(), aad, sizeof(aad), true, out_seq, plain));

    // Forged UDP packet with seq = UINT64_MAX must fail AEAD AND NOT poison/block seq = 14
    std::vector<uint8_t> forged_pkt = pkt3;
    const uint64_t forged_seq = UINT64_MAX;
    std::memcpy(forged_pkt.data(), &forged_seq, sizeof(forged_seq));
    CHECK(!cb.decrypt(forged_pkt.data(), forged_pkt.size(), aad, sizeof(aad), true, out_seq, plain));

    std::vector<uint8_t> pkt4;
    CHECK(ca.encrypt(kUdpPlaneBit | 14ULL, aad, sizeof(aad), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pkt4));
    CHECK(cb.decrypt(pkt4.data(), pkt4.size(), aad, sizeof(aad), true, out_seq, plain));
    CHECK(out_seq == (kUdpPlaneBit | 14ULL));
    CHECK(std::string(plain.begin(), plain.end()) == msg);

    // Bit-63 plane mismatch rejection
    std::vector<uint8_t> pkt_tcp;
    CHECK(ca.encrypt(14ULL, aad, sizeof(aad), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pkt_tcp));
    CHECK(!cb.decrypt(pkt_tcp.data(), pkt_tcp.size(), aad, sizeof(aad), true, out_seq, plain));
    CHECK(cb.decrypt(pkt_tcp.data(), pkt_tcp.size(), aad, sizeof(aad), false, out_seq, plain));
    CHECK(out_seq == 14ULL);

    std::vector<uint8_t> pkt_udp;
    CHECK(ca.encrypt(kUdpPlaneBit | 15ULL, aad, sizeof(aad), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pkt_udp));
    CHECK(!cb.decrypt(pkt_udp.data(), pkt_udp.size(), aad, sizeof(aad), false, out_seq, plain));
    CHECK(cb.decrypt(pkt_udp.data(), pkt_udp.size(), aad, sizeof(aad), true, out_seq, plain));
    CHECK(out_seq == (kUdpPlaneBit | 15ULL));

    std::cout << "test_crypto PASSED\n";
    return 0;
}
