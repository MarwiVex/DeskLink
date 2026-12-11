# DeskLink

[Versión en Español](README.es.md)

Ultra-low-latency, peer-to-peer **Windows Software KVM & LAN Audio Matrix** written in **C++20** with native Win32, WASAPI, CNG, WIC, OLE, and DirectX 11 APIs. Engineered to eliminate the latency spikes, key transposition bugs, rigid topologies, and lack of audio sharing found in legacy tools.

---

## Screenshots

| 2D Topology & Mixed-DPI | LAN Audio Matrix |
| :---: | :---: |
| ![Topology 2D](docs/assets/topology-2d.png) | ![Audio Matrix](docs/assets/audio-matrix.png) |

| Input & Interactive Hotkeys | Clipboard & File Transfers |
| :---: | :---: |
| ![Input & Hotkeys](docs/assets/input-hotkeys.png) | ![Clipboard & Files](docs/assets/clipboard-files.png) |

| Network, TOFU & Telemetry |
| :---: |
| ![Network & Telemetry](docs/assets/network-telemetry.png) |

---

## Main Features

### 1. Peer-to-Peer Mesh KVM & Windows Session Hardening
- **Symmetric P2P Mesh (No 4-PC Cap)**: Any PC can control any other PC using its own mouse and keyboard (with multi-hop `A -> B -> C` transitions).
- **Service + Session Agent (`--service` / `--agent`)**: `DeskLinkService` (`LocalSystem`) launches a session-scoped agent (`WTSGetActiveConsoleSessionId` + `CreateProcessAsUserW`) switching dynamically between `Default` and `Winlogon` desktops (`OpenInputDesktop` / `SetThreadDesktop`) over a hardened named pipe (`SY`/`BA` DACL, `FILE_FLAG_FIRST_PIPE_INSTANCE`, `OVERLAPPED` I/O) for UAC, Task Manager, Lock Screen control, and `SendSAS` (`Ctrl+Alt+Del`).
- **Zero-Wait Input Hook (`THREAD_PRIORITY_TIME_CRITICAL`)**: Global `WH_MOUSE_LL`, `WH_KEYBOARD_LL`, and `WM_INPUT` (`RIDEV_INPUTSINK`) push events into a lock-free SPSC `RingBuffer<4096>`, with hotkey callbacks dispatched off-hook and `timeBeginPeriod(1)` precision.
- **International Layouts, `AltGr`, `VK_PACKET` & Anti-Stuck Tracker**: Independent left/right modifier tracking, `AltGr` filtering (`is_altgr_active`), `KEYEVENTF_UNICODE` injection for IME/dead-key characters, `InputStateTracker` bitsets, exit-monitor `1x1` `ClipCursor` confinement, and stale-RIT restore filtering.
- **Interactive Hotkey Binder & Precision Touchpad**: Bind custom keyboard combinations or mouse `XButton1`/`XButton2` across all 9 peer slots, plus 3/4-finger Precision Touchpad gesture forwarding (`HidP_*` HID parsing) and smooth scrolling.

### 2. Free 2D Multi-Monitor Topology & Hotplug Resilience
- **Continuous 2D Mixed-DPI Canvas**: Arrange multi-monitor PCs freely anywhere (left, right, above, below, staggered) with automatic Mixed-DPI compensation, magnetic snapping (hold `Alt` to bypass), luminous cyan active crossing edges, and **Clear Offline** management.
- **Hotplug & Power Resilience**: `SystemEventMonitor` listens to `WM_POWERBROADCAST`, `WM_DISPLAYCHANGE`, `WM_DPICHANGED`, and `NotifyUnicastIpAddressChange` to refresh monitor layouts and heal network discovery without dropping healthy sessions.

### 3. Enthusiast LAN Audio Matrix (No Kernel Drivers Required)
- **Hub Mode & Full N × M Matrix**: Route audio from secondary PCs into your main headphones or stream bidirectionally, with independent `(PeerId, stream_id)` jitter buffers so system and microphone streams never collide.
- **Opus In-Band FEC + Hi-Res PCM24 / 96 kHz**: Supports **PCM16**, **PCM24**, and **Opus** (`OPUS_APPLICATION_AUDIO` LBRR In-Band FEC for `>= 10 ms` frames, `RESTRICTED_LOWDELAY` for `2.5/5 ms`), with a 2:1 Blackman FIR decimator (`96 kHz -> 48 kHz`) when mixing PCM and Opus peers.
- **Continuous Cubic Resampler & WASAPI Exclusive**: Stateful Catmull-Rom cubic Hermite resampler, 5.1/7.1 stereo downmix, `24-bit` packed + `wValidBitsPerSample` rendering, `IsFormatSupported` Exclusive negotiation (auto Shared fallback), and zero-allocation circular `AudioJitterBuffer`.
- **VAD / DTX Silence Gate & Mic Forwarding**: Configurable threshold (`-70 dBFS`) and hold timer (`200 ms`) with `-85 dBFS` comfort noise, Follow-Focus Auto-Ducking, and Push-to-Talk microphone forwarding with VB-Cable detection.

### 4. TOFU Security, Dual-Stack IPv6/mDNS & Transfers
- **Post-AEAD Replay Protection & TOFU ECDSA P-256**: Persistent ECDSA P-256 keys protected via Windows **DPAPI** (`CryptProtectData`), first-pair PIN verification (`HMAC-SHA256`), HKDF-SHA256 Bulk challenge-response authentication, and `ReplayWindow` validation executed **only after** AES-256-GCM tag verification.
- **Dual-Stack IPv4/IPv6 + Native mDNS**: `AF_INET6` (`IPV6_V6ONLY=0`) + RFC 6762/6763 `_desklink._udp.local` multicast across active adapters, UDP broadcast, and manual IP/IPv6/Tailscale/ZeroTier peers.
- **WIC Lossless PNG Clipboard & Streaming SHA-256 Transfers**: `CF_DIB`/`CF_DIBV5` lossless PNG compression with 32-bit BGRA alpha, `HTML`/`RTF` + `CF_UNICODETEXT` dual-format clipboard sync with Bulk/Control fallback, 2 px click-through (`WS_EX_TRANSPARENT`) OLE edge Drag & Drop strips, full-file streaming SHA-256 verification, Windows reserved-name sanitization, folder transfers, and cancellation.
- **Bilingual Dark UI (ES/EN) & Portable `/MT` Binary**: DirectX 11 + Dear ImGui (`Segoe UI`), dynamic `WM_DPICHANGED` scaling, DXGI device-reset recovery, and static CRT (`/MT`) portable executable.

---

## Architecture Overview

![DeskLink Architecture](docs/assets/architecture.svg)

Deep-dive documentation:
- [Architecture Guide](docs/ARCHITECTURE.md)
- [Wire Protocol Specification](docs/PROTOCOL.md)

---

## Building from Source (Windows 10 / 11)

### Requirements
- Visual Studio 2022 (MSVC C++20, `/W4`) + Windows SDK 10.0.20348+
- CMake 3.24+
- Git (CMake `FetchContent`: `nlohmann/json`, `xiph/opus`, `ocornut/imgui`)

### Build & Test (9 CTest Suites)
```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure -V
```

### CLI Options
```text
DeskLink.exe --help
DeskLink.exe --minimized
DeskLink.exe --headless
DeskLink.exe --config <path>
DeskLink.exe --setup-firewall
DeskLink.exe --install-service
DeskLink.exe --uninstall-service
DeskLink.exe --service          (Internal Windows SCM)
DeskLink.exe --agent            (Internal Session Agent spawned by DeskLinkService)
```

---

## Default Hotkeys (Customizable in UI)
- `Ctrl + Alt + 1..9`: Switch focus to Local (`1`) or Remote Peer (`2..9`)
- `Ctrl + Alt + Home`: Emergency return focus to Local PC
- `Ctrl + Alt + L`: Toggle Cursor Lock
- `Ctrl + Alt + G`: Toggle Gaming Relative Raw Input mode
- `Ctrl + Alt + M`: Microphone Push-to-Talk
- `Ctrl + Alt + K`: Lock All Connected PCs

## Contributing, Security & License
- Contributions: [CONTRIBUTING.md](CONTRIBUTING.md)
- Security Policy: [SECURITY.md](SECURITY.md)
- License: MIT License — see [LICENSE](LICENSE).
