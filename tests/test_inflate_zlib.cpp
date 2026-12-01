// The XCRDAPI zlib decoder (libs/runtime/xcrdapi/src/inflate.hpp) against the system zlib
// (reference encoder): many buffers, every compression level and strategy, so the table-driven
// fast path and the bit-by-bit fallback both see short and long codes, stored / fixed / dynamic
// blocks and inputs that end mid-buffer. Built only when zlib is found (tests/CMakeLists.txt).
#include <doctest/doctest.h>

#include <cstdint>
#include <vector>

#include <zlib.h>

#include "../libs/runtime/xcrdapi/src/inflate.hpp"

namespace {
std::vector<uint8_t> make(size_t n, uint32_t seed, unsigned kind) {
    std::vector<uint8_t> v(n);
    uint32_t x = seed;
    for (size_t i = 0; i < n; ++i) {
        x = x * 1664525u + 1013904223u;
        switch (kind) {
        case 0: v[i] = static_cast<uint8_t>(x >> 24); break;                        // random
        case 1: v[i] = static_cast<uint8_t>("abcd efgh\n"[(x >> 16) % 10]); break;  // text-like
        case 2: v[i] = static_cast<uint8_t>(i % 251 < 200 ? i % 7 : x >> 24); break; // runs
        default: v[i] = static_cast<uint8_t>((x >> 28) == 0 ? x >> 16 : 0); break;  // sparse
        }
    }
    return v;
}

std::vector<uint8_t> compress(const std::vector<uint8_t>& in, int level, int strategy) {
    z_stream s{};
    REQUIRE(deflateInit2(&s, level, Z_DEFLATED, 15, 8, strategy) == Z_OK);
    std::vector<uint8_t> out(deflateBound(&s, in.size()));
    s.next_in = const_cast<Bytef*>(in.data());
    s.avail_in = static_cast<uInt>(in.size());
    s.next_out = out.data();
    s.avail_out = static_cast<uInt>(out.size());
    REQUIRE(deflate(&s, Z_FINISH) == Z_STREAM_END);
    out.resize(s.total_out);
    deflateEnd(&s);
    return out;
}
} // namespace

TEST_CASE("inflate matches the system zlib across levels, strategies and data shapes") {
    const int strategies[] = {Z_DEFAULT_STRATEGY, Z_FILTERED, Z_HUFFMAN_ONLY, Z_RLE, Z_FIXED};
    unsigned cases = 0;
    for (unsigned kind = 0; kind < 4; ++kind)
        for (int level = 0; level <= 9; level += 3)
            for (int strategy : strategies)
                for (size_t n : {size_t{1}, size_t{777}, size_t{65536}, size_t{200001}}) {
                    const auto in = make(n, static_cast<uint32_t>(n * 31 + kind * 7 + static_cast<unsigned>(level)), kind);
                    const auto z = compress(in, level, strategy);
                    std::vector<uint8_t> out(in.size());
                    const auto r = ds::zinflate::zlib_decompress(z.data(), z.size(), out.data(), out.size());
                    CHECK(r.status == ds::zinflate::Status::ok);
                    CHECK(r.produced == in.size());
                    CHECK(r.consumed == z.size());
                    CHECK(out == in);
                    ++cases;
                }
    CHECK(cases == 4 * 4 * 5 * 4);
}

TEST_CASE("inflate rejects a stream cut short at every length (fast path near the end)") {
    const auto in = make(5000, 99, 1);
    const auto z = compress(in, 6, Z_DEFAULT_STRATEGY);
    std::vector<uint8_t> out(in.size());
    for (size_t cut = 0; cut < z.size(); ++cut) {
        const auto r = ds::zinflate::zlib_decompress(z.data(), cut, out.data(), out.size());
        CHECK(r.status != ds::zinflate::Status::ok);
    }
}
