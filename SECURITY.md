# Security Policy

## Reporting a Vulnerability
If you discover a security vulnerability (e.g. in the ECDH P-256 handshake, AES-256-GCM framing, replay protection, Windows Service privilege boundary, or file transfer path handling), please **do not** open a public issue.

Instead, report it privately via GitHub Security Advisories or contact the maintainer directly.

## Cryptographic Design
See [docs/PROTOCOL.md](docs/PROTOCOL.md) for details on ephemeral ECDH P-256, HKDF-SHA256 key derivation, PIN HMAC-SHA256 mutual authentication, and AES-256-GCM transport encryption.
