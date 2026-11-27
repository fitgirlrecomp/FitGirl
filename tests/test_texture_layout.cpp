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
                            const uint64_t bound = rt::resource_bound_bytes(
                                rt::ResourceShape{dim, w, t.height, depth, mips, f, 1}, &unknown);
                            REQUIRE_FALSE(unknown);
                            INFO("dim " << dim << " format " << f << " " << w << "x" << t.height << "x" << depth
                                        << " mips " << mips);
                            CHECK(layout > 0);
                            CHECK(layout <= bound);
                            ++checked;
                        }
    CHECK(checked > 1000);
}
