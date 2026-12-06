# DeskLink Binary Protocol & Security Specification

## 1. Cryptographic Handshake & Key Derivation
1. Both peers generate ephemeral **ECDH P-256** keypairs (`BCRYPT_ECDH_P256_ALGORITHM`) and exchange `HandshakeHelloMsg` over Control TCP.
2. Both peers derive the shared secret `Z` via `BCryptSecretAgreement` + SHA-256 KDF.
3. Both peers verify mutual possession of the configured Pairing PIN using `HMAC-SHA256(PIN, "DLK_PIN_PROOF" || client_pub || server_pub || signer_id)` (`HandshakeVerifyMsg`) with constant-time comparison.
4. Disjoint directional session keys (`tx_key`, `rx_key`, 4-byte `tx_salt`, 4-byte `rx_salt`) are derived via **RFC 5869 HKDF-SHA256** separately for Realtime/Control (`:RT`) and Bulk (`:BULK`) planes.

## 2. Encrypted Frame Layout

### Control TCP & Bulk TCP
`[uint32_t frame_len][uint64_t seq][16-byte GCM tag][AES-256-GCM ciphertext]`
- Nonce: `salt[0..3] || seq[0..7]`
- Control TCP uses `seq` with MSB `0` and AAD `0x02`; Bulk TCP uses a separate key with AAD `0x03`.
- Replay protection enforces strictly monotonic `seq`.

### Realtime UDP
`[uint64_t sender_tag][uint64_t seq][16-byte GCM tag][AES-256-GCM ciphertext]`
- `sender_tag`: first 8 bytes of `SHA-256(sender_peer_id)` used for peer demultiplexing and passed as GCM AAD.
- `seq`: `(1ULL << 63) | udp_seq` so UDP nonces never collide with Control TCP nonces.
- Replay protection uses a 64-packet sliding bitmap window allowing harmless UDP reordering while blocking replays.
