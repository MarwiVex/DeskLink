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

    // 2. HandshakeHelloMsg + HandshakeVerifyMsg + HandshakeResultMsg v2 TOFU fields
    HandshakeHelloMsg hh;
    hh.peer_id = "peer_v2_a";
    hh.hostname = "PC-A";
    hh.ecdh_public_blob = {1, 2, 3, 4};
    hh.identity_public_blob = {5, 6, 7, 8, 9};
    hh.monitors.push_back({1, "D1", 0, 0, 1920, 1080, 96, true});
    const auto hh_bytes = serialize(hh);
    HandshakeHelloMsg hh_out;
    CHECK(deserialize(hh_bytes.data(), hh_bytes.size(), hh_out));
    CHECK(hh_out.identity_public_blob == hh.identity_public_blob);

    HandshakeVerifyMsg hv;
    hv.peer_id = "peer_v2_a";
    hv.has_pin_proof = false;
    hv.ecdsa_signature = {0xDE, 0xAD, 0xBE, 0xEF};
    const auto hv_bytes = serialize(hv);
    HandshakeVerifyMsg hv_out;
    CHECK(deserialize(hv_bytes.data(), hv_bytes.size(), hv_out));
    CHECK(!hv_out.has_pin_proof && hv_out.ecdsa_signature == hv.ecdsa_signature);

    HandshakeResultMsg hr{false, true, "Key mismatch"};
    const auto hr_bytes = serialize(hr);
    HandshakeResultMsg hr_out;
    CHECK(deserialize(hr_bytes.data(), hr_bytes.size(), hr_out));
    CHECK(!hr_out.accepted && hr_out.key_mismatch);

    // 3. MouseMoveAbsMsg with explicit pixel flag + TouchpadGestureMsg
    MouseMoveAbsMsg mm{88, 0.25f, 0.75f, 480, 810, true, 99999ULL};
    const auto mm_bytes = serialize(mm);
    MouseMoveAbsMsg mm_out;
    CHECK(deserialize(mm_bytes.data(), mm_bytes.size(), mm_out));
    CHECK(mm_out.has_pixel_coords && mm_out.target_x == 480 && mm_out.target_y == 810);

    TouchpadGestureMsg tg{TouchpadGestureType::ThreeFingerRight};
    const auto tg_bytes = serialize(tg);
    CHECK(peek_msg_type(tg_bytes, ok) == MsgType::TouchpadGesture && ok);
    TouchpadGestureMsg tg_out;
    CHECK(deserialize(tg_bytes.data(), tg_bytes.size(), tg_out));
    CHECK(tg_out.gesture == TouchpadGestureType::ThreeFingerRight);

    // 4. AudioFrameMsg PCM24 + Clipboard PngImage round-trip
    AudioFrameMsg af;
    af.stream_id = 0;
    af.codec = AudioCodecType::PCM24;
    af.seq = 4242;
    af.sample_rate = 96000;
    af.channels = 2;
    af.frame_samples = 480;
    af.timestamp_us = 123456789ULL;
    af.payload = {1, 2, 3, 4, 5, 6};
    const auto af_bytes = serialize(af);
    AudioFrameMsg af_out;
    CHECK(deserialize(af_bytes.data(), af_bytes.size(), af_out));
    CHECK(af_out.codec == AudioCodecType::PCM24 && af_out.sample_rate == 96000);

    ClipboardPayloadMsg cp;
    cp.hash_prefix = 0xCAFE;
    cp.format = ClipboardFormatType::PngImage;
    cp.data = {0x89, 'P', 'N', 'G'};
    const auto cp_bytes = serialize(cp);
    ClipboardPayloadMsg cp_out;
    CHECK(deserialize(cp_bytes.data(), cp_bytes.size(), cp_out));
    CHECK(cp_out.format == ClipboardFormatType::PngImage && cp_out.data == cp.data && cp_out.plain_text_utf8.empty());

    ClipboardPayloadMsg cp_html;
    cp_html.hash_prefix = 0xBEEF;
    cp_html.format = ClipboardFormatType::Html;
    const std::string html_str = "<b>Hola mundo</b>";
    cp_html.data.assign(html_str.begin(), html_str.end());
    cp_html.plain_text_utf8 = "Hola mundo";
    const auto cp_html_bytes = serialize(cp_html);
    ClipboardPayloadMsg cp_html_out;
    CHECK(deserialize(cp_html_bytes.data(), cp_html_bytes.size(), cp_html_out));
    CHECK(cp_html_out.format == ClipboardFormatType::Html);
    CHECK(cp_html_out.data == cp_html.data);
    CHECK(cp_html_out.plain_text_utf8 == "Hola mundo");

    // 5. KeyEventMsg Unicode (VK_PACKET), trailing bytes, and invalid enum rejection
    KeyEventMsg ke_uni{0xE7 /* VK_PACKET */, 0, true, false, 0x00F1 /* 'ñ' */};
    const auto ke_uni_bytes = serialize(ke_uni);
    KeyEventMsg ke_uni_out;
    CHECK(deserialize(ke_uni_bytes.data(), ke_uni_bytes.size(), ke_uni_out));
    CHECK(ke_uni_out.vk_code == 0xE7 && ke_uni_out.unicode_char == 0x00F1);

    // Trailing garbage rejected
    auto bad_trailing = ke_uni_bytes;
    bad_trailing.push_back(0xFF);
    CHECK(!deserialize(bad_trailing.data(), bad_trailing.size(), ke_uni_out));

    // Invalid AudioCodecType enum rejected
    auto bad_audio = af_bytes;
    bad_audio[3] = 99;
    CHECK(!deserialize(bad_audio.data(), bad_audio.size(), af_out));

    // 6. Truncated/corrupt frame rejection
    CHECK(!deserialize(af_bytes.data(), 4, af_out));

    std::cout << "test_protocol PASSED\n";
    return 0;
}
