#include "network/mdns.h"

#include <iostream>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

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

    std::cout << "test_mdns PASSED\n";
    return 0;
}
