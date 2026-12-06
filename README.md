# DeskLink

**DeskLink** is an ultra-low-latency, peer-to-peer **Windows Software KVM & LAN Audio Matrix** written in **C++20** with native Win32/WASAPI/CNG/DirectX 11 APIs. It is engineered to eliminate the latency spikes, key transposition bugs, rigid topologies, and lack of audio sharing found in legacy tools like Mouse Without Borders.

---

## Key Features

### 1. Peer-to-Peer Mesh KVM (No 4-PC Cap)
- **Symmetric P2P Mesh**: Any PC can control any other PC using its own mouse and keyboard (with multi-hop `A -> B -> C` transitions).
- **Zero-Wait Input Hook (`THREAD_PRIORITY_TIME_CRITICAL`)**: Global `WH_MOUSE_LL`, `WH_KEYBOARD_LL`, and `WM_INPUT` Raw Input push into a lock-free SPSC `RingBuffer` and return in microseconds.
- **High Polling-Rate Coalescing**: Configurable microsecond coalescing window (0 us for Ethernet, 1000-2500 us for Wi-Fi) handles 1000-4000 Hz gaming mice cleanly.
- **Gaming / 3D Relative Mode**: Streams pure Raw Input `(dx, dy)` deltas for cameras and locked-cursor apps (`Ctrl+Alt+G`).
- **Strict FIFO Injection (`SendInput`)**: Eliminates out-of-order keystrokes; supports hardware scancodes, media keys, `XButton1/2`, horizontal wheel (`HWHEEL`), Lock key sync (`Caps/Num/Scroll`), and remote `Ctrl+Alt+Del` (`SendSAS`).
- **Windows Service Mode**: Optional `LocalSystem` service (`--install-service`) for UAC prompts, Task Manager, and Lock Screen control.

### 2. Free 2D Multi-Monitor Topology
- **Continuous 2D Canvas**: Drag and position multi-monitor PCs freely anywhere (top, bottom, left, right, staggered) with automatic resolution and Per-Monitor DPI compensation.
- **Edge Ergonomics**: Configurable **dead corners**, **edge delay & push resistance**, **wrap-around**, **cursor lock** (`Ctrl+Alt+L`), per-peer sensitivity, and an animated **transition halo** overlay.

### 3. Low-Latency LAN Audio Matrix (No Kernel Drivers Required)
- **Hub Mode & Full N x M Matrix**: Route audio from all secondary PCs into your main headphones, or send audio bidirectionally.
- **WASAPI Loopback & Windows 10/11 Per-App Process Loopback**: Stream all system audio or isolate/exclude a specific application PID.
- **Dual Codec**: **PCM16 Lossless** (Ethernet) or **Opus Restricted-Low-Delay** (`2.5 / 5 / 10 / 20 ms` frames with in-band FEC and PLC for Wi-Fi).
- **Adaptive Jitter Buffer + Clock-Drift Resampling**: Eliminates long-session audio clicks/pops caused by crystal clock differences between PCs.
- **Mixer & Auto-Ducking**: Per-peer volume/mute/VU meter, Follow-Focus ducking, and Microphone forwarding (Follow-Focus or Push-to-Talk `Ctrl+Alt+M`, with VB-Cable detection).

### 4. Encrypted 3-Plane Transport & Productivity
- **Zero Head-of-Line Blocking**: Realtime UDP (mouse moves, audio, ping/pong) + Reliable Control TCP (`TCP_NODELAY`) + Separate Bulk TCP (clipboard & files with optional bandwidth cap).
- **End-to-End Security**: Ephemeral **ECDH P-256** + **HKDF-SHA256** + **PIN HMAC-SHA256** + **AES-256-GCM** with replay protection.
- **Rich Clipboard & File Transfers**: UTF-8 text, HTML, RTF, DIB images, `Ctrl+C`/`Ctrl+V` files, and Drag & Drop with SHA-256 loop guard.
- **QoL & Telemetry**: Live RTT, RFC 3550 jitter, packet loss %, Wake-on-LAN (Magic Packet), Lock All (`Ctrl+Alt+K`), Remote Sleep, System Tray (zero GPU/CPU when hidden), and silent startup.

---

## Building from Source (Windows 10 / 11)

### Requirements
- Visual Studio 2022 (MSVC C++20) + Windows SDK 10.0.20348+
- CMake 3.24+
- Git (for CMake `FetchContent`: `xiph/opus`, `ocornut/imgui`, `nlohmann/json`)

### Build & Test
```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

### CLI Options
```text
DeskLink.exe --help
DeskLink.exe --minimized
DeskLink.exe --headless
DeskLink.exe --setup-firewall
DeskLink.exe --install-service
DeskLink.exe --uninstall-service
```

---

## Default Hotkeys
- `Ctrl + Alt + 1..9`: Switch focus to Local (`1`) or Remote Peer (`2..9`)
- `Ctrl + Alt + Home`: Emergency return focus to Local PC
- `Ctrl + Alt + L`: Toggle Cursor Lock
- `Ctrl + Alt + G`: Toggle Gaming Relative Raw Input mode
- `Ctrl + Alt + M`: Microphone Push-to-Talk
- `Ctrl + Alt + K`: Lock All Connected PCs

## License
MIT License — see [LICENSE](LICENSE).
