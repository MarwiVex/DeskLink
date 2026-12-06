#pragma once

#include "protocol/messages.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace desklink {

class ByteWriter {
public:
    explicit ByteWriter(size_t reserve_bytes = 128) { buf_.reserve(reserve_bytes); }

    void write_u8(uint8_t v);
    void write_u16(uint16_t v);
    void write_u32(uint32_t v);
    void write_u64(uint64_t v);
    void write_i32(int32_t v);
    void write_f32(float v);
    void write_bool(bool v);
    void write_bytes(const void* data, size_t len);
    void write_string(const std::string& s);
    void write_blob(const std::vector<uint8_t>& b);

    const std::vector<uint8_t>& data() const { return buf_; }
    std::vector<uint8_t> take() { return std::move(buf_); }

private:
    std::vector<uint8_t> buf_;
};

class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    bool read_u8(uint8_t& out);
    bool read_u16(uint16_t& out);
    bool read_u32(uint32_t& out);
    bool read_u64(uint64_t& out);
    bool read_i32(int32_t& out);
    bool read_f32(float& out);
    bool read_bool(bool& out);
    bool read_bytes(void* out, size_t len);
    bool read_string(std::string& out, size_t max_len = 65536);
    bool read_blob(std::vector<uint8_t>& out, size_t max_len = 64 * 1024 * 1024);

    size_t remaining() const { return size_ - pos_; }

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    size_t pos_ = 0;
};

MsgType peek_msg_type(const std::vector<uint8_t>& frame, bool& ok);

std::vector<uint8_t> serialize(const DiscoveryBeaconMsg& m);
bool deserialize(const uint8_t* data, size_t len, DiscoveryBeaconMsg& out);

std::vector<uint8_t> serialize(const HandshakeHelloMsg& m);
bool deserialize(const uint8_t* data, size_t len, HandshakeHelloMsg& out);

std::vector<uint8_t> serialize(const HandshakeVerifyMsg& m);
bool deserialize(const uint8_t* data, size_t len, HandshakeVerifyMsg& out);

std::vector<uint8_t> serialize(const HandshakeResultMsg& m);
bool deserialize(const uint8_t* data, size_t len, HandshakeResultMsg& out);

std::vector<uint8_t> serialize(const MouseMoveAbsMsg& m);
bool deserialize(const uint8_t* data, size_t len, MouseMoveAbsMsg& out);

std::vector<uint8_t> serialize(const MouseMoveRelMsg& m);
bool deserialize(const uint8_t* data, size_t len, MouseMoveRelMsg& out);

std::vector<uint8_t> serialize(const MouseButtonMsg& m);
bool deserialize(const uint8_t* data, size_t len, MouseButtonMsg& out);

std::vector<uint8_t> serialize(const MouseWheelMsg& m);
bool deserialize(const uint8_t* data, size_t len, MouseWheelMsg& out);

std::vector<uint8_t> serialize(const KeyEventMsg& m);
bool deserialize(const uint8_t* data, size_t len, KeyEventMsg& out);

std::vector<uint8_t> serialize(const LockKeysStateMsg& m);
bool deserialize(const uint8_t* data, size_t len, LockKeysStateMsg& out);

std::vector<uint8_t> serialize(const TouchpadGestureMsg& m);
bool deserialize(const uint8_t* data, size_t len, TouchpadGestureMsg& out);

std::vector<uint8_t> serialize(const FocusEnterMsg& m);
bool deserialize(const uint8_t* data, size_t len, FocusEnterMsg& out);

std::vector<uint8_t> serialize(const FocusLeaveMsg& m);
bool deserialize(const uint8_t* data, size_t len, FocusLeaveMsg& out);

std::vector<uint8_t> serialize(const AudioFrameMsg& m);
bool deserialize(const uint8_t* data, size_t len, AudioFrameMsg& out);

std::vector<uint8_t> serialize(MsgType type, const PingPongMsg& m);
bool deserialize(const uint8_t* data, size_t len, PingPongMsg& out);

std::vector<uint8_t> serialize(const SystemActionMsg& m);
bool deserialize(const uint8_t* data, size_t len, SystemActionMsg& out);

std::vector<uint8_t> serialize(const TopologyUpdateMsg& m);
bool deserialize(const uint8_t* data, size_t len, TopologyUpdateMsg& out);

std::vector<uint8_t> serialize(const DragDropNotifyMsg& m);
bool deserialize(const uint8_t* data, size_t len, DragDropNotifyMsg& out);

std::vector<uint8_t> serialize(const ClipboardPayloadMsg& m);
bool deserialize(const uint8_t* data, size_t len, ClipboardPayloadMsg& out);

std::vector<uint8_t> serialize(const FileOfferMsg& m);
bool deserialize(const uint8_t* data, size_t len, FileOfferMsg& out);

std::vector<uint8_t> serialize(const FileDecisionMsg& m);
bool deserialize(const uint8_t* data, size_t len, FileDecisionMsg& out);

std::vector<uint8_t> serialize(const FileChunkMsg& m);
bool deserialize(const uint8_t* data, size_t len, FileChunkMsg& out);

std::vector<uint8_t> serialize(const FileCompleteMsg& m);
bool deserialize(const uint8_t* data, size_t len, FileCompleteMsg& out);

} // namespace desklink
