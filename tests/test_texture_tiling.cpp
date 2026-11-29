// Tiled-resource description (libs/runtime/common/include/rt/texture_tiling.hpp) against values
// worked out by hand from the public D3D12 rules (64 KiB tiles, standard shapes).
#include <doctest/doctest.h>

#include <rt/texture_tiling.hpp>

using namespace rt;

TEST_CASE("texture tiling: standard tile shapes") {
    TileShape s{};
    REQUIRE(tile_shape({3, 1024, 1024, 1, 1, 28 /* RGBA8 */}, &s));
    CHECK((s.width == 128 && s.height == 128 && s.depth == 1));
    REQUIRE(tile_shape({3, 64, 64, 1, 1, 2 /* RGBA32F */}, &s));
    CHECK((s.width == 64 && s.height == 64));
    REQUIRE(tile_shape({3, 64, 64, 1, 1, 71 /* BC1 */}, &s));
    CHECK((s.width == 512 && s.height == 256)); // 128x64 blocks of 8 bytes
    REQUIRE(tile_shape({3, 64, 64, 1, 1, 77 /* BC3 */}, &s));
    CHECK((s.width == 256 && s.height == 256)); // 64x64 blocks of 16 bytes
    REQUIRE(tile_shape({2, 128, 1, 1, 1, 65 /* A8 */}, &s));
    CHECK((s.width == 65536 && s.height == 1));
    REQUIRE(tile_shape({4, 64, 64, 64, 1, 28}, &s));
    CHECK((s.width == 32 && s.height == 32 && s.depth == 16));
    CHECK_FALSE(tile_shape({3, 64, 64, 1, 1, 0 /* unknown */}, &s));
    CHECK_FALSE(tile_shape({1, 65536, 1, 1, 1, 0 /* buffer */}, &s));
}

TEST_CASE("texture tiling: a mipmapped 2D texture") {
    // 512x512 RGBA8, 10 mips: tiles of 128x128. Mip 0: 4x4 = 16 tiles, mip 1: 2x2 = 4, mip 2:
    // 1x1 = 1; mip 3 (64x64) and smaller are packed: 64x64 + 32x32 + ... + 1x1 texels at 4 B,
    // each level from the next 512-byte multiple, fit in one tile.
    const TextureShape t{3, 512, 512, 1, 10, 28};
    ResourceTiling r{};
    REQUIRE(resource_tiling(t, &r));
    CHECK(r.packed.standard_mips == 3);
    CHECK(r.packed.packed_mips == 7);
    CHECK(r.packed.tiles_for_packed_mips == 1);
    CHECK(r.packed.start_tile == 21);
    CHECK(r.total_tiles == 22);
    SubresourceTiling s{};
    REQUIRE(subresource_tiling(t, r, 0, &s));
    CHECK((s.width_in_tiles == 4 && s.height_in_tiles == 4 && s.depth_in_tiles == 1 && s.start_tile == 0));
    REQUIRE(subresource_tiling(t, r, 2, &s));
    CHECK((s.width_in_tiles == 1 && s.start_tile == 20));
    REQUIRE(subresource_tiling(t, r, 3, &s));
    CHECK(s.start_tile == kPackedTile);
    CHECK_FALSE(subresource_tiling(t, r, 10, &s));
}

TEST_CASE("texture tiling: arrays repeat the per-slice tiles; a small 1D texture is all packed") {
    const TextureShape a{3, 256, 256, 3, 2, 28}; // 2x2 + 1x1 tiles per slice, no packed mip
    ResourceTiling r{};
    REQUIRE(resource_tiling(a, &r));
    CHECK(r.tiles_per_slice == 5);
    CHECK(r.total_tiles == 15);
    SubresourceTiling s{};
    REQUIRE(subresource_tiling(a, r, 2 /* slice 1, mip 0 */, &s));
    CHECK(s.start_tile == 5);
    REQUIRE(subresource_tiling(a, r, 5 /* slice 2, mip 1 */, &s));
    CHECK(s.start_tile == 14);
    const TextureShape one{2, 128, 1, 1, 1, 65}; // the title's call (boot s12): 128 texels of A8
    REQUIRE(resource_tiling(one, &r));
    CHECK((r.packed.standard_mips == 0 && r.packed.packed_mips == 1 && r.packed.tiles_for_packed_mips == 1));
    CHECK(r.total_tiles == 1);
}

TEST_CASE("dxgi formats: Xbox extensions 116-120 have sizes, 118 is depth-stencil") {
    CHECK(format_info(116).bytes == 4);
    CHECK(format_info(117).bytes == 4);
    CHECK((format_info(118).bytes == 4 && format_info(118).depth_stencil));
    CHECK((format_info(119).bytes == 4 && !format_info(119).depth_stencil));
    CHECK(format_info(120).bytes == 4);
    CHECK(format_info(121).bytes == 0); // not described: still refused
    CHECK(format_info(114).bytes == 0);
}
