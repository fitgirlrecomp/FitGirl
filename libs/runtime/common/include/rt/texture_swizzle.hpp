// The console's AMD tiled texture layouts (GFX10 addrlib swizzle modes), so d3d12_xs can read a
// texture whose memory holds the console layout instead of the layer's linear one
// (rt/texture_layout.hpp). Pure and freestanding; shared by d3d12_xs (T# encoding in views.cpp,
// the GPU detile pass in graphics.cpp) and the native tests.
//
// Why: the title's ttdb packs hold texture data in the console layout, and the title reads it
// unchanged into the resource's memory. Evidence (tools out of tree, RAI-26): every 2D texture
// record of the 57 packs, decompressed, is a bit-interleave of element coordinates with no pipe /
// bank XOR, and exactly one of these two:
//   - SW_4KB_S: every level-streamed texture (267133 records), and the whole-read ones the console
//     places in 4 KiB (small resources, rt::resource_alignment), e.g. 128x128 BC7 UI icons;
//   - SW_64KB_D: the whole-read textures placed in 64 KiB, e.g. the 512x512 BC1 UI cards.
// A brute-force search over all monotone x/y bit orders, scored by the smoothness of the decoded
// image, found these patterns independently before they were matched to addrlib's tables; with
// the layout below, every level of a mipmapped texture (tail included) decodes to the image its
// neighbours downscale to (ttdb_maps_0_7 record 1, 128x128 BC1 x6 mips; lighting record 0, 512x512
// BC7 x8 mips).
//
// Layout (addrlib Gfx10Lib::ComputeSurfaceInfoMacroTiled / ComputeSurfaceAddrFromCoordMacroTiled,
// thin 2D, one sample, non-XOR modes): array slices one after another, `slice_bytes` apart. In a
// slice: the mip tail block first (when the texture has one), then the levels outside it from the
// smallest to mip 0, each a row-major grid of whole blocks. An element's offset in its block is
// the swizzle pattern: address bit b takes bit k of x or y (or is a bit of the byte in the
// element). The levels in the tail share its one block: level i sits at fixed element coordinates
// inside it (tail_x / tail_y), addressed with the same pattern. Mip extents are in elements (4x4
// blocks for BC formats), halved rounding up (ShiftCeil), as rt/resource_size.hpp sizes them.
//
// Pattern tables: AMD addrlib src/amd/addrlib/src/gfx10/gfx10SwizzlePattern.h (Mesa, MIT; the
// 1-pipe entries, which XOR-free modes share for every pipe count), SW_64K_S and SW_64K_D; the
// 4 KiB modes are their first 12 bits.
#pragma once

#include <stdint.h>

#include <rt/dxgi_formats.hpp>
#include <rt/resource_size.hpp>
#include <rt/texture_layout.hpp>

namespace rt {

// AMD AddrSwizzleMode values, as T# SW_MODE and console D3D12_RESOURCE_DESC.Layout - 0x100.
enum : uint32_t { kSwLinear = 0, kSw4KbS = 5, kSw4KbD = 6, kSw64KbS = 9, kSw64KbD = 10 };

namespace texture_swizzle_detail {
// Address bit sources: 0 a bit of the byte inside the element, 0x10 | k bit k of x, 0x20 | k of y.
constexpr uint8_t x0 = 0x10, x1 = 0x11, x2 = 0x12, x3 = 0x13, x4 = 0x14, x5 = 0x15, x6 = 0x16, x7 = 0x17;
constexpr uint8_t y0 = 0x20, y1 = 0x21, y2 = 0x22, y3 = 0x23, y4 = 0x24, y5 = 0x25, y6 = 0x26, y7 = 0x27;
constexpr uint8_t kPatterns[2][5][16] = {
    { // SW_64K_S (SW_4K_S: bits 0-11)
     {x0, x1, x2, x3, y0, y1, y2, y3, y4, x4, y5, x5, y6, x6, y7, x7}, // 1-byte elements
     {0, x0, x1, x2, y0, y1, y2, x3, y3, x4, y4, x5, y5, x6, y6, x7},  // 2-byte elements
     {0, 0, x0, x1, y0, y1, y2, x2, y3, x3, y4, x4, y5, x5, y6, x6},   // 4-byte elements
     {0, 0, 0, x0, y0, y1, x1, x2, y2, x3, y3, x4, y4, x5, y5, x6},    // 8-byte elements
     {0, 0, 0, 0, y0, y1, x0, x1, y2, x2, y3, x3, y4, x4, y5, x5}},    // 16-byte elements
    { // SW_64K_D (SW_4K_D: bits 0-11)
     {x0, x1, x2, y1, y0, y2, x3, y3, y4, x4, y5, x5, y6, x6, y7, x7},
     {0, x0, x1, x2, y0, y1, y2, x3, y3, x4, y4, x5, y5, x6, y6, x7},
     {0, 0, x0, x1, y0, y1, y2, x2, y3, x3, y4, x4, y5, x5, y6, x6},
     {0, 0, 0, x0, y0, x1, x2, y1, y2, x3, y3, x4, y4, x5, y5, x6},
     {0, 0, 0, 0, x0, y0, x1, y1, y2, x2, y3, x3, y4, x4, y5, x5}},
};
// addrlib Block256_2d: the 256-byte block in elements, for the mip tail coordinates.
constexpr uint32_t kBlock256W[5] = {16, 16, 8, 8, 4}, kBlock256H[5] = {16, 8, 8, 4, 4};
constexpr uint32_t shift_ceil(uint32_t v, uint32_t s) {
    const uint32_t r = static_cast<uint32_t>((uint64_t{v} + (uint64_t{1} << s) - 1) >> s);
    return r == 0 ? 1u : r;
}
} // namespace texture_swizzle_detail

struct TiledLevel {
    uint64_t offset;        // from the slice start: the level's first block (the tail block: 0)
    uint32_t pitch_blocks;  // blocks per row of the level's block grid
    uint32_t width, height; // extent in elements
    bool in_tail;
    uint32_t tail_x, tail_y; // element coordinates of the level inside the tail block
};
struct TiledLayout {
    uint32_t mode;           // kSw4KbS / kSw4KbD / kSw64KbS / kSw64KbD
    uint32_t log2_block;     // 12 or 16
    uint32_t element_log2;   // 0..4 (1..16-byte elements)
    uint32_t block_w, block_h; // block extent in elements
    uint32_t mips, slices;
    uint64_t slice_bytes;    // bytes between array slices
    uint8_t pattern[16];     // address bit sources (texture_swizzle_detail), log2_block of them used
    TiledLevel levels[16];
};

// The layout of a thin 2D texture (dimension 3, one sample, every mip of the resource: the tail
// depends on the full count) in `mode`; false for another mode, dimension, an element size that
// is not a power of two up to 16 bytes, or more than 16 mips.
constexpr bool tiled_layout(const TextureShape& t, uint32_t mode, TiledLayout* out) {
    using namespace texture_swizzle_detail;
    const FormatInfo f = format_info(t.format);
    const bool small = mode == kSw4KbS || mode == kSw4KbD;
    if ((!small && mode != kSw64KbS && mode != kSw64KbD) || t.dimension != 3 || f.bytes == 0 ||
        f.bytes > 16 || (f.bytes & (f.bytes - 1)) != 0 || t.width == 0 || t.height == 0)
        return false;
    TiledLayout r{};
    r.mode = mode;
    r.log2_block = small ? 12 : 16;
    while ((1u << r.element_log2) < f.bytes)
        ++r.element_log2;
    const uint32_t elements_log2 = r.log2_block - r.element_log2, w_log2 = (elements_log2 + 1) / 2;
    r.block_w = 1u << w_log2;
    r.block_h = 1u << (elements_log2 - w_log2);
    r.mips = mip_count(t);
    r.slices = t.depth_or_array_size == 0 ? 1u : t.depth_or_array_size;
    if (r.mips > 16)
        return false;
    const bool display = mode == kSw4KbD || mode == kSw64KbD;
    for (uint32_t b = 0; b < 16; ++b)
        r.pattern[b] = b < r.log2_block ? kPatterns[display ? 1 : 0][r.element_log2][b] : 0;
    const uint64_t block_bytes = uint64_t{1} << r.log2_block;
    const uint32_t ew0 = static_cast<uint32_t>((t.width + f.block - 1) / f.block);
    const uint32_t eh0 = (t.height + f.block - 1) / f.block;
    // Gfx10Lib::GetMaxNumMipsInTail and Lib::GetMipTailDim (thin: half the block's width).
    const uint32_t tail_mips = r.log2_block <= 11 ? 1 + (1u << (r.log2_block - 9)) : r.log2_block - 4;
    const uint32_t tail_w = r.block_w >> 1, tail_h = r.block_h;
    uint32_t first_tail = r.mips;
    uint64_t sizes[16] = {};
    for (uint32_t i = 0; i < r.mips; ++i) {
        const uint32_t w = shift_ceil(ew0, i), h = shift_ceil(eh0, i);
        r.levels[i].width = w;
        r.levels[i].height = h;
        if (r.mips > 1 && w <= tail_w && h <= tail_h && r.mips - i <= tail_mips) {
            first_tail = i;
            break;
        }
        r.levels[i].pitch_blocks = (w + r.block_w - 1) / r.block_w;
        sizes[i] = uint64_t{r.levels[i].pitch_blocks} * ((h + r.block_h - 1) / r.block_h) * block_bytes;
    }
    uint64_t offset = first_tail < r.mips ? block_bytes : 0;
    for (uint32_t i = first_tail; i-- > 0;) {
        r.levels[i].offset = offset;
        offset += sizes[i];
    }
    r.slice_bytes = offset;
    for (uint32_t i = first_tail; i < r.mips; ++i) {
        const uint32_t m = tail_mips - 1 - (i - first_tail);
        const uint32_t at = m > 6 ? (16u << m) : (m << 8); // the level's byte offset in the tail
        uint32_t mx = 0, my = 0;
        for (uint32_t k = 0; k < 6; ++k) {
            mx |= ((at >> (9 + 2 * k)) & 1u) << k;
            my |= ((at >> (8 + 2 * k)) & 1u) << k;
        }
        if ((r.log2_block & 1) != 0) { // odd block sizes (not 4 / 64 KiB): kept as addrlib has it
            const uint32_t s = mx;
            mx = my;
            my = s;
            if ((r.element_log2 & 1) != 0) {
                my = (my << 1) | (mx & 1);
                mx >>= 1;
            }
        }
        r.levels[i].width = shift_ceil(ew0, i);
        r.levels[i].height = shift_ceil(eh0, i);
        r.levels[i].offset = 0;
        r.levels[i].pitch_blocks = 1;
        r.levels[i].in_tail = true;
        r.levels[i].tail_x = mx * kBlock256W[r.element_log2];
        r.levels[i].tail_y = my * kBlock256H[r.element_log2];
    }
    *out = r;
    return true;
}

// Byte offset, from the resource base, of element (x, y) of mip `mip` of array slice `slice`.
constexpr uint64_t tiled_offset(const TiledLayout& r, uint32_t mip, uint32_t slice, uint32_t x, uint32_t y) {
    const TiledLevel& l = r.levels[mip];
    const uint32_t cx = l.in_tail ? x + l.tail_x : x, cy = l.in_tail ? y + l.tail_y : y;
    const uint64_t block = l.in_tail ? 0 : uint64_t{y / r.block_h} * l.pitch_blocks + x / r.block_w;
    uint32_t in_block = 0;
    for (uint32_t b = 0; b < r.log2_block; ++b) {
        const uint8_t s = r.pattern[b];
        if (s != 0)
            in_block |= (((s >> 4) == 1 ? cx : cy) >> (s & 0xf) & 1u) << b;
    }
    return uint64_t{slice} * r.slice_bytes + l.offset + (block << r.log2_block) + in_block;
}

// The swizzle mode the console gives a texture resource, as the T# carries it; kSwLinear for the
// layer's own linear layout. `layout` is D3D12_RESOURCE_DESC.Layout, `alignment` the placement
// the layer grants (rt::resource_alignment), `flags` the desc's.
//   - Layout 0 (UNKNOWN): the console picks. Textures the GPU only reads take SW_4KB_S in 4 KiB
//     placements and SW_64KB_D in 64 KiB ones: what every whole-read ttdb texture is stored as
//     (see the header). Render targets, depth buffers and UAVs (flags 0x1, 0x2, 0x4) keep the
//     linear layout: the layer renders and writes them itself (their contents live in VkImages
//     or in the linear layout rt::encode_texture_uav describes).
//   - An explicit XOR-free 4 KiB / 64 KiB mode (0x105 SW_4KB_S, 0x106, 0x109, 0x10a SW_64KB_D):
//     that mode.
//   - 0x100 LINEAR and 0x101..0x103 (256-byte modes; 0x102 is what xg_xs's XGSuggestSwizzleMode
//     answers, and xg_xs's CopyIntoSubresource writes the linear layout for those): linear.
//   - Anything else (XOR modes, 3D, MSAA): linear, as before (not modelled).
constexpr uint32_t console_swizzle_mode(uint32_t dimension, uint32_t layout, uint64_t alignment,
                                        uint32_t flags, uint32_t sample_count) {
    if (dimension != 3 || sample_count > 1)
        return kSwLinear;
    if (layout == 0)
        return (flags & 0x7) != 0 ? kSwLinear : alignment == 4096 ? kSw4KbS : kSw64KbD;
    if (layout == 0x100 + kSw4KbS || layout == 0x100 + kSw4KbD || layout == 0x100 + kSw64KbS ||
        layout == 0x100 + kSw64KbD)
        return layout - 0x100;
    return kSwLinear;
}

// Bytes of the whole tiled resource (every slice).
constexpr uint64_t tiled_bytes(const TiledLayout& r) {
    return r.slice_bytes * r.slices;
}

} // namespace rt
