#include "protocol/serializer.h"

namespace desklink {

namespace {
void write_monitors(ByteWriter& w, const std::vector<MonitorRect>& mons) {
    const uint16_t cnt = static_cast<uint16_t>(mons.size() > 64 ? 64 : mons.size());
    w.write_u16(cnt);
    for (uint16_t i = 0; i < cnt; ++i) {
        const auto& m = mons[i];
        w.write_u32(m.id);
        w.write_string(m.name);
        w.write_i32(m.x);
        w.write_i32(m.y);
        w.write_i32(m.width);
        w.write_i32(m.height);
        w.write_u32(m.dpi);
        w.write_bool(m.primary);
    }
}

bool read_monitors(ByteReader& r, std::vector<MonitorRect>& mons) {
    uint16_t cnt = 0;
    if (!r.read_u16(cnt) || cnt > 64) return false;
    mons.resize(cnt);
    for (uint16_t i = 0; i < cnt; ++i) {
        auto& m = mons[i];
        if (!r.read_u32(m.id) ||
            !r.read_string(m.name, 256) ||
            !r.read_i32(m.x) ||
            !r.read_i32(m.y) ||
            !r.read_i32(m.width) ||
            !r.read_i32(m.height) ||
            !r.read_u32(m.dpi) ||
            !r.read_bool(m.primary)) {
            return false;
        }
    }
    return true;
}

ByteReader start_read(const uint8_t* data, size_t len, MsgType expected, bool& ok) {
    ByteReader r(data, len);
    uint16_t t = 0;
    ok = r.read_u16(t) && static_cast<MsgType>(t) == expected;
    return r;
}
} // namespace

void ByteWriter::write_u8(uint8_t v) { buf_.push_back(v); }

void ByteWriter::write_u16(uint16_t v) {
    const size_t p = buf_.size();
    buf_.resize(p + 2);
    std::memcpy(buf_.data() + p, &v, 2);
}

void ByteWriter::write_u32(uint32_t v) {
    const size_t p = buf_.size();
    buf_.resize(p + 4);
    std::memcpy(buf_.data() + p, &v, 4);
}

void ByteWriter::write_u64(uint64_t v) {
    const size_t p = buf_.size();
    buf_.resize(p + 8);
    std::memcpy(buf_.data() + p, &v, 8);
}

void ByteWriter::write_i32(int32_t v) {
    const size_t p = buf_.size();
    buf_.resize(p + 4);
    std::memcpy(buf_.data() + p, &v, 4);
}

void ByteWriter::write_f32(float v) {
    const size_t p = buf_.size();
    buf_.resize(p + 4);
    std::memcpy(buf_.data() + p, &v, 4);
}

void ByteWriter::write_bool(bool v) { buf_.push_back(v ? 1 : 0); }

void ByteWriter::write_bytes(const void* data, size_t len) {
    if (len == 0) return;
    const auto* p = static_cast<const uint8_t*>(data);
    buf_.insert(buf_.end(), p, p + len);
}

void ByteWriter::write_string(const std::string& s) {
    constexpr size_t kMaxStr = 0xFFFFFFFFULL;
    const size_t clamped = s.size() > kMaxStr ? kMaxStr : s.size();
    const uint32_t len = static_cast<uint32_t>(clamped);
    write_u32(len);
    write_bytes(s.data(), len);
}

void ByteWriter::write_blob(const std::vector<uint8_t>& b) {
    constexpr size_t kMaxBlob = 0xFFFFFFFFULL;
    const size_t clamped = b.size() > kMaxBlob ? kMaxBlob : b.size();
    const uint32_t len = static_cast<uint32_t>(clamped);
    write_u32(len);
    write_bytes(b.data(), len);
}

bool ByteReader::read_u8(uint8_t& out) {
    if (remaining() < 1) return false;
    out = data_[pos_++];
    return true;
}

bool ByteReader::read_u16(uint16_t& out) {
    if (remaining() < 2) return false;
    std::memcpy(&out, data_ + pos_, 2);
    pos_ += 2;
    return true;
}

bool ByteReader::read_u32(uint32_t& out) {
    if (remaining() < 4) return false;
    std::memcpy(&out, data_ + pos_, 4);
    pos_ += 4;
    return true;
}

bool ByteReader::read_u64(uint64_t& out) {
    if (remaining() < 8) return false;
    std::memcpy(&out, data_ + pos_, 8);
    pos_ += 8;
    return true;
}

bool ByteReader::read_i32(int32_t& out) {
    if (remaining() < 4) return false;
    std::memcpy(&out, data_ + pos_, 4);
    pos_ += 4;
    return true;
}

bool ByteReader::read_f32(float& out) {
    if (remaining() < 4) return false;
    std::memcpy(&out, data_ + pos_, 4);
    pos_ += 4;
    return true;
}

bool ByteReader::read_bool(bool& out) {
    uint8_t b = 0;
    if (!read_u8(b)) return false;
    out = (b != 0);
    return true;
}

bool ByteReader::read_bytes(void* out, size_t len) {
    if (remaining() < len) return false;
    if (len > 0) {
        std::memcpy(out, data_ + pos_, len);
        pos_ += len;
    }
    return true;
}

bool ByteReader::read_string(std::string& out, size_t max_len) {
    uint32_t len = 0;
    if (!read_u32(len) || len > max_len || remaining() < len) return false;
    out.assign(reinterpret_cast<const char*>(data_ + pos_), len);
    pos_ += len;
    return true;
}

bool ByteReader::read_blob(std::vector<uint8_t>& out, size_t max_len) {
    uint32_t len = 0;
    if (!read_u32(len) || len > max_len || remaining() < len) return false;
    out.assign(data_ + pos_, data_ + pos_ + len);
    pos_ += len;
    return true;
}

MsgType peek_msg_type(const std::vector<uint8_t>& frame, bool& ok) {
    if (frame.size() < 2) {
        ok = false;
        return MsgType::DiscoveryBeacon;
    }
    uint16_t raw = 0;
    std::memcpy(&raw, frame.data(), 2);
    ok = true;
    return static_cast<MsgType>(raw);
}

std::vector<uint8_t> serialize(const DiscoveryBeaconMsg& m) {
    ByteWriter w(256);
    w.write_u16(static_cast<uint16_t>(MsgType::DiscoveryBeacon));
    w.write_u32(kProtocolMagic);
    w.write_u16(kProtocolVersion);
    w.write_string(m.peer_id);
    w.write_string(m.hostname);
    w.write_u16(m.realtime_port);
    w.write_u16(m.bulk_port);
    w.write_bool(m.has_mac);
    w.write_bytes(m.mac.data(), 6);
    write_monitors(w, m.monitors);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, DiscoveryBeaconMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::DiscoveryBeacon, ok);
    if (!ok) return false;
    uint32_t magic = 0;
    uint16_t ver = 0;
    if (!r.read_u32(magic) || magic != kProtocolMagic) return false;
    if (!r.read_u16(ver) || ver != kProtocolVersion) return false;
    return r.read_string(out.peer_id, 64) &&
           r.read_string(out.hostname, 256) &&
           r.read_u16(out.realtime_port) &&
           r.read_u16(out.bulk_port) &&
           r.read_bool(out.has_mac) &&
           r.read_bytes(out.mac.data(), 6) &&
           read_monitors(r, out.monitors) &&
           r.remaining() == 0;
}

std::vector<uint8_t> serialize(const HandshakeHelloMsg& m) {
    ByteWriter w(512);
    w.write_u16(static_cast<uint16_t>(MsgType::HandshakeHello));
    w.write_u32(kProtocolMagic);
    w.write_u16(kProtocolVersion);
    w.write_string(m.peer_id);
    w.write_string(m.hostname);
    w.write_u16(m.realtime_port);
    w.write_u16(m.bulk_port);
    w.write_bool(m.has_mac);
    w.write_bytes(m.mac.data(), 6);
    w.write_blob(m.ecdh_public_blob);
    w.write_blob(m.identity_public_blob);
    write_monitors(w, m.monitors);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, HandshakeHelloMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::HandshakeHello, ok);
    if (!ok) return false;
    uint32_t magic = 0;
    uint16_t ver = 0;
    if (!r.read_u32(magic) || magic != kProtocolMagic) return false;
    if (!r.read_u16(ver) || ver != kProtocolVersion) return false;
    return r.read_string(out.peer_id, 64) &&
           r.read_string(out.hostname, 256) &&
           r.read_u16(out.realtime_port) &&
           r.read_u16(out.bulk_port) &&
           r.read_bool(out.has_mac) &&
           r.read_bytes(out.mac.data(), 6) &&
           r.read_blob(out.ecdh_public_blob, 4096) &&
           r.read_blob(out.identity_public_blob, 4096) &&
           read_monitors(r, out.monitors) &&
           r.remaining() == 0;
}

std::vector<uint8_t> serialize(const HandshakeVerifyMsg& m) {
    ByteWriter w(256);
    w.write_u16(static_cast<uint16_t>(MsgType::HandshakeVerify));
    w.write_string(m.peer_id);
    w.write_bool(m.has_pin_proof);
    w.write_bytes(m.pin_proof.data(), 32);
    w.write_blob(m.ecdsa_signature);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, HandshakeVerifyMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::HandshakeVerify, ok);
    if (!ok) return false;
    return r.read_string(out.peer_id, 64) &&
           r.read_bool(out.has_pin_proof) &&
           r.read_bytes(out.pin_proof.data(), 32) &&
           r.read_blob(out.ecdsa_signature, 2048) &&
           r.remaining() == 0;
}

std::vector<uint8_t> serialize(const HandshakeResultMsg& m) {
    ByteWriter w(64);
    w.write_u16(static_cast<uint16_t>(MsgType::HandshakeResult));
    w.write_bool(m.accepted);
    w.write_bool(m.key_mismatch);
    w.write_string(m.reason);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, HandshakeResultMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::HandshakeResult, ok);
    if (!ok) return false;
    return r.read_bool(out.accepted) && r.read_bool(out.key_mismatch) &&
           r.read_string(out.reason, 512) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const MouseMoveAbsMsg& m) {
    ByteWriter w(36);
    w.write_u16(static_cast<uint16_t>(MsgType::MouseMoveAbs));
    w.write_u32(m.seq);
    w.write_f32(m.norm_x);
    w.write_f32(m.norm_y);
    w.write_i32(m.target_x);
    w.write_i32(m.target_y);
    w.write_bool(m.has_pixel_coords);
    w.write_u64(m.timestamp_us);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, MouseMoveAbsMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::MouseMoveAbs, ok);
    return ok && r.read_u32(out.seq) && r.read_f32(out.norm_x) && r.read_f32(out.norm_y) &&
           r.read_i32(out.target_x) && r.read_i32(out.target_y) &&
           r.read_bool(out.has_pixel_coords) && r.read_u64(out.timestamp_us) &&
           r.remaining() == 0;
}

std::vector<uint8_t> serialize(const MouseMoveRelMsg& m) {
    ByteWriter w(24);
    w.write_u16(static_cast<uint16_t>(MsgType::MouseMoveRel));
    w.write_u32(m.seq);
    w.write_i32(m.dx);
    w.write_i32(m.dy);
    w.write_u64(m.timestamp_us);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, MouseMoveRelMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::MouseMoveRel, ok);
    return ok && r.read_u32(out.seq) && r.read_i32(out.dx) && r.read_i32(out.dy) &&
           r.read_u64(out.timestamp_us) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const MouseButtonMsg& m) {
    ByteWriter w(16);
    w.write_u16(static_cast<uint16_t>(MsgType::MouseButton));
    w.write_u8(m.button);
    w.write_bool(m.down);
    w.write_i32(m.x);
    w.write_i32(m.y);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, MouseButtonMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::MouseButton, ok);
    return ok && r.read_u8(out.button) && out.button >= 1 && out.button <= 5 &&
           r.read_bool(out.down) && r.read_i32(out.x) && r.read_i32(out.y) &&
           r.remaining() == 0;
}

std::vector<uint8_t> serialize(const MouseWheelMsg& m) {
    ByteWriter w(12);
    w.write_u16(static_cast<uint16_t>(MsgType::MouseWheel));
    w.write_bool(m.horizontal);
    w.write_i32(m.delta);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, MouseWheelMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::MouseWheel, ok);
    return ok && r.read_bool(out.horizontal) && r.read_i32(out.delta) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const KeyEventMsg& m) {
    ByteWriter w(16);
    w.write_u16(static_cast<uint16_t>(MsgType::KeyEvent));
    w.write_u16(m.vk_code);
    w.write_u16(m.scan_code);
    w.write_bool(m.down);
    w.write_bool(m.extended);
    w.write_u32(m.unicode_char);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, KeyEventMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::KeyEvent, ok);
    if (!ok || !r.read_u16(out.vk_code) || !r.read_u16(out.scan_code) ||
        !r.read_bool(out.down) || !r.read_bool(out.extended)) {
        return false;
    }
    out.unicode_char = 0;
    if (r.remaining() == 4) {
        return r.read_u32(out.unicode_char);
    }
    return r.remaining() == 0;
}

std::vector<uint8_t> serialize(const LockKeysStateMsg& m) {
    ByteWriter w(8);
    w.write_u16(static_cast<uint16_t>(MsgType::LockKeysState));
    w.write_bool(m.caps_lock);
    w.write_bool(m.num_lock);
    w.write_bool(m.scroll_lock);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, LockKeysStateMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::LockKeysState, ok);
    return ok && r.read_bool(out.caps_lock) && r.read_bool(out.num_lock) &&
           r.read_bool(out.scroll_lock) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const TouchpadGestureMsg& m) {
    ByteWriter w(4);
    w.write_u16(static_cast<uint16_t>(MsgType::TouchpadGesture));
    w.write_u8(static_cast<uint8_t>(m.gesture));
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, TouchpadGestureMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::TouchpadGesture, ok);
    uint8_t g = 0;
    if (!ok || !r.read_u8(g) || r.remaining() != 0) return false;
    if (g < static_cast<uint8_t>(TouchpadGestureType::ThreeFingerUp) ||
        g > static_cast<uint8_t>(TouchpadGestureType::FourFingerSwitch)) {
        return false;
    }
    out.gesture = static_cast<TouchpadGestureType>(g);
    return true;
}

std::vector<uint8_t> serialize(const FocusEnterMsg& m) {
    ByteWriter w(20);
    w.write_u16(static_cast<uint16_t>(MsgType::FocusEnter));
    w.write_i32(m.entry_x);
    w.write_i32(m.entry_y);
    w.write_bool(m.relative_mode);
    w.write_bool(m.locks.caps_lock);
    w.write_bool(m.locks.num_lock);
    w.write_bool(m.locks.scroll_lock);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, FocusEnterMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::FocusEnter, ok);
    return ok && r.read_i32(out.entry_x) && r.read_i32(out.entry_y) &&
           r.read_bool(out.relative_mode) &&
           r.read_bool(out.locks.caps_lock) && r.read_bool(out.locks.num_lock) &&
           r.read_bool(out.locks.scroll_lock) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const FocusLeaveMsg& m) {
    ByteWriter w(4);
    w.write_u16(static_cast<uint16_t>(MsgType::FocusLeave));
    w.write_bool(m.hide_cursor);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, FocusLeaveMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::FocusLeave, ok);
    return ok && r.read_bool(out.hide_cursor) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const AudioFrameMsg& m) {
    ByteWriter w(32 + m.payload.size());
    w.write_u16(static_cast<uint16_t>(MsgType::AudioFrame));
    w.write_u8(m.stream_id);
    w.write_u8(static_cast<uint8_t>(m.codec));
    w.write_u32(m.seq);
    w.write_u32(m.sample_rate);
    w.write_u8(m.channels);
    w.write_u16(m.frame_samples);
    w.write_u64(m.timestamp_us);
    w.write_blob(m.payload);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, AudioFrameMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::AudioFrame, ok);
    if (!ok) return false;
    uint8_t codec_u8 = 0;
    if (!r.read_u8(out.stream_id) ||
        !r.read_u8(codec_u8) ||
        !r.read_u32(out.seq) ||
        !r.read_u32(out.sample_rate) ||
        !r.read_u8(out.channels) ||
        !r.read_u16(out.frame_samples) ||
        !r.read_u64(out.timestamp_us) ||
        !r.read_blob(out.payload, 65536) ||
        r.remaining() != 0) {
        return false;
    }
    if (codec_u8 > static_cast<uint8_t>(AudioCodecType::PCM24)) return false;
    if (out.channels < 1 || out.channels > 2) return false;
    if (out.sample_rate < 8000 || out.sample_rate > 192000) return false;
    if (out.frame_samples < 1 || out.frame_samples > 4096) return false;
    out.codec = static_cast<AudioCodecType>(codec_u8);
    return true;
}

std::vector<uint8_t> serialize(MsgType type, const PingPongMsg& m) {
    ByteWriter w(24);
    w.write_u16(static_cast<uint16_t>(type));
    w.write_u32(m.ping_id);
    w.write_u64(m.t_origin_us);
    w.write_u64(m.t_remote_rx_us);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, PingPongMsg& out) {
    if (len < 2) return false;
    uint16_t raw = 0;
    std::memcpy(&raw, data, 2);
    const auto t = static_cast<MsgType>(raw);
    if (t != MsgType::Ping && t != MsgType::Pong) return false;
    ByteReader r(data + 2, len - 2);
    return r.read_u32(out.ping_id) && r.read_u64(out.t_origin_us) &&
           r.read_u64(out.t_remote_rx_us) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const SystemActionMsg& m) {
    ByteWriter w(4);
    w.write_u16(static_cast<uint16_t>(MsgType::SystemAction));
    w.write_u8(static_cast<uint8_t>(m.action));
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, SystemActionMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::SystemAction, ok);
    uint8_t raw = 0;
    if (!ok || !r.read_u8(raw) || r.remaining() != 0) return false;
    if (raw < static_cast<uint8_t>(SystemActionType::LockWorkstation) ||
        raw > static_cast<uint8_t>(SystemActionType::SendSAS)) {
        return false;
    }
    out.action = static_cast<SystemActionType>(raw);
    return true;
}

std::vector<uint8_t> serialize(const TopologyUpdateMsg& m) {
    ByteWriter w(512);
    w.write_u16(static_cast<uint16_t>(MsgType::TopologyUpdate));
    w.write_string(m.peer_id);
    write_monitors(w, m.monitors);
    const uint16_t lcnt = static_cast<uint16_t>(m.layouts.size() > 64 ? 64 : m.layouts.size());
    w.write_u16(lcnt);
    for (uint16_t i = 0; i < lcnt; ++i) {
        const auto& pl = m.layouts[i];
        w.write_string(pl.peer_id);
        w.write_string(pl.hostname);
        w.write_f32(pl.canvas_x);
        w.write_f32(pl.canvas_y);
        w.write_f32(pl.sensitivity);
        write_monitors(w, pl.monitors);
    }
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, TopologyUpdateMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::TopologyUpdate, ok);
    if (!ok || !r.read_string(out.peer_id, 64) || !read_monitors(r, out.monitors)) return false;
    if (r.remaining() != 0) {
        uint16_t lcnt = 0;
        if (!r.read_u16(lcnt) || lcnt > 64) return false;
        out.layouts.resize(lcnt);
        for (uint16_t i = 0; i < lcnt; ++i) {
            auto& pl = out.layouts[i];
            if (!r.read_string(pl.peer_id, 64) ||
                !r.read_string(pl.hostname, 256) ||
                !r.read_f32(pl.canvas_x) ||
                !r.read_f32(pl.canvas_y) ||
                !r.read_f32(pl.sensitivity) ||
                !read_monitors(r, pl.monitors)) {
                return false;
            }
        }
    }
    return r.remaining() == 0;
}

std::vector<uint8_t> serialize(const DragDropNotifyMsg& m) {
    ByteWriter w(128);
    w.write_u16(static_cast<uint16_t>(MsgType::DragDropNotify));
    w.write_bool(m.active);
    const size_t safe_cnt = m.file_names.size() > 4096 ? 4096 : m.file_names.size();
    w.write_u32(static_cast<uint32_t>(safe_cnt));
    for (size_t i = 0; i < safe_cnt; ++i) w.write_string(m.file_names[i]);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, DragDropNotifyMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::DragDropNotify, ok);
    if (!ok || !r.read_bool(out.active)) return false;
    uint32_t cnt = 0;
    if (!r.read_u32(cnt) || cnt > 4096) return false;
    out.file_names.resize(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        if (!r.read_string(out.file_names[i], 4096)) return false;
    }
    return r.remaining() == 0;
}

std::vector<uint8_t> serialize(const ClipboardPayloadMsg& m) {
    ByteWriter w(64 + m.data.size() + m.plain_text_utf8.size());
    w.write_u16(static_cast<uint16_t>(MsgType::ClipboardPayload));
    w.write_u64(m.hash_prefix);
    w.write_u8(static_cast<uint8_t>(m.format));
    w.write_blob(m.data);
    const size_t safe_cnt = m.file_names.size() > 4096 ? 4096 : m.file_names.size();
    w.write_u32(static_cast<uint32_t>(safe_cnt));
    for (size_t i = 0; i < safe_cnt; ++i) w.write_string(m.file_names[i]);
    if (!m.plain_text_utf8.empty()) {
        w.write_u8(1);
        w.write_string(m.plain_text_utf8);
    }
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, ClipboardPayloadMsg& out) {
    out.plain_text_utf8.clear();
    bool ok = false;
    auto r = start_read(data, len, MsgType::ClipboardPayload, ok);
    if (!ok) return false;
    uint8_t fmt = 0;
    if (!r.read_u64(out.hash_prefix) || !r.read_u8(fmt) ||
        !r.read_blob(out.data, 64 * 1024 * 1024)) {
        return false;
    }
    if (fmt < static_cast<uint8_t>(ClipboardFormatType::TextUtf8) ||
        fmt > static_cast<uint8_t>(ClipboardFormatType::PngImage)) {
        return false;
    }
    out.format = static_cast<ClipboardFormatType>(fmt);
    uint32_t cnt = 0;
    if (!r.read_u32(cnt) || cnt > 4096) return false;
    out.file_names.resize(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        if (!r.read_string(out.file_names[i], 4096)) return false;
    }
    if (r.remaining() > 0) {
        uint8_t has_plain = 0;
        if (!r.read_u8(has_plain)) return false;
        if (has_plain == 1) {
            if (!r.read_string(out.plain_text_utf8, 16 * 1024 * 1024)) return false;
        } else if (has_plain != 0) {
            return false;
        }
    }
    return r.remaining() == 0;
}

std::vector<uint8_t> serialize(const FileOfferMsg& m) {
    ByteWriter w(128);
    w.write_u16(static_cast<uint16_t>(MsgType::FileOffer));
    w.write_u64(m.transfer_id);
    w.write_string(m.filename);
    w.write_u64(m.total_bytes);
    w.write_bool(m.is_drag_drop);
    w.write_bytes(m.sha256.data(), 32);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, FileOfferMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::FileOffer, ok);
    return ok && r.read_u64(out.transfer_id) && r.read_string(out.filename, 1024) &&
           r.read_u64(out.total_bytes) && r.read_bool(out.is_drag_drop) &&
           r.read_bytes(out.sha256.data(), 32) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const FileDecisionMsg& m) {
    ByteWriter w(16);
    w.write_u16(static_cast<uint16_t>(MsgType::FileDecision));
    w.write_u64(m.transfer_id);
    w.write_bool(m.accepted);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, FileDecisionMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::FileDecision, ok);
    return ok && r.read_u64(out.transfer_id) && r.read_bool(out.accepted) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const FileChunkMsg& m) {
    ByteWriter w(24 + m.data.size());
    w.write_u16(static_cast<uint16_t>(MsgType::FileChunk));
    w.write_u64(m.transfer_id);
    w.write_u64(m.offset);
    w.write_blob(m.data);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, FileChunkMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::FileChunk, ok);
    return ok && r.read_u64(out.transfer_id) && r.read_u64(out.offset) &&
           r.read_blob(out.data, 16 * 1024 * 1024) && r.remaining() == 0;
}

std::vector<uint8_t> serialize(const FileCompleteMsg& m) {
    ByteWriter w(16);
    w.write_u16(static_cast<uint16_t>(MsgType::FileComplete));
    w.write_u64(m.transfer_id);
    w.write_bool(m.ok);
    return w.take();
}

bool deserialize(const uint8_t* data, size_t len, FileCompleteMsg& out) {
    bool ok = false;
    auto r = start_read(data, len, MsgType::FileComplete, ok);
    return ok && r.read_u64(out.transfer_id) && r.read_bool(out.ok) && r.remaining() == 0;
}

} // namespace desklink
