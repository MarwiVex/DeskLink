#include "common/ring_buffer.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

int main() {
    desklink::RingBuffer<uint64_t, 1024> rb;
    CHECK(rb.empty());
    CHECK(rb.capacity() == 1023);

    // Fill to capacity
    for (uint64_t i = 0; i < 1023; ++i) {
        CHECK(rb.push(i));
    }
    CHECK(!rb.push(9999)); // Full
    CHECK(rb.size() == 1023);

    for (uint64_t i = 0; i < 1023; ++i) {
        uint64_t v = 0;
        CHECK(rb.pop(v));
        CHECK(v == i);
    }
    CHECK(rb.empty());

    // Multi-threaded SPSC stress test
    constexpr uint64_t kCount = 200000;
    std::thread producer([&]() {
        for (uint64_t i = 0; i < kCount; ++i) {
            while (!rb.push(i)) {
                std::this_thread::yield();
            }
        }
    });

    uint64_t expected = 0;
    std::thread consumer([&]() {
        while (expected < kCount) {
            uint64_t v = 0;
            if (rb.pop(v)) {
                if (v != expected) {
                    std::cerr << "Mismatch: " << v << " != " << expected << "\n";
                    std::exit(1);
                }
                expected++;
            } else {
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();
    CHECK(expected == kCount);
    CHECK(rb.empty());

    std::cout << "test_ring_buffer PASSED\n";
    return 0;
}
