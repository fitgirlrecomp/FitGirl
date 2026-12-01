// Tiled-resource description of a texture (public D3D12 contract of GetResourceTiling): 64 KiB
// tiles, the standard tile shapes, packed mips. No Windows, no CRT: used by xg_xs.dll and by the
// native unit tests.
//
// Tile shapes (D3D12 standard 64 KiB shapes, in texels; BC formats: 4x4 blocks of 8 or 16
// bytes count as one element):
//   1D: 65536 / bytes texels wide.
//   2D, single sample: 1 B 256x256, 2 B 256x128, 4 B 128x128, 8 B 128x64, 16 B 64x64 elements.
//   3D: 1 B 64x32x32, 2 B 32x32x32, 4 B 32x32x16, 8 B 32x16x16, 16 B 16x16x16 elements.
// Packed mips: D3D12 leaves which mips are packed and how many tiles they take to the
// implementation. 2D textures: GFX10 addrlib's mip tail (see resource_tiling; checked on all 57
// RDS5 packs of the package by tools/ttdb-resource-sizes), one tile; none for a single mip. 1D and
// 3D textures (HYPOTHESIS, no pack evidence): a mip is packed when it is
// smaller than one tile in any dimension, and from the first such mip on every mip is packed;
// the packed mips of one array slice take ceil(their linear bytes / 64 KiB) tiles (at least 1).
// Tile order: array slice by slice; in a slice the packed tiles first, then the standard mips
// from the smallest to mip 0 (the console's AMD order: mip 0 last). Evidence: the title's ttdb
// packs store a texture level by level in the order of the start tiles it gets here (exe+0x1403441f0
// keeps start tile 0 for the packed mips), and their compressed chunks line up with this order
// only: ttdb_graphics record 381 (512x512x32 BC7) holds the packed mips of the 32 slices, then mip
// 1, then mip 0; with mip 0 first the title read mip 1 inside mip 0's chunks and its read planner
// stopped (int3 exe+0x144ffd879, boot 20261130T160144Z-v1). tools/ttdb-resource-sizes checks
// every level-streamed texture of the packs. Slices stay slice-major (slice s from s *
// tiles_per_slice): the title reads only slice 0's start tiles and stores total tiles / slices
// (exe+0x1403441f0), apparently as the slice stride of the resource's memory (INFERRED, not traced
// for slices other than 0), while its packs are
// stored level-major (start(L) * slices + s * tiles(L)), which is the pack's order, not the
// resource's. A packed subresource's tiling is {0, 0, 0, D3D12_PACKED_TILE}.
#pragma once

#include <stdint.h>

#include <rt/texture_layout.hpp>

namespace rt {

struct TileShape {
    uint32_t width, height, depth; // in texels
};
struct PackedMipInfo { // D3D12_PACKED_MIP_INFO
    uint8_t standard_mips, packed_mips;
    uint32_t tiles_for_packed_mips;
    uint32_t start_tile;
};
struct SubresourceTiling { // D3D12_SUBRESOURCE_TILING
    uint32_t width_in_tiles;
    uint16_t height_in_tiles, depth_in_tiles;
    uint32_t start_tile;
};
static_assert(sizeof(PackedMipInfo) == 12 && sizeof(SubresourceTiling) == 12 && sizeof(TileShape) == 12);
constexpr uint32_t kPackedTile = 0xffffffffu;
constexpr uint64_t kTileBytes = 65536;

namespace texture_tiling_detail {
constexpr uint32_t div_up(uint64_t a, uint64_t b) {
    return static_cast<uint32_t>((a + b - 1) / b);
}
constexpr uint32_t mip_dim(uint64_t v, uint32_t mip) {
    const uint64_t m = v >> mip;
    return m == 0 ? 1u : static_cast<uint32_t>(m);
}
} // namespace texture_tiling_detail

// The standard tile shape; false for an unknown format, a buffer or MSAA (not handled).
constexpr bool tile_shape(const TextureShape& t, TileShape* out) {
    const FormatInfo f = format_info(t.format);
    if (f.bytes == 0 || (f.bytes & (f.bytes - 1)) != 0 || f.bytes > 16)
        return false;
    unsigned log = 0;
    while ((1u << log) < f.bytes)
        ++log; // 0..4 for 1..16 bytes
    if (t.dimension == 2) {
        *out = {static_cast<uint32_t>(kTileBytes / f.bytes) * f.block, 1, 1};
        return true;
    }
    if (t.dimension == 3) {
        constexpr uint32_t w[5] = {256, 256, 128, 128, 64}, h[5] = {256, 128, 128, 64, 64};
        *out = {w[log] * f.block, h[log] * f.block, 1};
        return true;
    }
    if (t.dimension == 4) {
        constexpr uint32_t w[5] = {64, 32, 32, 32, 16}, h[5] = {32, 32, 32, 16, 16},
                           d[5] = {32, 32, 16, 16, 16};
        *out = {w[log] * f.block, h[log] * f.block, d[log]};
        return true;
    }
    return false;
}

struct ResourceTiling {
    uint32_t total_tiles = 0;
    PackedMipInfo packed{};
    TileShape shape{};
    uint32_t mips = 0, slices = 0, standard_mips = 0;
    uint32_t tiles_per_slice = 0;
};

// The tiling of the whole resource; false when it cannot be described.
constexpr bool resource_tiling(const TextureShape& t, ResourceTiling* out) {
    using namespace texture_tiling_detail;
    ResourceTiling r{};
    if (!tile_shape(t, &r.shape))
        return false;
    r.mips = mip_count(t);
    r.slices = t.dimension == 4 ? 1u : (t.depth_or_array_size == 0 ? 1u : t.depth_or_array_size);
    if (r.mips == 0 || r.mips > 16)
        return false;
    uint32_t standard_tiles = 0;
    uint64_t packed_bytes = 0;
    bool packing = false;
    // 2D textures: GFX10 addrlib's mip tail (the rule rt/resource_size.hpp sizes with on
    // vulkan/compat; the 2D tile shape is its 64 KiB thin block): a mip and the ones after it are
    // packed once it fits half a block in width and a block in height, in elements, and at most
    // 12 mips remain; the tail is one tile. A single-mip texture has no tail: its mip is standard,
    // padded to whole tiles (ttdb_peds_3_3 record 3616, 4x2048 BC1 streamed as one level: 8 tiles,
    // the old rule packed it into 1 and the title read 1 tile of an 8-tile zlib chunk, int3
    // exe+0x144ffd879, boot t14-feature). The "smaller than a tile in any dimension" rule packed
    // 256x128 BC7 mip 3 of a 2048x1024 texture: 43 tiles where the pack holds 44, the base level
    // read as 1 tile of a 2-tile zlib chunk (story000 ttdb_vfx record 14, int3 exe+0x144ffd879, boot
    // t12-xglayout). tools/ttdb-resource-sizes checks this on every pack.
    const FormatInfo f = format_info(t.format);
    const bool addrlib_tail = t.dimension == 3;
    const uint32_t ew0 = div_up(t.width, f.block), eh0 = div_up(t.height, f.block);
    const uint32_t tile_w = r.shape.width / f.block, tile_h = r.shape.height / f.block;
    for (uint32_t m = 0; m < r.mips; ++m) {
        const uint32_t w = mip_dim(t.width, m), h = t.dimension == 2 ? 1u : mip_dim(t.height, m),
                       d = t.dimension == 4 ? mip_dim(t.depth_or_array_size, m) : 1u;
        if (addrlib_tail) {
            const uint32_t ew = div_up(ew0, 1u << m), eh = div_up(eh0, 1u << m); // addrlib ShiftCeil
            packing = packing || (r.mips > 1 && ew <= tile_w / 2 && eh <= tile_h && r.mips - m <= 12);
        } else {
            packing = packing || w < r.shape.width || h < r.shape.height || d < r.shape.depth;
        }
        if (packing && addrlib_tail) {
            packed_bytes = kTileBytes; // the tail is one block
        } else if (packing) {
            SubresourceLayout l{};
            if (!mip_layout(t, m, &l))
                return false;
            packed_bytes += l.bytes;
        } else {
            ++r.standard_mips;
            standard_tiles += addrlib_tail ? div_up(div_up(ew0, 1u << m), tile_w) * div_up(div_up(eh0, 1u << m), tile_h)
                                           : div_up(w, r.shape.width) * div_up(h, r.shape.height) *
                                                 div_up(d, r.shape.depth);
        }
    }
    const uint32_t packed_tiles = packed_bytes == 0 ? 0 : div_up(packed_bytes, kTileBytes);
    r.tiles_per_slice = standard_tiles + packed_tiles;
    const uint64_t total = uint64_t{r.tiles_per_slice} * r.slices;
    if (total > 0xffffffffu)
        return false;
    r.total_tiles = static_cast<uint32_t>(total);
    r.packed = PackedMipInfo{static_cast<uint8_t>(r.standard_mips),
                             static_cast<uint8_t>(r.mips - r.standard_mips), packed_tiles, 0};
    *out = r;
    return true;
}

// The tiling of subresource `index` (mip + slice * mips).
constexpr bool subresource_tiling(const TextureShape& t, const ResourceTiling& r, uint32_t index,
                                  SubresourceTiling* out) {
    using namespace texture_tiling_detail;
    if (index >= r.mips * r.slices)
        return false;
    const uint32_t mip = index % r.mips, slice = index / r.mips;
    if (mip >= r.standard_mips) {
        *out = {0, 0, 0, kPackedTile};
        return true;
    }
    // After the slice's packed tiles and the standard mips smaller than this one.
    uint32_t start = slice * r.tiles_per_slice + r.packed.tiles_for_packed_mips;
    for (uint32_t m = r.standard_mips; m-- > mip;) {
        const uint32_t w = mip_dim(t.width, m), h = t.dimension == 2 ? 1u : mip_dim(t.height, m),
                       d = t.dimension == 4 ? mip_dim(t.depth_or_array_size, m) : 1u;
        const uint32_t tw = div_up(w, r.shape.width), th = div_up(h, r.shape.height),
                       td = div_up(d, r.shape.depth);
        if (m == mip) {
            *out = {tw, static_cast<uint16_t>(th), static_cast<uint16_t>(td), start};
            return true;
        }
        start += tw * th * td;
    }
    return false;
}

} // namespace rt
