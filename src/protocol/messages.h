#pragma once

#include "common/types.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace desklink {

enum class MsgType : uint16_t {
    // Discovery (UDP Broadcast, unencrypted public beacon)
    DiscoveryBeacon = 0x0001,

    // Handshake (TCP Control, plaintext pre-session)
    HandshakeHello  = 0x0010,
    HandshakeVerify = 0x0011,
    HandshakeResult = 0x0012,

    // Realtime UDP (AES-256-GCM encrypted)
    MouseMoveAbs    = 0x0100,
    MouseMoveRel    = 0x0101,
    AudioFrame      = 0x0110,
    Ping            = 0x0120,
    Pong            = 0x0121,

    // Reliable Control TCP (AES-256-GCM encrypted)
    MouseButton     = 0x0200,
    MouseWheel      = 0x0201,
    KeyEvent        = 0x0202,
    LockKeysState   = 0x0203,
    TouchpadGesture = 0x0204,
    FocusEnter      = 0x0210,
    FocusLeave      = 0x0211,
    SystemAction    = 0x0220,
    TopologyUpdate  = 0x0230,
    DragDropNotify  = 0x0240,

    // Bulk TCP (AES-256-GCM encrypted)
    ClipboardPayload = 0x0300,
    FileOffer        = 0x0310,
    FileDecision     = 0x0311,
    FileChunk        = 0x0312,
    FileComplete     = 0x0313
};

struct DiscoveryBeaconMsg {
    PeerId peer_id;
    std::string hostname;
    uint16_t realtime_port = kDefaultRealtimePort;
    uint16_t bulk_port = kDefaultBulkPort;
    std::array<uint8_t, 6> mac{};
    bool has_mac = false;
    std::vector<MonitorRect> monitors;
};

struct HandshakeHelloMsg {
    PeerId peer_id;
    std::string hostname;
    uint16_t realtime_port = kDefaultRealtimePort;
    uint16_t bulk_port = kDefaultBulkPort;
    std::array<uint8_t, 6> mac{};
    bool has_mac = false;
    std::vector<uint8_t> ecdh_public_blob;
    std::vector<uint8_t> identity_public_blob;
    std::vector<MonitorRect> monitors;
};

struct HandshakeVerifyMsg {
    PeerId peer_id;
    bool has_pin_proof = true;
    std::array<uint8_t, 32> pin_proof{};
    std::vector<uint8_t> ecdsa_signature;
};

struct HandshakeResultMsg {
    bool accepted = false;
    bool key_mismatch = false;
    std::string reason;
};

struct MouseMoveAbsMsg {
    uint32_t seq = 0;
    float norm_x = 0.0f;
    float norm_y = 0.0f;
    int32_t target_x = 0;
    int32_t target_y = 0;
    bool has_pixel_coords = false;
    uint64_t timestamp_us = 0;
};

struct MouseMoveRelMsg {
    uint32_t seq = 0;
    int32_t dx = 0;
    int32_t dy = 0;
    uint64_t timestamp_us = 0;
};

struct MouseButtonMsg {
    uint8_t button = 0; // 1=Left, 2=Right, 3=Middle, 4=X1, 5=X2
    bool down = false;
    int32_t x = 0;
    int32_t y = 0;
};

struct MouseWheelMsg {
    bool horizontal = false;
    int32_t delta = 0; // High-resolution wheel delta (sub-120 supported)
};

struct KeyEventMsg {
    uint16_t vk_code = 0;
    uint16_t scan_code = 0;
    bool down = false;
    bool extended = false;
    uint32_t unicode_char = 0; // Set when vk_code == VK_PACKET (IME / Unicode)
};

struct LockKeysStateMsg {
    bool caps_lock = false;
    bool num_lock = false;
    bool scroll_lock = false;
};

struct TouchpadGestureMsg {
    TouchpadGestureType gesture = TouchpadGestureType::ThreeFingerUp;
};

struct FocusEnterMsg {
    int32_t entry_x = 0;
    int32_t entry_y = 0;
    bool relative_mode = false;
    LockKeysStateMsg locks;
};

struct FocusLeaveMsg {
    bool hide_cursor = true;
};

constexpr uint8_t kAudioStreamFlagDtxEnd = 0x80;
constexpr uint8_t kAudioStreamIdMask = 0x7F;

struct AudioFrameMsg {
    uint8_t stream_id = 0; // Low 7 bits: 0 = system/app audio, 1 = microphone; bit 7 (0x80) = DTX/EOS tail
    AudioCodecType codec = AudioCodecType::Opus;
    uint32_t seq = 0;
    uint32_t sample_rate = 48000;
    uint8_t channels = 2;
    uint16_t frame_samples = 480;
    uint64_t timestamp_us = 0;
    std::vector<uint8_t> payload;
};

struct PingPongMsg {
    uint32_t ping_id = 0;
    uint64_t t_origin_us = 0;
    uint64_t t_remote_rx_us = 0;
};

struct SystemActionMsg {
    SystemActionType action = SystemActionType::LockWorkstation;
};

struct TopologyUpdateMsg {
    PeerId peer_id;
    std::vector<MonitorRect> monitors;
    std::vector<PeerLayout> layouts;
};

struct DragDropNotifyMsg {
    bool active = false;
    std::vector<std::string> file_names;
};

enum class ClipboardFormatType : uint8_t {
    TextUtf8 = 1,
    Html = 2,
    Rtf = 3,
    DibImage = 4,
    FileDropTrigger = 5,
    PngImage = 6
};

struct ClipboardPayloadMsg {
    uint64_t hash_prefix = 0;
    ClipboardFormatType format = ClipboardFormatType::TextUtf8;
    std::vector<uint8_t> data;
    std::vector<std::string> file_names;
    std::string plain_text_utf8;
};

struct FileOfferMsg {
    uint64_t transfer_id = 0;
    std::string filename;
    uint64_t total_bytes = 0;
    bool is_drag_drop = false;
    std::array<uint8_t, 32> sha256{};
};

struct FileDecisionMsg {
    uint64_t transfer_id = 0;
    bool accepted = false;
};

struct FileChunkMsg {
    uint64_t transfer_id = 0;
    uint64_t offset = 0;
    std::vector<uint8_t> data;
};

struct FileCompleteMsg {
    uint64_t transfer_id = 0;
    bool ok = true;
};

} // namespace desklink
