// rt/texture_swizzle.hpp: the console's tiled texture layouts (GFX10 SW_4KB_S / SW_64KB_D ...).
// Oracles independent of the addrlib tables the header carries: the bit orders a brute-force
// search recovered from the title's pack data (RAI-26), the pack footprints and level offsets of
// real records, and rt::resource_bound_bytes (checked against every ttdb pack footprint).
#include <doctest/doctest.h>
#include <initializer_list>
#include <rt/resource_size.hpp>
#include <rt/texture_swizzle.hpp>
#include <set>
#include <string_view>

namespace {
constexpr uint32_t kRGBA8 = 28, kR8 = 61, kA8 = 65, kR16F = 54, kRGBA16F = 10, kRGBA32F = 2, kBC1 = 71,
                   kBC7 = 98;

// Element (x, y) offset in one block from a search result: one character per address bit above
// the element's bytes, LSB first ('x' / 'y': the next bit of that coordinate).
uint32_t searched_offset(std::string_view order, uint32_t element_log2, uint32_t x, uint32_t y) {
    uint32_t off = 0, xi = 0, yi = 0;
    for (uint32_t b = 0; b < order.size(); ++b) {
        const uint32_t bit = order[b] == 'x' ? (x >> xi++) & 1 : (y >> yi++) & 1;
        off |= bit << (b + element_log2);
    }
    return off;
}

void check_block_against_search(uint32_t mode, uint32_t format, std::string_view order) {
    rt::TiledLayout r{};
    // One block's worth of elements, one mip: the block's own pattern.
    const rt::FormatInfo f = rt::format_info(format);
    const uint32_t log2 = (mode == rt::kSw4KbS || mode == rt::kSw4KbD) ? 12 : 16;
    uint32_t e = 0;
    while ((1u << e) < f.bytes)
        ++e;
    const uint32_t n = log2 - e, bw = 1u << ((n + 1) / 2), bh = 1u << (n - (n + 1) / 2);
    REQUIRE(rt::tiled_layout(rt::TextureShape{3, uint64_t{bw} * f.block, bh * f.block, 1, 1, format}, mode, &r));
    REQUIRE(r.block_w == bw);
    REQUIRE(r.block_h == bh);
    uint32_t mismatches = 0;
    for (uint32_t y = 0; y < bh; ++y)
        for (uint32_t x = 0; x < bw; ++x)
            mismatches += rt::tiled_offset(r, 0, 0, x, y) != searched_offset(order, e, x, y);
    CHECK(mismatches == 0);
}
} // namespace

TEST_CASE("texture swizzle: block patterns equal the ones recovered from the title's packs") {
    // ttdb_ui.ttpf: 512x512 BC1 (64 KiB placement), 512x256 BC7; 256x256 BC1, 128x128 BC7 and
    // BC3 (4 KiB placements); A8 (1-byte) cards. Search results (swz_search2, smoothness of the
    // decoded image over every monotone bit order): unanimous over 6 textures each except where
    // noted.
    check_block_against_search(rt::kSw64KbD, kBC1, "xyxxyyxyxyxyx");
    check_block_against_search(rt::kSw64KbD, kBC7, "xyxyyxyxyxyx");
    check_block_against_search(rt::kSw4KbS, kBC1, "xyyxxyxyx");
    check_block_against_search(rt::kSw4KbS, kBC7, "yyxxyxyx"); // 5 of 9 (x/y symmetric images tie)
    check_block_against_search(rt::kSw4KbS, kA8, "xxxxyyyyyxyx");
}

TEST_CASE("texture swizzle: negative control, the pattern of the other mode does not match the packs") {
    // SW_64KB_D at 8-byte elements differs from SW_4KB_S in its low bits: the search result of
    // one must fail against the other (the check above is not vacuous).
    rt::TiledLayout r{};
    REQUIRE(rt::tiled_layout(rt::TextureShape{3, 32 * 4, 16 * 4, 1, 1, kBC1}, rt::kSw4KbS, &r));
    uint32_t mismatches = 0;
    for (uint32_t y = 0; y < 16; ++y)
        for (uint32_t x = 0; x < 32; ++x)
            mismatches += rt::tiled_offset(r, 0, 0, x, y) != searched_offset("xyxxyyxyx", 3, x, y);
    CHECK(mismatches > 0);
    // And a 1-byte SW_64KB_D (Y1 before Y0 in addrlib's table) is not the monotone order.
    REQUIRE(rt::tiled_layout(rt::TextureShape{3, 256, 256, 1, 1, kA8}, rt::kSw64KbD, &r));
    CHECK(rt::tiled_offset(r, 0, 0, 0, 1) == 16);
    CHECK(rt::tiled_offset(r, 0, 0, 0, 2) == 8);
}

TEST_CASE("texture swizzle: level offsets of mipmapped pack textures") {
    rt::TiledLayout r{};
    // lighting.ttpf record 0: 512x512 BC7, 8 mips, footprint 0x56000, SW_4KB_S (decoded level by
    // level, tail included). Tail (mips 4-7) at 0, then mips 3, 2, 1, 0.
    REQUIRE(rt::tiled_layout(rt::TextureShape{3, 512, 512, 1, 8, kBC7}, rt::kSw4KbS, &r));
    CHECK(r.slice_bytes == 0x56000);
    CHECK(r.levels[0].offset == 0x16000);
    CHECK(r.levels[1].offset == 0x6000);
    CHECK(r.levels[2].offset == 0x2000);
    CHECK(r.levels[3].offset == 0x1000);
    for (uint32_t i = 4; i < 8; ++i) {
        CHECK(r.levels[i].in_tail);
        CHECK(r.levels[i].offset == 0);
    }
    CHECK_FALSE(r.levels[3].in_tail);
    // ttdb_maps_0_7.ttpf record 1: 128x128 BC1, 6 mips, footprint 0x3000: the tail from mip 1.
    REQUIRE(rt::tiled_layout(rt::TextureShape{3, 128, 128, 1, 6, kBC1}, rt::kSw4KbS, &r));
    CHECK(r.slice_bytes == 0x3000);
    CHECK(r.levels[0].offset == 0x1000);
    CHECK(r.levels[1].in_tail);
    // ttdb_ui.ttpf record 1: 256x256 BC7_SRGB, 2 mips, footprint 0x14000: no tail (mip 1 is
    // 32x32 elements, wider than half a 16x16 block).
    REQUIRE(rt::tiled_layout(rt::TextureShape{3, 256, 256, 1, 2, kBC7 + 1}, rt::kSw4KbS, &r));
    CHECK(r.slice_bytes == 0x14000);
    CHECK(r.levels[1].offset == 0);
    CHECK(r.levels[0].offset == 0x4000);
}

TEST_CASE("texture swizzle: sizes equal rt::resource_bound_bytes (the size checked on every pack)") {
    long checked = 0;
    for (uint32_t format : {kRGBA8, kR8, kR16F, kRGBA16F, kRGBA32F, kBC1, kBC7})
        for (uint32_t w : {1u, 4u, 60u, 128u, 256u, 513u, 1024u, 2048u})
            for (uint32_t h : {1u, 4u, 64u, 200u, 512u, 1024u})
                for (uint16_t mips : {uint16_t{1}, uint16_t{3}, uint16_t{0}})
                    for (uint16_t slices : {uint16_t{1}, uint16_t{6}})
                        for (uint32_t layout : {0x105u, 0x10au}) {
                            const rt::TextureShape t{3, w, h, slices, mips, format};
                            rt::TiledLayout r{};
                            REQUIRE(rt::tiled_layout(t, layout - 0x100, &r));
                            rt::ResourceShape s{3, w, h, slices, mips, format, 1, false, layout};
                            bool unknown = false;
                            const uint64_t want = rt::resource_bound_bytes(s, &unknown);
                            REQUIRE_FALSE(unknown);
                            if (rt::tiled_bytes(r) != want)
                                FAIL_CHECK("format " << format << " " << w << "x" << h << " mips " << mips
                                                     << " slices " << slices << " layout " << layout << ": "
                                                     << rt::tiled_bytes(r) << " != " << want);
                            ++checked;
                        }
    CHECK(checked == 7 * 8 * 6 * 3 * 2 * 2);
}

TEST_CASE("texture swizzle: every element of every level and slice has its own address in the resource") {
    for (uint32_t mode : {rt::kSw4KbS, rt::kSw4KbD, rt::kSw64KbS, rt::kSw64KbD})
        for (uint32_t format : {kA8, kR16F, kRGBA8, kBC1, kBC7})
            for (auto [w, h] : {std::pair{256u, 256u}, std::pair{300u, 40u}, std::pair{8u, 1024u}}) {
                const rt::TextureShape t{3, w, h, 3, 0, format};
                rt::TiledLayout r{};
                REQUIRE(rt::tiled_layout(t, mode, &r));
                const uint32_t e = 1u << r.element_log2;
                std::set<uint64_t> seen;
                bool inside = true;
                for (uint32_t s = 0; s < r.slices; ++s)
                    for (uint32_t m = 0; m < r.mips; ++m)
                        for (uint32_t y = 0; y < r.levels[m].height; ++y)
                            for (uint32_t x = 0; x < r.levels[m].width; ++x) {
                                const uint64_t a = rt::tiled_offset(r, m, s, x, y);
                                inside &= a % e == 0 && a + e <= rt::tiled_bytes(r);
                                seen.insert(a);
                            }
                uint64_t elements = 0;
                for (uint32_t m = 0; m < r.mips; ++m)
                    elements += uint64_t{r.levels[m].width} * r.levels[m].height;
                CHECK(inside);
                CHECK(seen.size() == elements * r.slices);
            }
}

TEST_CASE("texture swizzle: the mode the console gives a resource") {
    // Layout 0: by placement, for textures the GPU only reads.
    CHECK(rt::console_swizzle_mode(3, 0, 4096, 0, 1) == rt::kSw4KbS);
    CHECK(rt::console_swizzle_mode(3, 0, 65536, 0, 1) == rt::kSw64KbD);
    // Render targets, depth buffers and UAVs keep the layer's linear layout.
    CHECK(rt::console_swizzle_mode(3, 0, 65536, 0x1, 1) == rt::kSwLinear);
    CHECK(rt::console_swizzle_mode(3, 0, 65536, 0x2, 1) == rt::kSwLinear);
    CHECK(rt::console_swizzle_mode(3, 0, 4096, 0x4, 1) == rt::kSwLinear);
    // Explicit modes.
    CHECK(rt::console_swizzle_mode(3, 0x105, 4096, 0, 1) == rt::kSw4KbS);
    CHECK(rt::console_swizzle_mode(3, 0x10a, 65536, 0, 1) == rt::kSw64KbD);
    // Linear and the 256-byte modes (xg_xs's suggestion; CopyIntoSubresource writes linear).
    CHECK(rt::console_swizzle_mode(3, 0x100, 65536, 0, 1) == rt::kSwLinear);
    CHECK(rt::console_swizzle_mode(3, 0x102, 65536, 0, 1) == rt::kSwLinear);
    // Not modelled: XOR modes, 3D, MSAA.
    CHECK(rt::console_swizzle_mode(3, 0x11b, 65536, 0, 1) == rt::kSwLinear);
    CHECK(rt::console_swizzle_mode(4, 0x105, 4096, 0, 1) == rt::kSwLinear);
    CHECK(rt::console_swizzle_mode(3, 0, 65536, 0, 4) == rt::kSwLinear);
}
