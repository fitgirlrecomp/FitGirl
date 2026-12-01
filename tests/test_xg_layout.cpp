// rt/xg_layout.hpp: XGTextureAddressComputer::GetResourceLayout in the layer's linear layout.
#include <doctest/doctest.h>
#include <rt/xg_layout.hpp>

namespace {
uint64_t get64(const uint8_t* p, uint32_t off) {
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; ++i)
        v |= uint64_t{p[off + i]} << (8 * i);
    return v;
}
uint32_t get32(const uint8_t* p, uint32_t off) {
    return static_cast<uint32_t>(get64(p, off) & 0xffffffffu);
}
} // namespace

TEST_CASE("XG resource layout: the title's video planes (R8, 3840x2160 and 1920x1080, 1 mip)") {
    static uint8_t out[rt::kXgLayoutBytes];
    const rt::TextureShape y{3, 3840, 2160, 1, 1, 61};
    REQUIRE(rt::xg_resource_layout(y, out));
    // The fields the title hands to the Bink decoder: plane offset 0, row pitch 3840.
    CHECK(get64(out, 0x50 + 0x08) == 0);
    CHECK(get32(out, 0x50 + 0x1c) == 3840);
    CHECK(get64(out, 0x50 + 0x00) == 3840ull * 2160);
    CHECK(get64(out, 0x50 + 0x10) == 3840ull * 2160);
    const rt::TextureShape c{3, 1920, 1080, 1, 1, 61};
    REQUIRE(rt::xg_resource_layout(c, out));
    CHECK(get32(out, 0x50 + 0x1c) == 1920);
}

TEST_CASE("XG resource layout: every mip record agrees with subresource_layout") {
    static uint8_t out[rt::kXgLayoutBytes];
    const rt::TextureShape t{3, 300, 200, 4, 0, 71}; // BC1, full chain, 4 slices
    REQUIRE(rt::xg_resource_layout(t, out));
    const uint32_t mips = rt::mip_count(t);
    CHECK(get32(out, 0x10) == mips);
    CHECK(get32(out, 0x1b38) == 3); // dimension
    for (uint32_t m = 0; m < mips; ++m) {
        rt::SubresourceLayout l{};
        REQUIRE(rt::subresource_layout(t, m, &l));
        const uint32_t r = 0x50 + m * 0x70;
        CHECK(get64(out, r + 0x08) == l.offset);
        CHECK(get32(out, r + 0x1c) == l.row_pitch);
        CHECK(get64(out, r + 0x10) == l.slice_pitch);
    }
    // Records past the last mip are zero.
    CHECK(get64(out, 0x50 + mips * 0x70 + 0x08) == 0);
    CHECK(get32(out, 0x50 + mips * 0x70 + 0x1c) == 0);
}

TEST_CASE("XG resource layout: the lock's array-slice stride (plane + 0x10, boot t11)") {
    // exe+0x145121854 adds slice * stride to the mip offset: that must be where
    // subresource_layout puts mip m of slice s, for every mip and slice.
    static uint8_t out[rt::kXgLayoutBytes];
    const rt::TextureShape t{3, 300, 200, 4, 0, 28}; // RGBA8, full chain, 4 slices
    REQUIRE(rt::xg_resource_layout(t, out));
    const uint64_t stride = get64(out, 0x18 + 0x10);
    const uint32_t mips = rt::mip_count(t);
    CHECK(stride != 0);
    for (uint32_t s = 0; s < 4; ++s)
        for (uint32_t m = 0; m < mips; ++m) {
            rt::SubresourceLayout l{};
            REQUIRE(rt::subresource_layout(t, m + s * mips, &l));
            CHECK(get64(out, 0x50 + m * 0x70 + 0x08) + s * stride == l.offset);
        }
    // One slice: the stride covers the whole resource (never 0, never a pixel value).
    REQUIRE(rt::xg_resource_layout(rt::TextureShape{3, 3840, 2160, 1, 1, 61}, out));
    CHECK(get64(out, 0x18 + 0x10) == 3840ull * 2160);
}

TEST_CASE("XG resource layout: negative controls") {
    static uint8_t out[rt::kXgLayoutBytes];
    CHECK_FALSE(rt::xg_resource_layout(rt::TextureShape{3, 64, 64, 1, 1, 0}, out));    // unknown format
    CHECK_FALSE(rt::xg_resource_layout(rt::TextureShape{3, 64, 64, 1, 16, 28}, out));  // more than 15 mips
    CHECK_FALSE(rt::xg_resource_layout(rt::TextureShape{1, 256, 1, 1, 1, 28}, out));   // a buffer
    CHECK_FALSE(rt::xg_resource_layout(rt::TextureShape{3, 256, 256, 1, 1, 19}, out)); // depth (R32G8X24): Vulkan images
    CHECK_FALSE(rt::xg_resource_layout(rt::TextureShape{3, 256, 256, 1, 1, 55}, out)); // D16
}
