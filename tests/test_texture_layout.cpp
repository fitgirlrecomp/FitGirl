// rt/texture_layout.hpp (the layer's linear texture layout, shared by xg_xs.dll and d3d12_xs)
// and its relation to rt/resource_size.hpp (the size reported to the title).
#include <doctest/doctest.h>
#include <initializer_list>
#include <rt/resource_size.hpp>
#include <rt/texture_layout.hpp>

namespace {
constexpr uint32_t kRGBA8 = 28, kR8 = 61, kBC1 = 71, kBC7 = 98, kRGBA32F = 2;
}

TEST_CASE("texture layout: 2D RGBA8 rows are packed tightly") {
    rt::TextureShape t{3, 100, 10, 1, 1, kRGBA8};
    rt::SubresourceLayout l{};
    REQUIRE(rt::subresource_layout(t, 0, &l));
    CHECK(l.offset == 0);
    CHECK(l.row_bytes == 400);
    CHECK(l.row_pitch == 400);
    CHECK(l.rows == 10);
    CHECK(l.bytes == 4000);
    CHECK_FALSE(rt::subresource_layout(t, 1, &l));
}

TEST_CASE("texture layout: BC formats count 4x4 blocks; mips follow at 512-byte offsets") {
    rt::TextureShape t{3, 256, 128, 1, 0, kBC1}; // full chain: 9 mips
    CHECK(rt::mip_count(t) == 9);
    rt::SubresourceLayout l0{}, l1{}, last{};
    REQUIRE(rt::subresource_layout(t, 0, &l0));
    CHECK(l0.row_bytes == 64 * 8);
    CHECK(l0.rows == 32);
    REQUIRE(rt::subresource_layout(t, 1, &l1));
    CHECK(l1.offset == l0.bytes);
    CHECK(l1.offset % 512 == 0);
    REQUIRE(rt::subresource_layout(t, 8, &last)); // 1x1 texels: one block
    CHECK(last.rows == 1);
    CHECK(last.row_bytes == 8);
}

TEST_CASE("texture layout: array slices follow D3D subresource order (mip + slice * mips)") {
    rt::TextureShape t{3, 64, 64, 3, 2, kR8};
    CHECK(rt::subresource_count(t) == 6);
    rt::SubresourceLayout s1m0{}, s0m1{};
    REQUIRE(rt::subresource_layout(t, 2, &s1m0)); // slice 1, mip 0
    REQUIRE(rt::subresource_layout(t, 1, &s0m1)); // slice 0, mip 1
    CHECK(s1m0.offset > s0m1.offset);
    CHECK(s1m0.rows == 64);
}

TEST_CASE("texture layout: 3D mips hold every depth slice") {
    rt::TextureShape t{4, 32, 32, 8, 2, kRGBA32F};
    rt::SubresourceLayout l0{}, l1{};
    REQUIRE(rt::subresource_layout(t, 0, &l0));
    CHECK(l0.depth == 8);
    CHECK(l0.bytes == l0.slice_pitch * 8);
    REQUIRE(rt::subresource_layout(t, 1, &l1));
    CHECK(l1.depth == 4);
    CHECK(rt::subresource_count(t) == 2);
}

TEST_CASE("texture layout: unknown formats and bad shapes are refused") {
    rt::SubresourceLayout l{};
    CHECK_FALSE(rt::subresource_layout(rt::TextureShape{3, 16, 16, 1, 1, 9999}, 0, &l));
    CHECK_FALSE(rt::subresource_layout(rt::TextureShape{3, 0, 16, 1, 1, kRGBA8}, 0, &l));
    CHECK(rt::layout_bytes(rt::TextureShape{1, 16, 1, 1, 1, kRGBA8}) == 0);
}

TEST_CASE("texture layout never exceeds the size reported to the title") {
    const uint32_t formats[] = {kRGBA8, kR8, kBC1, kBC7, kRGBA32F, 55 /* D16 */, 45 /* D24S8 */, 10 /* RGBA16F */};
    const uint32_t sizes[] = {1, 3, 4, 17, 64, 100, 255, 256, 1000, 2048, 3840};
    int checked = 0;
    for (uint32_t dim : {2u, 3u, 4u})
        for (uint32_t f : formats)
            for (uint32_t w : sizes)
                for (uint32_t h : {1u, 7u, 128u, 2160u})
                    for (uint16_t depth : {uint16_t{1}, uint16_t{6}, uint16_t{33}})
                        for (uint16_t mips : {uint16_t{1}, uint16_t{0}}) {
                            if (dim == 4 && (w > 256 || h > 256))
                                continue;
                            const rt::TextureShape t{dim, w, dim == 2 ? 1u : h, depth, mips, f};
                            const uint64_t layout = rt::layout_bytes(t);
                            bool unknown = false;
                            for (bool small : {false, true}) {
                                const uint64_t bound = rt::resource_bound_bytes(
                                    rt::ResourceShape{dim, w, t.height, depth, mips, f, 1, small}, &unknown);
                                REQUIRE_FALSE(unknown);
                                INFO("dim " << dim << " format " << f << " " << w << "x" << t.height << "x"
                                            << depth << " mips " << mips << " small " << small);
                                CHECK(layout > 0);
                                CHECK(layout <= bound);
                                ++checked;
                            }
                        }
    CHECK(checked > 1000);
}

TEST_CASE("small resources: 4 KiB blocks and alignment, only for single-sample plain textures") {
    using rt::small_resource;
    CHECK(small_resource(3, 4096, 0, 1));
    CHECK_FALSE(small_resource(3, 0, 0, 1));          // not asked
    CHECK_FALSE(small_resource(3, 65536, 0, 1));      // asked for 64 KiB
    CHECK_FALSE(small_resource(3, 4096, 0x1, 1));     // render target
    CHECK_FALSE(small_resource(3, 4096, 0x2, 1));     // depth-stencil
    CHECK_FALSE(small_resource(3, 4096, 0, 4));       // multisampled
    CHECK_FALSE(small_resource(1, 4096, 0, 1));       // buffer
    bool unknown = false;
    // 64x64 BC1, one mip: 16x16 blocks of 8 bytes; 4 KiB block 32x16 -> 32x16 x 8 = 4 KiB.
    CHECK(rt::resource_bound_bytes({3, 64, 64, 1, 1, kBC1, 1, true}, &unknown) == 4096);
    CHECK(rt::resource_bound_bytes({3, 64, 64, 1, 1, kBC1, 1, false}, &unknown) == 65536);
    // 128x128 RGBA8, one mip: 4 KiB block 32x32 elements -> 128x128 x 4 = 64 KiB either way.
    CHECK(rt::resource_bound_bytes({3, 128, 128, 1, 1, kRGBA8, 1, true}, &unknown) == 65536);
    // 32x32 RGBA8, full chain (6 mips). 4 KiB blocks: mip 0 is one 32x32 block (4 KiB), mips 1-5
    // are packed: 1024 + 4 x 512 bytes = 3 KiB -> one block: 8 KiB. 64 KiB blocks: every mip is
    // smaller than the 128x128 block, all packed: 4096 + 1024 + 4 x 512 -> 64 KiB (it was 6 x 64 KiB).
    CHECK(rt::resource_bound_bytes({3, 32, 32, 1, 0, kRGBA8, 1, true}, &unknown) == 8192);
    CHECK(rt::resource_bound_bytes({3, 32, 32, 1, 0, kRGBA8, 1, false}, &unknown) == 65536);
}

TEST_CASE("mip tail: small mips are packed into whole blocks, large ones keep their own") {
    bool unknown = false;
    // 16x16x16 RGBA8 3D, full chain (5 mips), 3D block 32x32x16: all packed:
    // 16384 + 2048 + 3 x 512 = 19968 bytes -> 64 KiB (it was 5 x 64 KiB).
    CHECK(rt::resource_bound_bytes({4, 16, 16, 16, 0, kRGBA8, 1}, &unknown) == 65536);
    // 512x512 RGBA8, 10 mips, block 128x128: mips 0-2 standard (1024 + 256 + 64 KiB), mips 3-9
    // packed: 16384 + 4096 + 1024 + 4 x 512 = 23552 -> 64 KiB; total 1408 KiB.
    CHECK(rt::resource_bound_bytes({3, 512, 512, 1, 10, kRGBA8, 1}, &unknown) == (1024 + 256 + 64 + 64) * 1024ull);
    // 1D texture of 256 RGBA8 texels, one mip: a 1D block is 16384 texels, so packed: 1024 -> 64 KiB.
    CHECK(rt::resource_bound_bytes({2, 256, 1, 1, 1, kRGBA8, 1}, &unknown) == 65536);
    // Two 3840x2160 RGBA8 render targets stay 31.875 MiB each (the title's 64 MiB budget, allocation.cpp).
    CHECK(rt::resource_bound_bytes({3, 3840, 2160, 1, 1, kRGBA8, 1}, &unknown) == 33423360);
}

TEST_CASE("depth formats: a depth plane plus an 8-bit stencil plane, each block-padded") {
    bool unknown = false;
    // 2560x1440 D32_FLOAT_S8X24: depth 4 B (128x128 blocks) 2560x1536x4 = 15728640, stencil 1 B
    // (256x256 blocks) 2560x1536 = 3932160: 19660800 (it was 2560x1472x8 = 30146560).
    CHECK(rt::resource_bound_bytes({3, 2560, 1440, 1, 1, 20, 1}, &unknown) == 19660800);
    CHECK(rt::resource_bound_bytes({3, 2560, 1440, 1, 1, 19, 1}, &unknown) == 19660800);
    // D32_FLOAT: the depth plane only.
    CHECK(rt::resource_bound_bytes({3, 2560, 1440, 1, 1, 40, 1}, &unknown) == 15728640);
    // D16_UNORM: 2 B (256x128 blocks): 2560x1536x2 = 7864320.
    CHECK(rt::resource_bound_bytes({3, 2560, 1440, 1, 1, 55, 1}, &unknown) == 7864320);
    // D16_UNORM_S8_UINT (Xbox 118): depth 7864320 + stencil 3932160.
    CHECK(rt::resource_bound_bytes({3, 2560, 1440, 1, 1, 118, 1}, &unknown) == 11796480);
    CHECK(rt::depth_planes(28).depth_bytes == 0); // RGBA8 is not a depth format
}
