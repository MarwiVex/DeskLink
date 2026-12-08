#pragma once

#include <atomic>
#include <string>
#include <string_view>
#include <unordered_map>

namespace desklink {

namespace detail {

inline std::atomic<bool>& lang_is_en_flag() {
    static std::atomic<bool> flag{false}; // Default: "es"
    return flag;
}

struct I18nPair {
    const char* es;
    const char* en;
};

inline const std::unordered_map<std::string_view, I18nPair>& i18n_dict() {
    static const std::unordered_map<std::string_view, I18nPair> dict = {
        // Common
        {"common.yes", {"SÍ", "YES"}},
        {"common.no", {"NO", "NO"}},
        {"common.cancel", {"Cancelar", "Cancel"}},
        {"common.accept", {"Aceptar", "Accept"}},
        {"common.reject", {"Rechazar", "Reject"}},
        {"common.browse", {"Examinar...", "Browse..."}},
        {"common.none", {"ninguno", "none"}},

        // Tray menu
        {"tray.tooltip", {"DeskLink - KVM por Software y Audio LAN", "DeskLink - Software KVM & LAN Audio"}},
        {"tray.open", {"Abrir DeskLink", "Open DeskLink"}},
        {"tray.cursor_lock", {"Bloquear Cursor", "Cursor Lock"}},
        {"tray.mute_audio", {"Silenciar / Activar Audio Remoto", "Toggle Remote Audio Mute"}},
        {"tray.lock_all", {"Bloquear Todos los PCs", "Lock All PCs"}},
        {"tray.exit", {"Salir", "Exit"}},

        // Header
        {"header.host", {"Equipo", "Host"}},
        {"header.peers_online", {"Peers Conectados", "Peers Online"}},
        {"header.focus", {"Foco", "Focus"}},
        {"header.local", {"LOCAL", "LOCAL"}},
        {"header.cursor_lock", {"Bloquear Cursor", "Cursor Lock"}},
        {"header.lock_all", {"Bloquear Todos", "Lock All PCs"}},

        // Tabs
        {"tab.topology", {"Topología 2D", "Topology 2D"}},
        {"tab.audio", {"Matriz de Audio", "Audio Matrix"}},
        {"tab.input", {"Entrada y Atajos", "Input & Hotkeys"}},
        {"tab.transfer", {"Portapapeles y Archivos", "Clipboard & Files"}},
        {"tab.network", {"Red y Telemetría", "Network & Telemetry"}},
        {"tab.system", {"Sistema", "System"}},

        // Topology tab
        {"topo.help", {"Arrastra libremente el grupo de monitores de cada PC para replicar tu escritorio físico (izquierda/derecha/arriba/abajo/escalonado). Las diferencias de multi-monitor y DPI se compensan automáticamente.",
                       "Drag each PC's monitor group freely to match your physical desk layout (left/right/above/below/staggered). Multi-monitor & DPI differences are compensated automatically."}},
        {"topo.canvas_zoom", {"Zoom del Lienzo", "Canvas Zoom"}},
        {"topo.reset_view", {"Restablecer Vista", "Reset View"}},
        {"topo.clear_offline", {"Limpiar Offline", "Clear Offline"}},
        {"topo.remove", {"Quitar", "Remove"}},
        {"topo.magnetic_snap", {"Ajuste Magnético (Mantén Alt para omitir)", "Magnetic Snap (Hold Alt to bypass)"}},
        {"topo.peer_sensitivity", {"Sensibilidad del Peer", "Peer Sensitivity"}},
        {"topo.switch_focus", {"Cambiar Foco", "Switch Focus"}},
        {"topo.lock", {"Bloquear", "Lock"}},
        {"topo.sleep", {"Suspender", "Sleep"}},
        {"topo.wol", {"Wake-on-LAN", "Wake-on-LAN"}},
        {"topo.sas", {"Ctrl+Alt+Supr", "Ctrl+Alt+Del"}},
        {"topo.footer_hint", {"Haz clic en cualquier monitor arriba para ajustar sensibilidad o enviar acciones remotas. Brillo cian = bordes activos de cruce.",
                              "Click any monitor above to adjust sensitivity or send remote actions. Cyan glow = active crossing edges."}},

        // Audio tab
        {"audio.enable", {"Activar Motor de Audio LAN", "Enable LAN Audio Engine"}},
        {"audio.hub_mode", {"Modo Hub (Auto-recibir de peers)", "Hub Mode (Auto-receive from peers)"}},
        {"audio.auto_ducking", {"Auto-Ducking (Seguir Foco)", "Auto-Ducking (Follow Focus)"}},
        {"audio.ducking_factor", {"Volumen sin Foco", "Unfocused Volume Factor"}},
        {"audio.sec_capture", {"Captura Local, Formato y Códec", "Local Capture, Format & Codec"}},
        {"audio.capture_source", {"Fuente de Captura", "Capture Source"}},
        {"audio.src_system", {"Loopback del Sistema (Todo el Audio)", "System Loopback (All Audio)"}},
        {"audio.src_process", {"Loopback por Proceso (App Win10/11)", "Process Loopback (Win10/11 App)"}},
        {"audio.src_mic", {"Micrófono", "Microphone"}},
        {"audio.select_process", {"Seleccionar proceso...", "Select Process..."}},
        {"audio.target_app", {"App Objetivo", "Target App"}},
        {"audio.exclude_app", {"Excluir app seleccionada en lugar de aislar", "Exclude selected app instead of isolate"}},
        {"audio.codec_pcm16", {"PCM16 Sin Pérdida (Ethernet)", "PCM16 Lossless (Ethernet)"}},
        {"audio.codec_opus", {"Opus Ultra-Baja Latencia + FEC (Wi-Fi/Mixto)", "Opus Ultra-Low-Latency + In-Band FEC (Wi-Fi/Mixed)"}},
        {"audio.codec_pcm24", {"PCM24 Hi-Res Sin Pérdida (Ethernet)", "PCM24 Hi-Res Lossless (Ethernet)"}},
        {"audio.default_codec", {"Códec Predeterminado", "Default Codec"}},
        {"audio.opus_bitrate", {"Bitrate Opus", "Opus Bitrate"}},
        {"audio.jitter_ms", {"Búfer Jitter (ms)", "Jitter Buffer (ms)"}},
        {"audio.frame_size", {"Tamaño de Trama", "Frame Size"}},
        {"audio.sample_rate", {"Frecuencia", "Sample Rate"}},
        {"audio.bit_depth", {"Profundidad", "Bit Depth"}},
        {"audio.exclusive_mode", {"WASAPI Exclusivo (respaldo Compartido)", "WASAPI Exclusive (fallback Shared)"}},
        {"audio.sec_vad", {"Supresión de Silencio VAD / DTX", "VAD / DTX Silence Suppression"}},
        {"audio.vad_enable", {"Activar Compuerta VAD / DTX", "Enable VAD / DTX Gate"}},
        {"audio.comfort_noise", {"Ruido de Confort (-85 dBFS)", "Comfort Noise (-85 dBFS)"}},
        {"audio.vad_threshold", {"Umbral", "Threshold"}},
        {"audio.vad_hold", {"Retención (ms)", "Hold (ms)"}},
        {"audio.sec_output", {"Salida y Reenvío de Micrófono", "Output & Microphone Forwarding"}},
        {"audio.win_default_render", {"Dispositivo de Salida Predeterminado de Windows", "Windows Default Render Device"}},
        {"audio.main_output", {"Salida Principal de Audio", "Main Audio Output"}},
        {"audio.forward_mic", {"Reenviar Micrófono Local", "Forward Local Microphone"}},
        {"audio.mic_follow_focus", {"Micrófono Sigue al Foco", "Mic Follows Focus"}},
        {"audio.mic_ptt_only", {"Solo Pulsar para Hablar (PTT)", "Push-to-Talk Only"}},
        {"audio.mic_mix_none", {"Mezclar con Salida Principal (Sin VB-Cable seleccionado)", "Mix with Main Output (No VB-Cable selected)"}},
        {"audio.mic_mix_main", {"Mezclar con Salida Principal", "Mix with Main Output"}},
        {"audio.mic_output", {"Salida Micrófono Remoto (Cable Virtual)", "Remote Mic Output (Virtual Cable)"}},
        {"audio.virtual_cable_tag", {"[Cable Virtual] ", "[Virtual Cable] "}},
        {"audio.sec_matrix", {"Matriz de Enrutamiento y Mezclador en Vivo", "Audio Routing Matrix & Live Mixer"}},
        {"audio.no_peers", {"Aún no se han descubierto peers. Conecta un peer para configurar el enrutamiento y mezclador por PC.",
                            "No peers discovered yet. Connect a peer to configure per-PC routing and mixer."}},
        {"audio.col_peer", {"Peer", "Peer"}},
        {"audio.col_send", {"Enviar -> Peer", "Send -> Peer"}},
        {"audio.col_recv", {"Recibir <- Peer", "Recv <- Peer"}},
        {"audio.col_codec", {"Códec", "Codec"}},
        {"audio.col_gain", {"Ganancia", "Gain"}},
        {"audio.col_mute", {"Silenciar", "Mute"}},
        {"audio.col_vu_jitter", {"VU / Jitter", "VU / Jitter"}},
        {"audio.col_e2e_fec", {"Latencia E2E / FEC", "E2E Latency / FEC"}},

        // Input tab
        {"input.sec_mouse", {"Optimización de Ratón, Touchpad y Tasa de Sondeo", "Mouse, Touchpad & Polling Rate Optimization"}},
        {"input.coalesce_us", {"Ventana de Coalescencia Alta Frecuencia (us)", "High-Polling Coalescing Window (us)"}},
        {"input.coalesce_hint", {"0 us = paquetes raw inmediatos (Ethernet); 1000-2500 us = agrupa ratones 1000Hz-4000Hz para Wi-Fi.",
                                 "0 us = immediate raw packets (Ethernet); 1000-2500 us = coalesces 1000Hz-4000Hz mice for Wi-Fi."}},
        {"input.gaming_mode", {"Modo Gaming / Entrada Relativa 3D Raw", "Gaming / 3D Relative Raw Input Mode"}},
        {"input.touchpad_gestures", {"Gestos de Touchpad de Precisión (3/4 Dedos)", "Precision Touchpad Gestures (3/4-Finger)"}},
        {"input.sec_edges", {"Bordes de Pantalla y Transiciones", "Screen Edges & Transitions"}},
        {"input.edge_delay", {"Retardo de Resistencia en Borde (ms)", "Edge Resistance Delay (ms)"}},
        {"input.edge_push", {"Empuje Adicional en Borde (px)", "Edge Push Distance (px)"}},
        {"input.dead_corner", {"Zona Muerta en Esquinas (px)", "Dead Corner Exclusion Zone (px)"}},
        {"input.magnetic_snap", {"Ajuste Magnético de Bordes en Topología 2D", "Magnetic Edge Snapping in Topology 2D"}},
        {"input.wrap_around", {"Envolvente Continua en Bordes Exteriores", "Wrap-Around at Outer Screen Edges"}},
        {"input.sync_locks", {"Sincronizar Bloq Mayús / Num / Despl", "Sync Caps Lock / Num Lock / Scroll Lock"}},
        {"input.hide_remote_cursor", {"Ocultar Cursor Remoto Inactivo (Clip 1x1)", "Hide Inactive Remote Cursor (1x1 Clip)"}},
        {"input.transition_halo", {"Mostrar Halo Luminoso al Cambiar de Pantalla", "Show Glowing Halo on Screen Transition"}},
        {"input.sec_hotkeys", {"Atajos Globales Interactivos (Clic para Asignar Tecla o XButton1/2)",
                               "Interactive Global Hotkeys (Click to Bind Key or Mouse XButton1/2)"}},
        {"input.press_key", {"Pulsa tecla / XButton (Esc cancela)...", "Press key / XButton (Esc cancels)..."}},
        {"input.hk_cursor_lock", {"Alternar Bloqueo de Cursor", "Toggle Cursor Lock"}},
        {"input.hk_gaming_mode", {"Alternar Modo Gaming Relativo", "Toggle Gaming Relative Mode"}},
        {"input.hk_mic_ptt", {"Micrófono Pulsar para Hablar (PTT)", "Push-to-Talk Microphone"}},
        {"input.hk_lock_all", {"Bloquear Todos los PCs Conectados", "Lock All Connected PCs"}},
        {"input.hk_focus_slot", {"Foco Ranura #%zu (1=Local)", "Focus Slot #%zu (1=Local)"}},
        {"input.hk_emergency", {"Ctrl + Alt + Inicio : Retorno de emergencia siempre activo hacia el PC Local.",
                                "Ctrl + Alt + Home : Always active emergency return focus to Local PC."}},

        // Transfer tab
        {"transfer.sec_clipboard", {"Sincronización de Portapapeles (PNG WIC Sin Pérdida + Alfa)",
                                    "Clipboard Synchronization (WIC Lossless PNG + Alpha)"}},
        {"transfer.sync_text", {"Sincronizar Texto", "Sync Text Clipboard"}},
        {"transfer.sync_images", {"Sincronizar Imágenes (PNG WIC / Alfa)", "Sync Images (WIC PNG / Alpha)"}},
        {"transfer.sync_html_rtf", {"Sincronizar HTML / RTF", "Sync HTML / RTF"}},
        {"transfer.sync_files", {"Sincronizar Copiar/Pegar Archivos (Ctrl+C -> Ctrl+V)", "Sync File Copy/Paste (Ctrl+C -> Ctrl+V)"}},
        {"transfer.drag_drop", {"Arrastrar y Soltar OLE en Bordes (Bandas 2px)", "OLE Edge Drag & Drop (2px Border Strips)"}},
        {"transfer.max_clip_mb", {"Portapapeles Automático Máx. (MB)", "Max Auto Clipboard (MB)"}},
        {"transfer.confirm_large", {"Confirmar Transferencias Grandes", "Confirm Large File Transfers"}},
        {"transfer.confirm_thresh", {"Umbral (MB)", "Threshold (MB)"}},
        {"transfer.bw_cap", {"Límite Ancho de Banda Bulk (Mbps, 0=Ilimitado)", "Bulk Bandwidth Cap (Mbps, 0=Unlimited)"}},
        {"transfer.download_dir", {"Carpeta de descargas: %s (¡También puedes arrastrar archivos sobre esta ventana!)",
                                   "Download directory: %s (Also drag & drop files directly onto this window!)"}},
        {"transfer.change_folder", {"Cambiar Carpeta...", "Change Folder..."}},
        {"transfer.sec_send", {"Enviar Archivo Manualmente", "Send File Manually"}},
        {"transfer.target_peer", {"Peer Destino", "Target Peer"}},
        {"transfer.all_connected", {"Todos los Peers Conectados", "All Connected Peers"}},
        {"transfer.file_path", {"Ruta del Archivo", "File Path"}},
        {"transfer.send_btn", {"Enviar", "Send"}},
        {"transfer.sec_list", {"Transferencias", "Transfers"}},
        {"transfer.empty", {"No hay transferencias de archivos activas o recientes.", "No active or recent file transfers."}},
        {"transfer.col_file", {"Archivo", "File"}},
        {"transfer.col_dir", {"Dirección", "Direction"}},
        {"transfer.col_size", {"Tamaño", "Size"}},
        {"transfer.col_progress", {"Progreso", "Progress"}},
        {"transfer.col_action", {"Acción / Estado", "Action / Status"}},
        {"transfer.upload", {"Envío", "Upload"}},
        {"transfer.download", {"Descarga", "Download"}},
        {"transfer.st_in_progress", {"En Progreso", "In Progress"}},
        {"transfer.st_waiting", {"Esperando al Peer", "Waiting Peer"}},
        {"transfer.st_completed", {"Completada", "Completed"}},
        {"transfer.st_rejected", {"Rechazada", "Rejected"}},
        {"transfer.st_failed", {"Fallida", "Failed"}},
        {"transfer.st_cancelled", {"Cancelada", "Cancelled"}},

        // Network tab
        {"net.sec_presets", {"Perfiles de Red", "Network Profile Presets"}},
        {"net.preset_eth", {"Ethernet Ultra-Baja Latencia (0us coalescencia, PCM24, 2.5ms)",
                            "Ethernet Ultra-Low Latency (0us coalesce, PCM24, 2.5ms)"}},
        {"net.preset_wifi", {"Wi-Fi Resiliente (2.5ms coalescencia, Opus 128k + FEC, 10ms, 20ms jitter)",
                             "Wi-Fi Resilient (2.5ms coalesce, Opus 128k + FEC, 10ms, 20ms jitter)"}},
        {"net.preset_mixed", {"LAN Mixta (1ms coalescencia, Opus 256k + FEC, 10ms, 20ms jitter)",
                              "Mixed LAN (1ms coalesce, Opus 256k + FEC, 10ms, 20ms jitter)"}},
        {"net.preset_label", {"Perfil", "Preset"}},
        {"net.sec_security", {"Seguridad y Emparejamiento (TOFU ECDSA P-256 + ECDH + AES-256-GCM)",
                              "Security & Pairing (TOFU ECDSA P-256 + ECDH + AES-256-GCM)"}},
        {"net.pairing_pin", {"PIN de Emparejamiento", "Pairing PIN"}},
        {"net.apply_pin", {"Aplicar PIN", "Apply PIN"}},
        {"net.require_pin", {"Requerir PIN en Primer Emparejamiento (TOFU)", "Require PIN on First Pair (TOFU)"}},
        {"net.auto_disc", {"Auto-Descubrimiento UDP", "UDP Auto-Discovery"}},
        {"net.mdns", {"mDNS (_desklink._udp.local)", "mDNS (_desklink._udp.local)"}},
        {"net.ipv6", {"Doble Pila IPv6", "Dual-Stack IPv6"}},
        {"net.dscp", {"QoS DSCP (EF)", "DSCP QoS (EF)"}},
        {"net.uninit", {"sin inicializar", "uninitialized"}},
        {"net.local_info", {"ID Peer Local: %s | Huella Identidad: %s", "Local Peer ID: %s | Identity FP: %s"}},
        {"net.ports_info", {"IPs Locales: %s | Puertos: RT=%u, Desc=%u, Bulk=%u, mDNS=5353",
                            "Local IPs: %s | Ports: RT=%u, Disc=%u, Bulk=%u, mDNS=5353"}},
        {"net.sec_manual", {"Conectar Peer Manual (Subredes / VLAN / IPv6 / Tailscale / ZeroTier)",
                            "Connect Manual Peer (Subnets / VLAN / IPv6 / Tailscale / ZeroTier)"}},
        {"net.ip_addr", {"Dirección IP", "IP Address"}},
        {"net.port", {"Puerto", "Port"}},
        {"net.label", {"Etiqueta", "Label"}},
        {"net.connect_btn", {"Conectar Peer", "Connect Peer"}},
        {"net.sec_peers", {"Peers Conectados y Telemetría en Vivo", "Connected Peers & Live Telemetry"}},
        {"net.waiting_peers", {"Esperando peers por LAN, mDNS o conexión manual...",
                               "Waiting for peers on LAN, mDNS, or manual connection..."}},
        {"net.col_host", {"Nombre", "Hostname"}},
        {"net.col_ip_mac", {"IP / MAC", "IP / MAC"}},
        {"net.col_state", {"Estado", "State"}},
        {"net.col_trust", {"Confianza", "Trust"}},
        {"net.col_rtt", {"RTT (ms)", "RTT (ms)"}},
        {"net.col_jitter", {"Jitter (ms)", "Jitter (ms)"}},
        {"net.col_loss_fec", {"Pérdida / FEC", "Loss / FEC"}},
        {"net.col_tx_rx", {"TX / RX kbps", "TX / RX kbps"}},
        {"net.st_disconnected", {"Desconectado", "Disconnected"}},
        {"net.st_connected", {"Conectado", "Connected"}},
        {"net.st_handshaking", {"Negociando", "Handshaking"}},
        {"net.st_auth_failed", {"PIN Incorrecto", "PIN Mismatch"}},
        {"net.st_key_mismatch", {"¡Clave Distinta!", "Key Mismatch!"}},
        {"net.rtt_hist", {"Historial RTT (ms)", "RTT History (ms)"}},
        {"net.jitter_hist", {"Historial Jitter (ms)", "Jitter History (ms)"}},
        {"net.sec_trusted", {"Peers de Confianza (Almacén TOFU de Claves Públicas)",
                             "Trusted Peers (TOFU Public Key Store)"}},
        {"net.no_trusted", {"Aún no hay claves TOFU guardadas. Empareja un peer con el PIN para fijar su identidad ECDSA P-256.",
                            "No TOFU peer keys stored yet. Pair with a peer using the PIN to pin its ECDSA P-256 identity."}},
        {"net.col_peer_id", {"ID del Peer", "Peer ID"}},
        {"net.col_fp", {"Huella ECDSA", "ECDSA Fingerprint"}},
        {"net.col_trusted_at", {"Confiado Desde", "Trusted At"}},
        {"net.col_action", {"Acción", "Action"}},
        {"net.revoke", {"Revocar", "Revoke"}},

        // System tab
        {"sys.sec_win", {"Integración con Windows y Privilegios (Servicio + Agente de Sesión)",
                         "Windows Integration & Privileges (Service + Session Agent)"}},
        {"sys.status_line", {"Proceso Elevado: %s | Servicio Instalado: %s | Servicio Activo: %s",
                             "Process Elevated: %s | Service Installed: %s | Service Running: %s"}},
        {"sys.service_desc", {"Cuando está instalado, DeskLinkService lanza el Agente de Sesión (--agent) en el escritorio activo para control de UAC y Pantalla de Bloqueo (Winlogon).",
                              "When installed, DeskLinkService spawns Session Agent (--agent) into the active desktop for UAC & Winlogon Lock Screen control."}},
        {"sys.install_svc", {"Instalar e Iniciar Servicio Windows (UAC / Bloqueo)",
                             "Install & Start Windows Service (UAC / Lock Screen)"}},
        {"sys.uninstall_svc", {"Desinstalar Servicio", "Uninstall Service"}},
        {"sys.config_fw", {"Configurar Reglas de Firewall", "Configure Windows Firewall Rules"}},
        {"sys.msg_svc_installed", {"DeskLinkService instalado e iniciado.", "DeskLinkService installed and started."}},
        {"sys.msg_svc_install_fail", {"Error al instalar servicio: ", "Service install failed: "}},
        {"sys.msg_svc_uninstalled", {"DeskLinkService desinstalado.", "DeskLinkService uninstalled."}},
        {"sys.msg_svc_uninstall_fail", {"Error al desinstalar servicio: ", "Service uninstall failed: "}},
        {"sys.msg_fw_ok", {"Reglas de firewall agregadas correctamente.", "Firewall rules added cleanly."}},
        {"sys.msg_fw_fail", {"Configurar el firewall requiere privilegios de Administrador.",
                             "Firewall rule setup requires Administrator privileges."}},
        {"sys.autostart", {"Iniciar con Windows (HKCU Run)", "Start silently with Windows (HKCU Run)"}},
        {"sys.start_minimized", {"Iniciar minimizado en la Bandeja del Sistema", "Start minimized to System Tray"}},
        {"sys.language", {"Idioma / Language", "Language / Idioma"}},
        {"sys.sec_log", {"Registro de Diagnóstico en Vivo", "Live Diagnostics Log"}},
        {"sys.clear_log", {"Limpiar Registro", "Clear Log"}},
    };
    return dict;
}

} // namespace detail

inline void set_ui_language(const std::string& lang) {
    detail::lang_is_en_flag().store(lang == "en", std::memory_order_relaxed);
}

inline const char* ui_language() {
    return detail::lang_is_en_flag().load(std::memory_order_relaxed) ? "en" : "es";
}

inline const char* tr(const char* key) {
    if (!key) return "";
    const auto& dict = detail::i18n_dict();
    const auto it = dict.find(key);
    if (it == dict.end()) return key;
    return detail::lang_is_en_flag().load(std::memory_order_relaxed) ? it->second.en : it->second.es;
}

inline std::string tr_id(const char* key, const char* stable_id) {
    std::string s = tr(key);
    if (stable_id && stable_id[0] != '\0') {
        s += "###";
        s += stable_id;
    }
    return s;
}

} // namespace desklink
