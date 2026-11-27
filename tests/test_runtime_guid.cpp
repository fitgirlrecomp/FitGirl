#include <rt/guid.hpp>

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <cstring>

namespace {

// The in-memory bytes of {073b7dcb-1fcf-4030-94be-e3c9eb623428} as a caller passes them
// (little-endian d1, d2, d3; d4 in order), the form QueryApiImpl receives.
constexpr std::array<uint8_t, 16> task_queue_bytes = {0xcb, 0x7d, 0x3b, 0x07, 0xcf, 0x1f,
                                                      0x30, 0x40, 0x94, 0xbe, 0xe3, 0xc9,
                                                      0xeb, 0x62, 0x34, 0x28};

} // namespace

TEST_CASE("rt::guid parses registry form into the fields") {
    constexpr rt::Guid g = rt::guid("073b7dcb-1fcf-4030-94be-e3c9eb623428");
    static_assert(g.d1 == 0x073b7dcb && g.d2 == 0x1fcf && g.d3 == 0x4030);
    static_assert(g.d4[0] == 0x94 && g.d4[1] == 0xbe && g.d4[7] == 0x28);
    CHECK(std::memcmp(&g, task_queue_bytes.data(), 16) == 0); // x86-64 layout
}

TEST_CASE("rt::guid accepts braces and either case") {
    constexpr rt::Guid a = rt::guid("{073B7DCB-1FCF-4030-94BE-E3C9EB623428}");
    constexpr rt::Guid b = rt::guid("073b7dcb-1fcf-4030-94be-e3c9eb623428");
    static_assert(a == b);
}

TEST_CASE("rt::same compares caller bytes with a parsed id") {
    constexpr rt::Guid g = rt::guid("073b7dcb-1fcf-4030-94be-e3c9eb623428");
    CHECK(rt::same(task_queue_bytes.data(), g));
    auto other = task_queue_bytes;
    for (size_t i = 0; i < other.size(); ++i) {
        CAPTURE(i);
        other = task_queue_bytes;
        other[i] ^= 1;
        CHECK_FALSE(rt::same(other.data(), g));
    }
    CHECK(rt::same(std::array<uint8_t, 16>{0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46}
                       .data(),
                   rt::kIUnknown));
}
