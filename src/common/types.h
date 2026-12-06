#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace desklink {

constexpr uint32_t kProtocolMagic = 0x444C4B32; // "DLK2"
constexpr uint16_t kProtocolVersion = 2;
constexpr uint64_t kInjectedInputTag = 0x444C4B494E4A0001ULL; // "DLKINJ\x00\x01"

constexpr uint16_t kDefaultRealtimePort = 24800;
constexpr uint16_t kDefaultDiscoveryPort = 24801;
constexpr uint16_t kDefaultBulkPort = 24802;

using PeerId = std::string; // 16-hex-char persistent peer identifier

struct MonitorRect {
    uint32_t id = 0;
    std::string name;
    int32_t x = 0;      // Local virtual desktop coords (px)
    int32_t y = 0;
    int32_t width = 1920;
    int32_t height = 1080;
    uint32_t dpi = 96;
    bool primary = false;
};

struct PeerLayout {
    PeerId peer_id;
    std::string hostname;
    float canvas_x = 0.0f; // Position on free 2D logical canvas
    float canvas_y = 0.0f;
    float sensitivity = 1.0f;
    std::vector<MonitorRect> monitors;
};

enum class EdgeDirection : uint8_t {
    Left = 0,
    Right = 1,
    Top = 2,
    Bottom = 3
};

struct SharedEdgeSegment {
    PeerId from_peer;
    PeerId to_peer;
    EdgeDirection dir = EdgeDirection::Right;
    float cx1 = 0.0f;
    float cy1 = 0.0f;
    float cx2 = 0.0f;
    float cy2 = 0.0f;
    // Corresponding local OS virtual screen bounds (when from_peer is local)
    int32_t os_x1 = 0;
    int32_t os_y1 = 0;
    int32_t os_x2 = 0;
    int32_t os_y2 = 0;
};

enum class NetworkPreset : uint8_t {
    EthernetUltraLow = 0,
    WiFiResilient = 1,
    MixedLAN = 2
};

enum class AudioCodecType : uint8_t {
    PCM16 = 0,
    Opus = 1,
    PCM24 = 2
};

enum class AudioCaptureSource : uint8_t {
    SystemLoopback = 0,
    ProcessLoopback = 1,
    Microphone = 2
};

struct AudioRouteConfig {
    bool send_to_peer = false;
    bool receive_from_peer = true;
    AudioCodecType codec = AudioCodecType::Opus;
    uint32_t frame_ms = 10;
    uint32_t frame_us = 10000;      // 2500, 5000, 10000, 20000
    uint32_t opus_bitrate_kbps = 256;
    float gain = 1.0f;              // 0.0 - 2.0
    bool muted = false;
};

struct HotkeyBinding {
    uint32_t modifiers = 0; // MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN
    uint32_t vk_code = 0;   // Keyboard VK or VK_XBUTTON1 (0x05) / VK_XBUTTON2 (0x06)
    bool operator==(const HotkeyBinding& o) const {
        return modifiers == o.modifiers && vk_code == o.vk_code;
    }
};

enum class TouchpadGestureType : uint8_t {
    ThreeFingerUp = 1,      // Task View (Win+Tab)
    ThreeFingerDown = 2,    // Show Desktop (Win+D)
    ThreeFingerLeft = 3,    // Prev Virtual Desktop (Win+Ctrl+Left)
    ThreeFingerRight = 4,   // Next Virtual Desktop (Win+Ctrl+Right)
    FourFingerSwitch = 5    // App Switcher (Alt+Tab)
};

enum class PeerConnectionState : uint8_t {
    Disconnected = 0,
    Discovering = 1,
    Handshaking = 2,
    Connected = 3,
    AuthFailed = 4,
    KeyMismatch = 5
};

struct TrustedPeerRecord {
    PeerId peer_id;
    std::string hostname;
    std::vector<uint8_t> identity_public_blob;
    std::string fingerprint;
    std::string trusted_at;
};

struct TelemetrySnapshot {
    double rtt_ms = 0.0;
    double jitter_ms = 0.0;
    double packet_loss_pct = 0.0;
    double audio_jitter_depth_ms = 0.0;
    double audio_e2e_latency_ms = 0.0;
    double tx_kbps = 0.0;
    double rx_kbps = 0.0;
    uint64_t packets_sent = 0;
    uint64_t packets_recv = 0;
    uint64_t packets_lost = 0;
    uint64_t fec_recovered = 0;
};

struct PeerRuntimeInfo {
    PeerId id;
    std::string hostname;
    std::string ip;
    uint16_t realtime_port = kDefaultRealtimePort;
    uint16_t bulk_port = kDefaultBulkPort;
    std::array<uint8_t, 6> mac{};
    bool has_mac = false;
    bool manual = false;
    bool trusted_by_tofu = false;
    std::string identity_fingerprint;
    PeerConnectionState state = PeerConnectionState::Disconnected;
    std::vector<MonitorRect> monitors;
    TelemetrySnapshot telemetry;
};

struct ProcessAudioItem {
    uint32_t pid = 0;
    std::string name;
};

struct AudioDeviceItem {
    std::string id;
    std::string name;
    bool is_default = false;
    bool is_virtual_cable = false;
};

enum class SystemActionType : uint8_t {
    LockWorkstation = 1,
    Sleep = 2,
    Shutdown = 3,
    WakeOnLan = 4,
    SendSAS = 5
};

} // namespace desklink
