// rt/texture_layout.hpp (the layer's linear texture layout, shared by xg_xs.dll and d3d12_xs)
// and its relation to rt/resource_size.hpp (the size reported to the title).
#include <doctest/doctest.h>
#include <initializer_list>
#include <rt/resource_size.hpp>
#include <rt/texture_layout.hpp>

namespace {
constexpr uint32_t kRGBA8 = 28, kR8 = 61, kBC1 = 71, kBC7 = 98, kRGBA32F = 2, kRGBA16F = 10, kRGBA16 = 11,
                   kR16F = 54;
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

TEST_CASE("texture layout: BC formats count 4x4 blocks; mips follow at 256-byte offsets") {
    rt::TextureShape t{3, 256, 128, 1, 0, kBC1}; // full chain: 9 mips
    CHECK(rt::mip_count(t) == 9);
    rt::SubresourceLayout l0{}, l1{}, last{};
    REQUIRE(rt::subresource_layout(t, 0, &l0));
    CHECK(l0.row_bytes == 64 * 8);
    CHECK(l0.rows == 32);
    REQUIRE(rt::subresource_layout(t, 1, &l1));
    CHECK(l1.offset == l0.bytes);
    CHECK(l1.offset % 256 == 0);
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
                            for (bool small : {false, true})
                            for (uint32_t desc_layout : {0u, 0x105u, 0x106u, 0x10au}) {
                                const uint64_t bound = rt::resource_bound_bytes(
                                    rt::ResourceShape{dim, w, t.height, depth, mips, f, 1, small, desc_layout}, &unknown);
                                REQUIRE_FALSE(unknown);
                                INFO("dim " << dim << " format " << f << " " << w << "x" << t.height << "x"
                                            << depth << " mips " << mips << " small " << small << " desc layout "
                                            << desc_layout);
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
    // 32x32 RGBA8, full chain (6 mips). 4 KiB blocks (32x32, tail 16x32): mip 0 is one block,
    // mips 1-5 the tail, one block: 8 KiB. 64 KiB blocks (128x128, tail 64x128): all in the tail,
    // one block (it was 6 x 64 KiB).
    CHECK(rt::resource_bound_bytes({3, 32, 32, 1, 0, kRGBA8, 1, true}, &unknown) == 8192);
    CHECK(rt::resource_bound_bytes({3, 32, 32, 1, 0, kRGBA8, 1, false}, &unknown) == 65536);
}

TEST_CASE("mip tail: small mips are packed into whole blocks, large ones keep their own") {
    bool unknown = false;
    // 16x16x16 RGBA8 3D, full chain (5 mips), thick block 32x32x16, tail 16x32x16: all in the
    // tail, one block (it was 5 x 64 KiB).
    CHECK(rt::resource_bound_bytes({4, 16, 16, 16, 0, kRGBA8, 1}, &unknown) == 65536);
    // 512x512 RGBA8, 10 mips, block 128x128, tail 64x128: mips 0-2 padded (1024 + 256 + 64 KiB),
    // mips 3-9 the tail, one block; total 1408 KiB.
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

// Sizes of textures in the title's ttdb packs: the title reads exactly the size it is answered,
// and its read planner stops (int3 exe+0x144ffd879) on a read that is not the pack footprint.
// tools/ttdb-resource-sizes (nexus/progression) checks all 87993 of them; these are the shapes
// that were wrong, with the pack footprint as the expected value.
TEST_CASE("resource sizes: title pack footprints (GFX10 addrlib rules)") {
    bool unknown = false;
    // ttdb_maps_5_7 record 13651 (the boots' int3): 128x4 RGBA16, one mip, small. 4 KiB block
    // 32x16 elements, no mip tail without mips: 4x1 blocks (it was 0x1000, tight bytes).
    CHECK(rt::resource_bound_bytes({3, 128, 4, 1, 1, kRGBA16, 1, true}, &unknown) == 0x4000);
    // ttdb_graphics record 387: 64x64 BC1, 7 mips: 16x16 elements fit the 16x16 tail of the
    // 32x16 block: the whole chain is one block (it was 0x2000: tail mips at 512-byte steps).
    CHECK(rt::resource_bound_bytes({3, 64, 64, 1, 7, kBC1, 1, true}, &unknown) == 0x1000);
    // ttdb_graphics record 594: 128x128 BC1, 8 mips: mip 0 2x2 blocks, then the tail.
    CHECK(rt::resource_bound_bytes({3, 128, 128, 1, 8, kBC1, 1, true}, &unknown) == 0x3000);
    // 1024x128 BC7 asked for small: mip 0 needs 16x2 4 KiB tiles, more than 16, so 64 KiB
    // alignment and blocks: 4x1 64x64 blocks.
    const rt::ResourceShape bc7{3, 1024, 128, 1, 1, kBC7, 1, true};
    CHECK(rt::resource_alignment(bc7) == 65536);
    CHECK(rt::resource_bound_bytes(bc7, &unknown) == 0x40000);
    // ttdb_graphics record 901, a 3D texture (descriptor type field 1): 256x32x8 R16_FLOAT.
    // Mip 0 of one depth slice is 4 thin tiles: small. Thick 4 KiB block 8x16x16: 32x2x1 blocks;
    // the pack data has the empty half of each 16-deep block.
    const rt::ResourceShape lut{4, 256, 32, 8, 1, kR16F, 1, true};
    CHECK(rt::resource_alignment(lut) == 4096);
    CHECK(rt::resource_bound_bytes(lut, &unknown) == 0x40000);
    // ttdb_graphics records 575 and 200: 3D 32x32x32 and 32x64x32 RGBA16F, thick 8x8x8 blocks.
    CHECK(rt::resource_bound_bytes({4, 32, 32, 32, 1, kRGBA16F, 1, true}, &unknown) == 0x40000);
    CHECK(rt::resource_bound_bytes({4, 32, 64, 32, 1, kRGBA16F, 1, true}, &unknown) == 0x80000);
    // Arrays: every slice holds the whole chain. 512x512 BC5 x3, 8 mips (the peds packs).
    CHECK(rt::resource_bound_bytes({3, 512, 512, 3, 8, 83 /* BC5 */, 1, false}, &unknown) == 0x120000);
}

TEST_CASE("resource sizes: mip tail level limit and granted alignment") {
    using rt::resource_size_detail::max_mips_in_tail;
    using rt::resource_size_detail::block_thin;
    using rt::resource_size_detail::block_thick;
    // GFX10 addrlib GetMaxNumMipsInTail (a level in the tail dimensions joins the tail only when
    // at most this many levels remain) and block shapes.
    CHECK(max_mips_in_tail(12, false) == 8);
    CHECK(max_mips_in_tail(16, false) == 12);
    CHECK(max_mips_in_tail(12, true) == 5);
    CHECK(max_mips_in_tail(16, true) == 10);
    CHECK((block_thin(2, 12).w == 64 && block_thin(2, 12).h == 32));
    CHECK((block_thin(8, 16).w == 128 && block_thin(8, 16).h == 64));
    CHECK((block_thick(2, 12).w == 8 && block_thick(2, 12).h == 16 && block_thick(2, 12).d == 16));
    CHECK((block_thick(4, 16).w == 32 && block_thick(4, 16).h == 32 && block_thick(4, 16).d == 16));
    bool unknown = false;
    // 16x16 R8, 5 mips, small: all in the 32x64 tail of the 64x64 block.
    CHECK(rt::resource_bound_bytes({3, 16, 16, 1, 5, kR8, 1, true}, &unknown) == 4096);
    // No tail without mips: 16x16 R8 with one mip is still one padded block.
    CHECK(rt::resource_bound_bytes({3, 16, 16, 1, 1, kR8, 1, true}, &unknown) == 4096);
    // Not a small request: 64 KiB whatever the size.
    CHECK(rt::resource_alignment({3, 16, 16, 1, 1, kR8, 1, false}) == 65536);
    CHECK(rt::resource_alignment({3, 16, 16, 1, 1, kR8, 1, true}) == 4096);
    // Buffers: 64 KiB.
    CHECK(rt::resource_alignment({1, 100, 1, 1, 1, 0, 1, false}) == 65536);
}

// Explicit console layouts (0x100 + an AMD swizzle mode, rt::explicit_swizzle): the mode's block
// size and alignment, whatever Alignment was asked for. Requests as the title made them at run
// time (D3D12XS_ALLOCINFO_LOG=1, boot vulkan-rai12 allocall-headless), expected values the pack
// footprints where the resource is a pack record.
TEST_CASE("resource sizes: explicit swizzle-mode layouts") {
    bool unknown = false, display = false;
    CHECK(rt::explicit_swizzle(0x105, &display) == 12);
    CHECK_FALSE(display);
    CHECK(rt::explicit_swizzle(0x10a, &display) == 16);
    CHECK(display);
    CHECK(rt::explicit_swizzle(0x119, &display) == 16); // SW_64KB_S_X
    CHECK(rt::explicit_swizzle(0x115, &display) == 12); // SW_4KB_S_X
    // Not modelled: unknown / row major, linear, the 256-byte modes, the reserved VAR modes.
    for (uint32_t layout : {0u, 1u, 0x100u, 0x101u, 0x102u, 0x103u, 0x10cu, 0x11cu, 0x200u})
        CHECK(rt::explicit_swizzle(layout, &display) == 0);
    // ttdb_graphics record 901: TEXTURE3D 256x32x8 R16_FLOAT, layout 0x105 (SW_4KB_S, thick on
    // 3D), Alignment 0 (GetResourceAllocationInfo #315 of the boot). Thick 4 KiB block 8x16x16:
    // 0x40000, the pack footprint, with 4 KiB alignment.
    const rt::ResourceShape lut{4, 256, 32, 8, 1, kR16F, 1, false, 0x105};
    CHECK(rt::resource_alignment(lut) == 4096);
    CHECK(rt::resource_bound_bytes(lut, &unknown) == 0x40000);
    // Negative control: the same request without the layout is sized with 64 KiB thick blocks
    // (32x32x32): 0x80000, what fcb4ec3 answered, twice the footprint.
    const rt::ResourceShape no_layout{4, 256, 32, 8, 1, kR16F, 1, false};
    CHECK(rt::resource_alignment(no_layout) == 65536);
    CHECK(rt::resource_bound_bytes(no_layout, &unknown) == 0x80000);
    // Records 575 and 200 (32x32x32, 32x64x32 RGBA16F, 0x105, Alignment 0): 8x8x8 blocks.
    CHECK(rt::resource_bound_bytes({4, 32, 32, 32, 1, kRGBA16F, 1, false, 0x105}, &unknown) == 0x40000);
    CHECK(rt::resource_bound_bytes({4, 32, 64, 32, 1, kRGBA16F, 1, false, 0x105}, &unknown) == 0x80000);
    // The 33x33x33 RGBA16F LUT the title creates itself (not in a pack): 40x40x40 x 8 B.
    CHECK(rt::resource_bound_bytes({4, 33, 33, 33, 1, kRGBA16F, 1, false, 0x105}, &unknown) == 0x7d000);
    // A 4 KiB mode wins over a small request that would not be granted (more than 16 tiles).
    CHECK(rt::resource_alignment({3, 1024, 128, 1, 1, kBC7, 1, true, 0x105}) == 4096);
    CHECK(rt::resource_bound_bytes({3, 1024, 128, 1, 1, kBC7, 1, true, 0x105}, &unknown) == 0x20000);
    // A 64 KiB mode wins over a small request that would be granted.
    CHECK(rt::resource_alignment({3, 64, 64, 1, 1, kBC1, 1, true, 0x10a}) == 65536);
    CHECK(rt::resource_bound_bytes({3, 64, 64, 1, 1, kBC1, 1, true, 0x10a}, &unknown) == 65536);
    // Layouts not modelled keep the previous answers (0x102 is also XGSuggestSwizzleMode's).
    for (uint32_t layout : {0x100u, 0x102u})
        for (bool small : {false, true}) {
            const rt::ResourceShape with{3, 160, 90, 1, 5, kR16F, 1, small, layout};
            const rt::ResourceShape without{3, 160, 90, 1, 5, kR16F, 1, small};
            CHECK(rt::resource_alignment(with) == rt::resource_alignment(without));
            CHECK(rt::resource_bound_bytes(with, &unknown) == rt::resource_bound_bytes(without, &unknown));
            const rt::ResourceShape with3d{4, 32, 32, 32, 1, kRGBA16F, 1, small, layout};
            const rt::ResourceShape without3d{4, 32, 32, 32, 1, kRGBA16F, 1, small};
            CHECK(rt::resource_bound_bytes(with3d, &unknown) == rt::resource_bound_bytes(without3d, &unknown));
        }
    // An explicit 4 KiB D mode on a 3D texture is thin (ASSUMED, no title resource): 256x32 R16
    // per depth slice is 4 64x32 blocks, 8 slices: 0x20000.
    CHECK(rt::resource_bound_bytes({4, 256, 32, 8, 1, kR16F, 1, false, 0x106}, &unknown) == 0x20000);
}
