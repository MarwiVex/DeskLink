#include "protocol/serializer.h"

#include <iostream>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    using namespace desklink;

    // 1. DiscoveryBeaconMsg round-trip
    DiscoveryBeaconMsg db;
    db.peer_id = "0123456789abcdef";
    db.hostname = "WORKSTATION-UG";
    db.realtime_port = 24800;
    db.bulk_port = 24802;
    db.has_mac = true;
    db.mac = {0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33};
    db.monitors.push_back({1, "DISPLAY1", 0, 0, 1920, 1080, 96, true});
    db.monitors.push_back({2, "DISPLAY2", 1920, 0, 1280, 800, 96, false});

    const auto db_bytes = serialize(db);
    bool ok = false;
    CHECK(peek_msg_type(db_bytes, ok) == MsgType::DiscoveryBeacon && ok);
    DiscoveryBeaconMsg db_out;
    CHECK(deserialize(db_bytes.data(), db_bytes.size(), db_out));
    CHECK(db_out.peer_id == db.peer_id);
    CHECK(db_out.hostname == db.hostname);
    CHECK(db_out.monitors.size() == 2);
    CHECK(db_out.monitors[1].width == 1280);

    // 2. AudioFrameMsg round-trip
    AudioFrameMsg af;
    af.stream_id = 0;
    af.codec = AudioCodecType::Opus;
    af.seq = 4242;
    af.sample_rate = 48000;
    af.channels = 2;
    af.frame_samples = 240;
    af.timestamp_us = 123456789ULL;
    af.payload = {1, 2, 3, 4, 5, 6, 7, 8};
    const auto af_bytes = serialize(af);
    AudioFrameMsg af_out;
    CHECK(deserialize(af_bytes.data(), af_bytes.size(), af_out));
    CHECK(af_out.seq == 4242 && af_out.payload == af.payload);

    // 3. KeyEventMsg
    KeyEventMsg ke{0x41, 0x1E, true, false};
    const auto ke_bytes = serialize(ke);
    KeyEventMsg ke_out;
    CHECK(deserialize(ke_bytes.data(), ke_bytes.size(), ke_out));
    CHECK(ke_out.vk_code == 0x41 && ke_out.scan_code == 0x1E && ke_out.down);

    // 4. Truncated/corrupt frame rejection
    CHECK(!deserialize(af_bytes.data(), 4, af_out));

    std::cout << "test_protocol PASSED\n";
    return 0;
}
