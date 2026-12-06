# DeskLink v2

**DeskLink** is an ultra-low-latency, peer-to-peer **Windows Software KVM & LAN Audio Matrix** written in **C++20** with native Win32/WASAPI/CNG/WIC/OLE/DirectX 11 APIs. It is engineered to eliminate the latency spikes, key transposition bugs, rigid topologies, and lack of audio sharing found in legacy tools like Mouse Without Borders.

---

## Key Features (v2.0)

### 1. Peer-to-Peer Mesh KVM & Windows Session Hardening
- **Symmetric P2P Mesh (No 4-PC Cap)**: Any PC can control any other PC using its own mouse and keyboard (with multi-hop `A -> B -> C` transitions).
- **Service + Session Agent (`--service` / `--agent`)**: `DeskLinkService` (`LocalSystem`) launches an active-console session child agent via `WTSGetActiveConsoleSessionId` + `CreateProcessAsUserW` that dynamically switches between `Default` and `Winlogon` desktops (`OpenInputDesktop` / `SetThreadDesktop`) over `\\.\pipe\DeskLinkPrivilegedIPC` for UAC, Task Manager, and Lock Screen control plus `SendSAS` (`Ctrl+Alt+Del`).
- **Clean 1×1 `ClipCursor` Cursor Hiding**: Confines the inactive local cursor to a 1×1 invisible layered capture window with `SetCursor(nullptr)` instead of parking it near screen corners.
- **Zero-Wait Input Hook (`THREAD_PRIORITY_TIME_CRITICAL`)**: Global `WH_MOUSE_LL`, `WH_KEYBOARD_LL`, and `WM_INPUT` (`RIDEV_INPUTSINK`) push into a lock-free SPSC `RingBuffer` and return in microseconds.
- **High Polling-Rate Coalescing & Gaming Raw Input**: Configurable coalescing window (`0..5000 us`) handles 1000–4000 Hz gaming mice, plus unclamped Relative Raw Input (`Ctrl+Alt+G`).
- **Exact Bitset Anti-Stuck Key Tracker & Precision Touchpad**: `InputStateTracker` bitsets (`512` scancodes, `256` VKs, `6` mouse buttons) release every held key/button on focus loss or Wi-Fi drop. Captures & synthesizes 3/4-finger Precision Touchpad swipes and high-resolution smooth scrolling.
- **Interactive Global Hotkey Binder**: Bind custom keyboard combinations or mouse `XButton1`/`XButton2` directly in **Input & Hotkeys** and persist them in `desklink_config.json`.

### 2. Free 2D Multi-Monitor Topology & Hotplug Resilience
- **Continuous 2D Canvas with Magnetic Snap**: Drag multi-monitor PCs freely anywhere with automatic Per-Monitor DPI compensation, magnetic edge/corner snapping (hold `Alt` to bypass), and luminous cyan bars highlighting active crossing edges.
- **Hotplug & Power Resilience**: `SystemEventMonitor` listens to `WM_DISPLAYCHANGE`, `WM_DPICHANGED`, `WM_POWERBROADCAST` (Sleep/Resume), and `NotifyIpInterfaceChange` to refresh monitor layouts and reset sockets with exponential backoff automatically.

### 3. Enthusiast LAN Audio Matrix (No Kernel Drivers Required)
- **Hub Mode & Full N × M Matrix**: Route audio from all secondary PCs into your main headphones, or send audio bidirectionally.
- **Real Opus In-Band FEC + PLC**: Encodes with `OPUS_SET_INBAND_FEC(1)` and reconstructs dropped Wi-Fi frames via real `decode_fec(..., decode_fec=1)` from packet `N+1` before falling back to PLC.
- **Hi-Res PCM24 / 96 kHz & WASAPI Exclusive**: Supports **PCM16**, **PCM24**, and **Opus** at **48 kHz** or **96 kHz**, **16/24-bit**, with optional **WASAPI Exclusive** mode (automatic Shared fallback).
- **VAD / DTX Silence Gate & E2E Latency**: Configurable threshold (`-70 dBFS` default) and hold timer (`200 ms`) pause audio transmission during silence while optionally injecting `-85 dBFS` comfort noise, alongside live per-peer E2E audio latency and FEC recovery counters.
- **WASAPI Loopback & Win10/11 Process Loopback + Mic Forwarding**: Isolate or exclude a specific app PID, adjust per-peer gain/mute, enable Follow-Focus Auto-Ducking, or forward your microphone (Follow-Focus or Push-to-Talk with VB-Cable detection).

### 4. TOFU Security, Dual-Stack Networking, WIC PNG Clipboard & Edge Drag & Drop
- **Dual-Stack IPv4/IPv6 + Native RFC 6762/6763 mDNS**: `AF_INET6` sockets (`IPV6_V6ONLY=0`) + `_desklink._udp.local` multicast discovery alongside UDP broadcast and manual IP/IPv6/Tailscale/ZeroTier connections.
- **TOFU ECDSA P-256 + DPAPI + AES-256-GCM**: Persistent ECDSA P-256 identity encrypted at rest via Windows **DPAPI** (`CryptProtectData`), PIN verification on first pair (`HMAC-SHA256`), automatic ECDSA signature auth thereafter, and `KeyMismatch` protection with peer revocation in the UI.
- **WIC Lossless PNG Clipboard & OLE Edge Drag & Drop**: Compresses `CF_DIB`/`CF_DIBV5` screenshots losslessly via Windows Imaging Component (`PNG` preserving 32-bit BGRA alpha), plus 2 px click-through (`WS_EX_TRANSPARENT`) active screen-edge OLE `IDropTarget` strips, streaming full-file SHA-256 verification, transfer cancellation, and Windows reserved-name sanitization.
- **Bilingual Dark UI (ES/EN), Per-Monitor DPI & Portable `/MT` Binary**: DirectX 11 + Dear ImGui rendered with `Segoe UI` (`16.5 px`, Latin Extended glyphs), dynamic `WM_DPICHANGED` scaling, DXGI device-reset recovery, static CRT (`/MT`) with Windows version resources & `PerMonitorV2` manifest, and automated CI builds with `SHA256SUMS.txt`.

---

## Building from Source (Windows 10 / 11)

### Requirements
- Visual Studio 2022 (MSVC C++20, `/W4`) + Windows SDK 10.0.20348+
- CMake 3.24+
- Git (for CMake `FetchContent`: `xiph/opus`, `ocornut/imgui`, `nlohmann/json`)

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

## License
MIT License — see [LICENSE](LICENSE).
