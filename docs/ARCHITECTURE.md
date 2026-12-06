# DeskLink Architecture

DeskLink is split into a headless static core library (`desklink_core`) and a Win32 + DirectX 11 + Dear ImGui frontend (`DeskLink.exe`).

## Threading & Dataflow

1. **Input Capture Thread (`THREAD_PRIORITY_TIME_CRITICAL`)**
   - Hosts `WH_MOUSE_LL`, `WH_KEYBOARD_LL`, and a message-only `WM_INPUT` Raw Input window.
   - Hook callbacks never lock mutexes or call Winsock; they push `CapturedEvent` structs into a lock-free power-of-2 SPSC `RingBuffer<CapturedEvent, 4096>` and return immediately.
2. **Input Dispatch Thread (`THREAD_PRIORITY_HIGHEST`)**
   - Drains the SPSC ring buffer, performs configurable mouse delta coalescing (`0..5000 us`), evaluates 2D multi-monitor edge crossings via `TopologyEngine`, and routes events to `PeerManager`.
3. **Input Injection Thread (`THREAD_PRIORITY_HIGHEST`)**
   - Single FIFO consumer queue executing `SendInput` sequentially so keyboard/mouse events never overtake each other.
4. **Audio Capture & Playback Threads (MMCSS `Pro Audio`)**
   - Event-driven WASAPI capture (System Loopback, Win10/11 Process Loopback via `ActivateAudioInterfaceAsync`, Microphone).
   - Encodes to PCM16 or Opus (`OPUS_APPLICATION_RESTRICTED_LOWDELAY`).
   - Event-driven WASAPI playback mixes N peer `AudioJitterBuffer`s with fractional linear resampling (`±0.2%`) for clock-drift compensation and optional Follow-Focus auto-ducking.
5. **Network Planes (`PeerManager`)**
   - **Discovery UDP (`24801`)**: Broadcast beacon announcing peer ID, hostname, MAC, ports, and monitors.
   - **Realtime UDP (`24800`, DSCP EF `0xB8`)**: Encrypted mouse moves, audio frames, and QPC ping/pong telemetry.
   - **Control TCP (`24800`, `TCP_NODELAY`)**: Encrypted handshake, key events, mouse buttons/wheels, focus transitions, Lock key state, and system actions.
   - **Bulk TCP (`24802`)**: Encrypted rich clipboard payloads and chunked file transfers with optional bandwidth throttling.
