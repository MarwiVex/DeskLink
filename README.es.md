# DeskLink

[English Version](README.md)

**KVM por software y Matriz de Audio LAN para Windows** de ultra baja latencia y arquitectura peer-to-peer, escrito en **C++20** con APIs nativas Win32, WASAPI, CNG, WIC, OLE y DirectX 11. Diseñado para eliminar picos de latencia, teclas atascadas, topologías rígidas y la falta de audio compartido de herramientas heredadas.

---

## Capturas

| Topología 2D y Mixed-DPI | Matriz de Audio LAN |
| :---: | :---: |
| ![Topología 2D](docs/assets/topology-2d.png) | ![Matriz de Audio](docs/assets/audio-matrix.png) |

| Entrada y Atajos Interactivos | Portapapeles y Archivos |
| :---: | :---: |
| ![Entrada y Atajos](docs/assets/input-hotkeys.png) | ![Portapapeles y Archivos](docs/assets/clipboard-files.png) |

| Red, TOFU y Telemetría |
| :---: |
| ![Red y Telemetría](docs/assets/network-telemetry.png) |

---

## Características Principales

### 1. KVM Mesh Peer-to-Peer y Endurecimiento en Windows
- **Malla P2P Simétrica (Sin Límite de 4 PCs)**: Cualquier PC puede controlar a cualquier otra usando su propio mouse y teclado (con transiciones multi-salto `A -> B -> C`).
- **Servicio + Session Agent (`--service` / `--agent`)**: `DeskLinkService` (`LocalSystem`) lanza un agente de sesión (`WTSGetActiveConsoleSessionId` + `CreateProcessAsUserW`) que alterna dinámicamente entre los escritorios `Default` y `Winlogon` (`OpenInputDesktop` / `SetThreadDesktop`) sobre un pipe endurecido (DACL `SY`/`BA`, `FILE_FLAG_FIRST_PIPE_INSTANCE`, I/O `OVERLAPPED`) para controlar ventanas UAC, Administrador de Tareas, pantalla de bloqueo y enviar `Ctrl+Alt+Supr` (`SendSAS`).
- **Hook Sin Esperas (`THREAD_PRIORITY_TIME_CRITICAL`)**: `WH_MOUSE_LL`, `WH_KEYBOARD_LL` y `WM_INPUT` (`RIDEV_INPUTSINK`) empujan eventos a un `RingBuffer<4096>` SPSC lock-free, ejecutando callbacks de hotkeys fuera del hook y con precisión `timeBeginPeriod(1)`.
- **Teclados Internacionales, `AltGr`, `VK_PACKET` y Anti-Stuck**: Rastreo independiente de modificadores L/R, filtro de `AltGr`, inyección `KEYEVENTF_UNICODE` para IME y acentos/tildes, bitsets `InputStateTracker`, confinamiento `1x1` con `ClipCursor` en el monitor de salida y filtrado anti-RIT al retornar foco.
- **Capturador Interactivo de Atajos y Precision Touchpad**: Asigna combinaciones de teclado o botones laterales (`XButton1`/`XButton2`) en los 9 slots de peers, además de gestos de 3/4 dedos vía `HidP_*` y scroll suave.

### 2. Topología 2D Libre y Resiliencia ante Cambios de Red/Pantalla
- **Lienzo 2D Continuo Mixed-DPI**: Organiza libremente PCs multi-monitor (izquierda, derecha, arriba, abajo o escalonado) con compensación Mixed-DPI sin solapamientos, ajuste magnético (mantén `Alt` para omitir), bordes cian activos y botón **Limpiar Offline**.
- **Detección Dinámica de Hardware y Energía**: `SystemEventMonitor` responde a `WM_POWERBROADCAST`, `WM_DISPLAYCHANGE`, `WM_DPICHANGED` y `NotifyUnicastIpAddressChange` para actualizar monitores y refrescar el descubrimiento sin cortar sesiones activas.

### 3. Matriz de Audio LAN Nivel Entusiasta (Sin Drivers Externos)
- **Modo Hub y Matriz N × M**: Escucha todas tus PCs secundarias en tus audífonos principales o transmite bidireccionalmente, con jitter buffers separados por `(PeerId, stream_id)` para que sistema y micrófono no colisionen.
- **Opus In-Band FEC + PCM24 / 96 kHz**: Soporta **PCM16**, **PCM24** y **Opus** (`OPUS_APPLICATION_AUDIO` con LBRR In-Band FEC real en frames `>= 10 ms`, `RESTRICTED_LOWDELAY` en `2.5/5 ms`), con decimador FIR Blackman 2:1 (`96 kHz -> 48 kHz`) al combinar peers PCM y Opus.
- **Resampler Cúbico Continuo y WASAPI Exclusive**: Resampler Hermite cúbico continuo, downmix estéreo 5.1/7.1, salida `24-bit` packed + `wValidBitsPerSample`, negociación `IsFormatSupported` en Exclusive (fallback automático a Shared) y `AudioJitterBuffer` circular sin asignaciones en tiempo real.
- **Puerta VAD / DTX y Micrófono**: Umbral configurable (`-70 dBFS`) y retención (`200 ms`) con *comfort noise* (`-85 dBFS`), Auto-Ducking al seguir foco y envío de micrófono (Follow-Focus o Push-to-Talk con detección de VB-Cable).

### 4. Seguridad TOFU, Dual-Stack IPv6/mDNS y Transferencias
- **Protección Anti-Replay Post-AEAD y TOFU ECDSA P-256**: Claves ECDSA P-256 cifradas en reposo con **DPAPI** (`CryptProtectData`), verificación por PIN en el primer emparejamiento (`HMAC-SHA256`), autenticación Bulk challenge-response por HKDF-SHA256 y `ReplayWindow` actualizado **solo tras verificar** la etiqueta AES-256-GCM.
- **Dual-Stack IPv4/IPv6 + mDNS Nativo**: `AF_INET6` (`IPV6_V6ONLY=0`) + multicast `_desklink._udp.local` (RFC 6762/6763) en todas las interfaces activas, broadcast UDP y peers manuales (IP/IPv6/Tailscale/ZeroTier).
- **Portapapeles PNG WIC y Transferencias con SHA-256 Streaming**: Compresión PNG sin pérdida conservando alfa de 32 bits, sincronización dual `HTML`/`RTF` + `CF_UNICODETEXT` con respaldo por canal de control, tiras OLE de `2 px` transparentes a clics normales (`WS_EX_TRANSPARENT`), verificación SHA-256 completa, sanitización de nombres reservados de Windows, envío de carpetas y cancelación.
- **UI Bilingüe (ES/EN) y Binario Portable `/MT`**: DirectX 11 + Dear ImGui (`Segoe UI`), escalado `WM_DPICHANGED`, recuperación DXGI y CRT estático (`/MT`) sin dependencias externas.

---

## Resumen de Arquitectura

![Arquitectura de DeskLink](docs/assets/architecture.svg)

Documentación técnica detallada:
- [Guía de Arquitectura](docs/ARCHITECTURE.md)
- [Especificación del Protocolo](docs/PROTOCOL.md)

---

## Compilar desde el Código Fuente (Windows 10 / 11)

### Requisitos
- Visual Studio 2022 (MSVC C++20, `/W4`) + Windows SDK 10.0.20348+
- CMake 3.24+
- Git (CMake `FetchContent`: `nlohmann/json`, `xiph/opus`, `ocornut/imgui`)

### Compilación y Pruebas (9 Suites CTest)
```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure -V
```

### Opciones CLI
```text
DeskLink.exe --help
DeskLink.exe --minimized
DeskLink.exe --headless
DeskLink.exe --config <ruta>
DeskLink.exe --setup-firewall
DeskLink.exe --install-service
DeskLink.exe --uninstall-service
DeskLink.exe --service          (Uso interno de Windows SCM)
DeskLink.exe --agent            (Session Agent interno lanzado por DeskLinkService)
```

---

## Atajos por Defecto (Personalizables en la UI)
- `Ctrl + Alt + 1..9`: Cambiar foco a PC Local (`1`) o Peer Remoto (`2..9`)
- `Ctrl + Alt + Home`: Retorno de emergencia a la PC Local
- `Ctrl + Alt + L`: Activar/Desactivar Cursor Lock
- `Ctrl + Alt + G`: Activar/Desactivar Modo Gaming Raw Input
- `Ctrl + Alt + M`: Micrófono Push-to-Talk
- `Ctrl + Alt + K`: Bloquear todas las PCs conectadas

## Contribuciones, Seguridad y Licencia
- Contribuciones: [CONTRIBUTING.md](CONTRIBUTING.md)
- Política de Seguridad: [SECURITY.md](SECURITY.md)
- Licencia: Licencia MIT — consulta [LICENSE](LICENSE).
