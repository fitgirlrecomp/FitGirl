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
    // each level from the next 512-byte multiple, fit in one tile. Order (the console's): the
    // packed tile, mip 2, mip 1, mip 0.
    const TextureShape t{3, 512, 512, 1, 10, 28};
    ResourceTiling r{};
    REQUIRE(resource_tiling(t, &r));
    CHECK(r.packed.standard_mips == 3);
    CHECK(r.packed.packed_mips == 7);
    CHECK(r.packed.tiles_for_packed_mips == 1);
    CHECK(r.packed.start_tile == 0);
    CHECK(r.total_tiles == 22);
    SubresourceTiling s{};
    REQUIRE(subresource_tiling(t, r, 0, &s));
    CHECK((s.width_in_tiles == 4 && s.height_in_tiles == 4 && s.depth_in_tiles == 1 && s.start_tile == 6));
    REQUIRE(subresource_tiling(t, r, 2, &s));
    CHECK((s.width_in_tiles == 1 && s.start_tile == 1));
    REQUIRE(subresource_tiling(t, r, 1, &s));
    CHECK((s.width_in_tiles == 2 && s.start_tile == 2));
    REQUIRE(subresource_tiling(t, r, 3, &s));
    CHECK(s.start_tile == kPackedTile);
    CHECK_FALSE(subresource_tiling(t, r, 10, &s));
}

TEST_CASE("texture tiling: arrays repeat the per-slice tiles; a small 1D texture is all packed") {
    const TextureShape a{3, 256, 256, 3, 2, 28}; // 1x1 (mip 1) + 2x2 (mip 0) tiles per slice
    ResourceTiling r{};
    REQUIRE(resource_tiling(a, &r));
    CHECK(r.tiles_per_slice == 5);
    CHECK(r.total_tiles == 15);
    SubresourceTiling s{};
    REQUIRE(subresource_tiling(a, r, 2 /* slice 1, mip 0 */, &s));
    CHECK(s.start_tile == 6);
    REQUIRE(subresource_tiling(a, r, 5 /* slice 2, mip 1 */, &s));
    CHECK(s.start_tile == 10);
    const TextureShape one{2, 128, 1, 1, 1, 65}; // the title's call (boot s12): 128 texels of A8
    REQUIRE(resource_tiling(one, &r));
    CHECK((r.packed.standard_mips == 0 && r.packed.packed_mips == 1 && r.packed.tiles_for_packed_mips == 1));
    CHECK(r.total_tiles == 1);
}

TEST_CASE("texture tiling: smallest mips first (ttdb_graphics record 381, boot 20261130T160144Z-v1)") {
    // 512x512 BC7 array of 32, 10 mips: tiles of 256x256 texels. Per slice: the packed mips 2..9
    // (1 tile), mip 1 (1 tile), mip 0 (2x2). The pack stores the packed mips of all slices, then
    // mip 1, then mip 0; the title reads mip 1 of slice s at (start * 32 + s) tiles.
    const TextureShape t{3, 512, 512, 32, 10, 98};
    ResourceTiling r{};
    REQUIRE(resource_tiling(t, &r));
    CHECK((r.standard_mips == 2 && r.packed.tiles_for_packed_mips == 1 && r.packed.start_tile == 0));
    CHECK(r.tiles_per_slice == 6);
    SubresourceTiling s{};
    REQUIRE(subresource_tiling(t, r, 1 /* slice 0, mip 1 */, &s));
    CHECK((s.width_in_tiles == 1 && s.start_tile == 1));
    REQUIRE(subresource_tiling(t, r, 0 /* slice 0, mip 0 */, &s));
    CHECK((s.width_in_tiles == 2 && s.height_in_tiles == 2 && s.start_tile == 2));
    REQUIRE(subresource_tiling(t, r, 10 * 3 /* slice 3, mip 0 */, &s));
    CHECK(s.start_tile == 3 * 6 + 2);
}

TEST_CASE("texture tiling: the mip tail is addrlib's (story000 ttdb_vfx record 14, boot t12-xglayout)") {
    // 2048x1024 BC7, 9 mips: tiles of 64x64 blocks. Mip 3 (256x128 texels = 64x32 blocks) is
    // smaller than a tile in height but wider than half a tile: a standard mip of 1 tile, not
    // packed. Mips 4..8 (32x16 blocks and less) are the tail, 1 tile. 32 + 8 + 2 + 1 + 1 = 44 tiles,
    // the pack's footprint; the base level the title reads (tail + mip 3) is the pack's 2-tile
    // zlib chunk. The old rule packed mip 3: 43 tiles, a 1-tile read of that chunk, int3.
    const TextureShape t{3, 2048, 1024, 1, 9, 99};
    ResourceTiling r{};
    REQUIRE(resource_tiling(t, &r));
    CHECK((r.standard_mips == 4 && r.packed.packed_mips == 5 && r.packed.tiles_for_packed_mips == 1));
    CHECK(r.total_tiles == 44);
    SubresourceTiling s{};
    REQUIRE(subresource_tiling(t, r, 3, &s));
    CHECK((s.width_in_tiles == 1 && s.height_in_tiles == 1 && s.start_tile == 1));
    REQUIRE(subresource_tiling(t, r, 2, &s));
    CHECK((s.width_in_tiles == 2 && s.start_tile == 2));
    REQUIRE(subresource_tiling(t, r, 0, &s));
    CHECK((s.width_in_tiles == 8 && s.height_in_tiles == 4 && s.start_tile == 12));
    REQUIRE(subresource_tiling(t, r, 4, &s));
    CHECK(s.start_tile == kPackedTile);
}

TEST_CASE("texture tiling: a single mip has no tail (ttdb_peds_3_3 record 3616, boot t14-feature)") {
    // 4x2048 BC1, 1 mip: 1x512 blocks of 8 bytes, tiles of 128x64 blocks: 1 x 8 tiles, standard.
    // The old rule packed it (narrower than a tile): 1 tile, read as 1 tile of the pack's 8.
    const TextureShape t{3, 4, 2048, 1, 1, 71};
    ResourceTiling r{};
    REQUIRE(resource_tiling(t, &r));
    CHECK((r.standard_mips == 1 && r.packed.packed_mips == 0 && r.packed.tiles_for_packed_mips == 0));
    CHECK(r.total_tiles == 8);
    SubresourceTiling s{};
    REQUIRE(subresource_tiling(t, r, 0, &s));
    CHECK((s.width_in_tiles == 1 && s.height_in_tiles == 8 && s.start_tile == 0));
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
