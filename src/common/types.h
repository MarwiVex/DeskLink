#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace desklink {

constexpr uint32_t kProtocolMagic = 0x444C4B31; // "DLK1"
constexpr uint16_t kProtocolVersion = 1;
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

enum class NetworkPreset : uint8_t {
    EthernetUltraLow = 0,
    WiFiResilient = 1,
    MixedLAN = 2
};

enum class AudioCodecType : uint8_t {
    PCM16 = 0,
    Opus = 1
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
    uint32_t frame_ms = 5;          // 2.5 (represented as 2 or 3? let's store x10 or float, or 5/10/20 + 2.5 via frame_us)
    uint32_t frame_us = 5000;       // 2500, 5000, 10000, 20000
    uint32_t opus_bitrate_kbps = 128;
    float gain = 1.0f;              // 0.0 - 2.0
    bool muted = false;
};

struct HotkeyBinding {
    uint32_t modifiers = 0; // MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN
    uint32_t vk_code = 0;
};

enum class PeerConnectionState : uint8_t {
    Disconnected = 0,
    Discovering = 1,
    Handshaking = 2,
    Connected = 3,
    AuthFailed = 4
};

struct TelemetrySnapshot {
    double rtt_ms = 0.0;
    double jitter_ms = 0.0;
    double packet_loss_pct = 0.0;
    double audio_jitter_depth_ms = 0.0;
    double tx_kbps = 0.0;
    double rx_kbps = 0.0;
    uint64_t packets_sent = 0;
    uint64_t packets_recv = 0;
    uint64_t packets_lost = 0;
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
