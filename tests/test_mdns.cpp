#include "network/mdns.h"

#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

namespace {
void push_be16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
}

void push_be32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
}

void push_dns_name(std::vector<uint8_t>& buf, const std::string& fqdn) {
    std::istringstream iss(fqdn);
    std::string label;
    while (std::getline(iss, label, '.')) {
        if (label.empty()) continue;
        buf.push_back(static_cast<uint8_t>(label.size()));
        buf.insert(buf.end(), label.begin(), label.end());
    }
    buf.push_back(0);
}

void append_unrelated_http_records(std::vector<uint8_t>& pkt) {
    // Increase ANCOUNT by 4 (PTR + SRV + TXT + A)
    const uint16_t old_an = static_cast<uint16_t>((static_cast<uint16_t>(pkt[6]) << 8) | pkt[7]);
    const uint16_t new_an = static_cast<uint16_t>(old_an + 4);
    pkt[6] = static_cast<uint8_t>((new_an >> 8) & 0xFF);
    pkt[7] = static_cast<uint8_t>(new_an & 0xFF);

    const std::string svc = "_http._tcp.local";
    const std::string inst = "Printer._http._tcp.local";
    const std::string host = "printer.local";

    // PTR
    push_dns_name(pkt, svc);
    push_be16(pkt, 12);
    push_be16(pkt, 1);
    push_be32(pkt, 120);
    std::vector<uint8_t> ptr_rdata;
    push_dns_name(ptr_rdata, inst);
    push_be16(pkt, static_cast<uint16_t>(ptr_rdata.size()));
    pkt.insert(pkt.end(), ptr_rdata.begin(), ptr_rdata.end());

    // SRV -> printer.local:80
    push_dns_name(pkt, inst);
    push_be16(pkt, 33);
    push_be16(pkt, 1);
    push_be32(pkt, 120);
    std::vector<uint8_t> srv_rdata;
    push_be16(srv_rdata, 0);
    push_be16(srv_rdata, 0);
    push_be16(srv_rdata, 80);
    push_dns_name(srv_rdata, host);
    push_be16(pkt, static_cast<uint16_t>(srv_rdata.size()));
    pkt.insert(pkt.end(), srv_rdata.begin(), srv_rdata.end());

    // TXT -> path=/index.html
    push_dns_name(pkt, inst);
    push_be16(pkt, 16);
    push_be16(pkt, 1);
    push_be32(pkt, 120);
    const std::string txt_kv = "path=/index.html";
    push_be16(pkt, static_cast<uint16_t>(1 + txt_kv.size()));
    pkt.push_back(static_cast<uint8_t>(txt_kv.size()));
    pkt.insert(pkt.end(), txt_kv.begin(), txt_kv.end());

    // A -> 10.0.0.99
    push_dns_name(pkt, host);
    push_be16(pkt, 1);
    push_be16(pkt, 1);
    push_be32(pkt, 120);
    push_be16(pkt, 4);
    pkt.push_back(10);
    pkt.push_back(0);
    pkt.push_back(0);
    pkt.push_back(99);
}
} // namespace

int main() {
    using namespace desklink;

    // 1. Build & parse PTR query for _desklink._udp.local
    const auto q = MdnsService::build_query_packet();
    CHECK(q.size() > 12);
    std::vector<MdnsPeerRecord> parsed;
    bool is_query = false;
    CHECK(MdnsService::parse_packet(q.data(), q.size(), parsed, is_query));
    CHECK(is_query);
    CHECK(parsed.empty());

    // 2. Build & parse announce packet (PTR + SRV + TXT + A + AAAA)
    MdnsPeerRecord rec;
    rec.peer_id = "0123456789abcdef";
    rec.hostname = "WORKSTATION-UG";
    rec.realtime_port = 24800;
    rec.bulk_port = 24802;

    const auto ann = MdnsService::build_announce_packet(rec, {"192.168.3.32"}, {"fe80::1"});
    CHECK(ann.size() > 32);

    parsed.clear();
    is_query = false;
    CHECK(MdnsService::parse_packet(ann.data(), ann.size(), parsed, is_query));
    CHECK(!is_query);
    CHECK(parsed.size() == 1);
    CHECK(parsed[0].peer_id == rec.peer_id);
    CHECK(parsed[0].hostname == rec.hostname);
    CHECK(parsed[0].realtime_port == 24800);
    CHECK(parsed[0].bulk_port == 24802);
    CHECK(!parsed[0].ip.empty());

    // 3. Unrelated service SRV/TXT/A records in the same packet must NOT clobber _desklink._udp.local
    std::vector<uint8_t> mixed_pkt = MdnsService::build_announce_packet(rec, {"192.168.3.32"}, {});
    append_unrelated_http_records(mixed_pkt);
    parsed.clear();
    is_query = false;
    CHECK(MdnsService::parse_packet(mixed_pkt.data(), mixed_pkt.size(), parsed, is_query));
    CHECK(!is_query);
    CHECK(parsed.size() == 1);
    CHECK(parsed[0].peer_id == rec.peer_id);
    CHECK(parsed[0].hostname == rec.hostname);
    CHECK(parsed[0].realtime_port == 24800);
    CHECK(parsed[0].bulk_port == 24802);
    CHECK(parsed[0].ip == "192.168.3.32");

    // 4. Packet containing only unrelated LAN mDNS service produces 0 DeskLink records
    std::vector<uint8_t> only_other(12, 0);
    only_other[2] = 0x84; // Response, Authoritative
    append_unrelated_http_records(only_other);
    parsed.clear();
    is_query = false;
    CHECK(MdnsService::parse_packet(only_other.data(), only_other.size(), parsed, is_query));
    CHECK(!is_query);
    CHECK(parsed.empty());

    std::cout << "test_mdns PASSED\n";
    return 0;
}
