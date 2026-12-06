# DeskLink v2 Binary Protocol & Security Specification

Protocol Magic: `0x444C4B32` (`"DLK2"`), Version `2`.

## 1. Cryptographic Handshake, TOFU Identity & Key Derivation
1. Each installation maintains a persistent **ECDSA P-256** identity keypair protected at rest via Windows **DPAPI** (`CryptProtectData`) in `desklink_identity.dat`, alongside a `desklink_trusted_peers.json` Trust-On-First-Use (TOFU) registry (`IdentityStore`).
2. Both peers generate ephemeral **ECDH P-256** keypairs (`BCRYPT_ECDH_P256_ALGORITHM`) and exchange `HandshakeHelloMsg` (including both `ecdh_public_blob` and `identity_public_blob`) over Control TCP.
3. Both peers derive the ephemeral shared secret `Z` via `BCryptSecretAgreement` + SHA-256 KDF.
4. Peer identity verification (`HandshakeVerifyMsg`):
   - Both sides sign the handshake transcript (`client_ecdh || server_ecdh || sender_id || peer_id`) with their persistent ECDSA P-256 private key (`ecdsa_signature`).
   - If the peer is **already trusted** in `IdentityStore` with an exact matching public key (`TofuCheckResult::TrustedMatch`), valid ECDSA verification authenticates the connection without requiring PIN matching (`salt_context = "TOFU"`).
   - If the peer is **unknown** (`UnknownPeer`) and `tofu_require_pin_first_pair` is enabled, mutual **PIN HMAC-SHA256** verification (`pin_proof`) is required alongside the ECDSA signature; once verified, the peer's public key is pinned in `desklink_trusted_peers.json`.
   - If an already-known `PeerId` presents a **different** public key (`TofuCheckResult::KeyMismatch`), the handshake immediately aborts with `HandshakeResultMsg::key_mismatch = true` and enters `PeerConnectionState::KeyMismatch`.
5. Disjoint directional session keys (`tx_key`, `rx_key`, 4-byte `tx_salt`, 4-byte `rx_salt`) are derived via **RFC 5869 HKDF-SHA256** separately for Realtime/Control (`:RT`) and Bulk (`:BULK`) planes.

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

## 3. v2 Wire Message Additions (`MsgType`)
- `TouchpadGesture` (`0x0204`): Sends 3/4-finger swipe gestures (`ThreeFingerUp/Down/Left/Right`, `FourFingerSwitch`).
- `MouseMoveAbs`: Adds explicit `has_pixel_coords` boolean alongside `(target_x, target_y)` and normalized floats.
- `TopologyUpdate`: Carries both local `monitors` and shared 2D `layouts` for P2P layout convergence.
- `AudioCodecType::PCM24` (`2`): 24-bit packed stereo PCM payload supporting 48 kHz and 96 kHz streams alongside `PCM16` (`0`) and `Opus` (`1`).
- `ClipboardFormatType::PngImage` (`6`): Lossless WIC-encoded PNG image payload preserving 32-bit BGRA alpha channels.
