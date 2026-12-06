#include "crypto/crypto_engine.h"

#include <cstring>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;

    // 1. Ephemeral ECDH P-256 key exchange
    CryptoEngine alice, bob;
    std::vector<uint8_t> pub_a, pub_b;
    CHECK(alice.generate_ecdh_keypair(pub_a));
    CHECK(bob.generate_ecdh_keypair(pub_b));

    std::vector<uint8_t> sec_a, sec_b;
    CHECK(alice.derive_shared_secret(pub_b, sec_a));
    CHECK(bob.derive_shared_secret(pub_a, sec_b));
    CHECK(sec_a == sec_b);

    // 2. PIN proof verification
    const std::string pin = "482910";
    const auto proof_a = CryptoEngine::compute_pin_proof(pin, pub_a, pub_b, "peer_a");
    const auto proof_a_expected = CryptoEngine::compute_pin_proof(pin, pub_a, pub_b, "peer_a");
    const auto proof_bad_pin = CryptoEngine::compute_pin_proof("000000", pub_a, pub_b, "peer_a");
    CHECK(CryptoEngine::constant_time_equal(proof_a.data(), proof_a_expected.data(), 32));
    CHECK(!CryptoEngine::constant_time_equal(proof_a.data(), proof_bad_pin.data(), 32));

    // 3. Session key derivation symmetry (A.tx == B.rx, A.rx == B.tx)
    const SessionKeys ka = CryptoEngine::derive_session_keys(sec_a, pin, "peer_a", "peer_b");
    const SessionKeys kb = CryptoEngine::derive_session_keys(sec_b, pin, "peer_b", "peer_a");
    CHECK(ka.tx_key == kb.rx_key);
    CHECK(ka.rx_key == kb.tx_key);
    CHECK(ka.tx_salt == kb.rx_salt);
    CHECK(ka.rx_salt == kb.tx_salt);

    // 4. AES-256-GCM encryption/decryption & tamper/replay rejection
    PeerCipher ca, cb;
    CHECK(ca.init(ka));
    CHECK(cb.init(kb));

    const uint8_t aad[4] = {0x44, 0x4C, 0x4B, 0x31};
    const std::string msg = "Low-latency encrypted KVM payload";
    std::vector<uint8_t> pkt1, pkt2, plain;
    CHECK(ca.encrypt(10, aad, sizeof(aad), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pkt1));
    CHECK(ca.encrypt(12, aad, sizeof(aad), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pkt2));

    uint64_t out_seq = 0;
    // Out-of-order UDP mode accepts 12 then 10, rejects replay of 12
    CHECK(cb.decrypt(pkt2.data(), pkt2.size(), aad, sizeof(aad), true, out_seq, plain));
    CHECK(out_seq == 12);
    CHECK(std::string(plain.begin(), plain.end()) == msg);

    CHECK(cb.decrypt(pkt1.data(), pkt1.size(), aad, sizeof(aad), true, out_seq, plain));
    CHECK(out_seq == 10);

    CHECK(!cb.decrypt(pkt2.data(), pkt2.size(), aad, sizeof(aad), true, out_seq, plain)); // Replay rejected

    // Tamper check
    std::vector<uint8_t> pkt3;
    CHECK(ca.encrypt(13, aad, sizeof(aad), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pkt3));
    pkt3.back() ^= 0x01;
    CHECK(!cb.decrypt(pkt3.data(), pkt3.size(), aad, sizeof(aad), true, out_seq, plain));

    std::cout << "test_crypto PASSED\n";
    return 0;
}
