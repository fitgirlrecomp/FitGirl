// The APU heap's bookkeeping (libs/runtime/acphal/include/acphal/apu_heap.hpp): alignment of the
// APU address, first fit, reuse after free, interior lookups, exhaustion, invalid arguments.
#include <doctest/doctest.h>

#include <acphal/apu_heap.hpp>

using acphal::ApuBlock;
using acphal::ApuHeap;

TEST_CASE("apu heap: allocations are aligned on the APU address and do not overlap") {
    ApuBlock storage[16];
    ApuHeap h;
    h.init(0x10000, 0x1000, storage, 16);
    uint32_t a = 0, b = 0, c = 0;
    REQUIRE(h.alloc(10, 4, &a));
    REQUIRE(h.alloc(1, 256, &b));
    REQUIRE(h.alloc(8, 4, &c));
    CHECK(a == 0);
    CHECK((0x10000 + b) % 256 == 0);
    CHECK(b >= 10);
    CHECK(c == 12); // first fit: the gap between the first two blocks, aligned to 4
    CHECK(h.count() == 3);
    CHECK(h.used() == 19);
    // interior bytes of a live block are live; the gap after it is not
    CHECK(h.live(a + 9));
    CHECK_FALSE(h.live(a + 10)); // 10, 11: the alignment gap before c
    CHECK(h.live(c + 7));
    CHECK_FALSE(h.live(0x1000));
}

TEST_CASE("apu heap: free reuses the space and rejects addresses that are not block starts") {
    ApuBlock storage[8];
    ApuHeap h;
    h.init(0x10000, 64, storage, 8);
    uint32_t a = 0, b = 0, c = 0;
    REQUIRE(h.alloc(32, 4, &a));
    REQUIRE(h.alloc(32, 4, &b));
    CHECK_FALSE(h.alloc(4, 4, &c)); // full
    CHECK_FALSE(h.free(a + 4));     // interior address
    CHECK(h.free(a));
    CHECK_FALSE(h.free(a)); // twice
    CHECK_FALSE(h.live(a));
    REQUIRE(h.alloc(16, 4, &c));
    CHECK(c == a);
    CHECK(h.used() == 48);
}

TEST_CASE("apu heap: invalid arguments and a full block table are refused") {
    ApuBlock storage[2];
    ApuHeap h;
    uint32_t o = 0;
    CHECK_FALSE(h.alloc(4, 4, &o)); // not initialized
    h.init(0x10000, 1 << 20, storage, 2);
    CHECK_FALSE(h.alloc(0, 4, &o));  // size 0
    CHECK_FALSE(h.alloc(4, 2, &o));  // alignment below 4
    CHECK_FALSE(h.alloc(4, 12, &o)); // not a power of two
    CHECK(h.alloc(4, 4, &o));
    CHECK(h.alloc(4, 4, &o));
    CHECK_FALSE(h.alloc(4, 4, &o)); // block table full
    CHECK_FALSE(h.alloc(1u << 21, 4, &o));
}
