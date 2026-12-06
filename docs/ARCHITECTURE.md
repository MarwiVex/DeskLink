# DeskLink v2 Architecture

DeskLink is split into a headless static core library (`desklink_core`) and a Win32 + DirectX 11 + Dear ImGui frontend (`DeskLink.exe`, rendered with `Segoe UI` + Latin Extended glyphs).

## Threading, Privilege Model & Dataflow

1. **Windows Service (`DeskLinkService`) + Session Agent (`--agent`)**
   - `WinService` runs under `LocalSystem` in Session 0 (`--service`), discovers the active console session (`WTSGetActiveConsoleSessionId`), duplicates the SYSTEM token to that session (`DuplicateTokenEx`), and spawns `DeskLink.exe --agent` via `CreateProcessAsUserW`.
   - `SessionAgent` listens on `\\.\pipe\DeskLinkPrivilegedIPC` and dynamically switches its thread desktop via `OpenInputDesktop` + `SetThreadDesktop` (`Default` vs `Winlogon`) before invoking `SendInput` or `SendSAS(FALSE)`.
2. **Input Capture Thread (`THREAD_PRIORITY_TIME_CRITICAL`)**
   - Hosts `WH_MOUSE_LL`, `WH_KEYBOARD_LL`, and a message-only `WM_INPUT` Raw Input window (`RIDEV_INPUTSINK`) for relative gaming deltas and `RIM_TYPEHID` Precision Touchpad multi-finger swipe classification.
   - Hook callbacks never lock mutexes or call Winsock; they push `CapturedEvent` structs into a lock-free SPSC `RingBuffer<CapturedEvent, 4096>` and return immediately.
3. **Input Dispatch Thread (`THREAD_PRIORITY_HIGHEST`)**
   - Drains the SPSC ring buffer, performs configurable mouse coalescing (`0..5000 us`), queries `TopologyEngine` (magnetic layouts, active shared edges, dead corners, push/delay guards), and confines the inactive local cursor via a 1×1 invisible layered `ClipCursor` window (`CursorOverlay`).
4. **Input Injection Thread (`THREAD_PRIORITY_HIGHEST`)**
   - Single FIFO consumer queue executing `SendInput` (or delegating via `SessionAgent::try_send_inputs`) sequentially while tracking every pressed scancode/VK/mouse button in `InputStateTracker` bitsets for complete anti-stuck release.
5. **Audio Capture & Playback Threads (MMCSS `Pro Audio`)**
   - Event-driven WASAPI capture (System Loopback, Win10/11 Process Loopback via `ActivateAudioInterfaceAsync`, Microphone) supporting `48 kHz` / `96 kHz`, `16-bit` / `24-bit`, Shared or Exclusive mode (with Shared fallback), plus configurable VAD/DTX silence gating (`-70 dBFS`, `200 ms` hold, `-85 dBFS` comfort noise).
   - Encodes to `PCM16`, `PCM24`, or `Opus` (`OPUS_APPLICATION_RESTRICTED_LOWDELAY`, In-Band FEC enabled).
   - Decoder restores lost frames from packet `N+1` (`decode_fec=1`) before PLC; event-driven playback mixes N peer `AudioJitterBuffer`s with fractional clock-drift resampling (`±0.2%`) and tracks E2E latency.
6. **System Event Monitor & Dual-Stack Network Planes (`PeerManager`)**
   - `SystemEventMonitor` listens to `WM_POWERBROADCAST`, `WM_DISPLAYCHANGE`, `WM_DPICHANGED`, and `NotifyIpInterfaceChange` to broadcast updated monitor topologies and trigger `PeerManager::reset_network()`.
   - **Discovery**: UDP broadcast (`24801`) + native RFC 6762/6763 `MdnsService` (`_desklink._udp.local` on IPv4 `224.0.0.251:5353` and IPv6 `[ff02::fb]:5353`).
   - **Realtime UDP (`24800`, `AF_INET6` `IPV6_V6ONLY=0`, DSCP EF `0xB8`)**: Encrypted mouse moves, audio frames, and QPC ping/pong telemetry.
   - **Control TCP (`24800`, `TCP_NODELAY`)**: Encrypted TOFU+ECDH handshake, key events, mouse buttons/wheels, touchpad gestures, focus transitions, Lock keys, topology sync, and system actions.
   - **Bulk TCP (`24802`)**: Encrypted WIC PNG/HTML/RTF/UTF-8 clipboard sync (with 5-retry clipboard lock helper), file transfers, and 2 px edge OLE Drag & Drop (`EdgeDragDropManager`).
