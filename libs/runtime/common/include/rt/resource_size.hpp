// The size this layer reports for a resource (GetResourceAllocationInfo) and reserves for a
// committed one: the console's AMD tiled size, computed as GFX10 addrlib does (see
// libs/runtime/d3d12_xs/src/allocation.cpp for the evidence and its limits). Pure and freestanding, shared with the native
// tests (tests/test_texture_layout.cpp checks the layer's linear texture layout fits in it).
#pragma once

#include <stdint.h>

#include <rt/dxgi_formats.hpp>

namespace rt {

struct ResourceShape { // the D3D12_RESOURCE_DESC fields the estimate reads
    uint32_t dimension;
    uint64_t width;
    uint32_t height;
    uint16_t depth_or_array_size;
    uint16_t mip_levels;
    uint32_t format;
    uint32_t sample_count;
    bool small = false;  // asked for 4 KiB alignment (small_resource below; resource_alignment)
    uint32_t layout = 0; // D3D12_RESOURCE_DESC.Layout (console values: explicit_swizzle below)
};

// Console texture layouts 0x100 + an AMD addrlib swizzle mode (AddrSwizzleMode: 4..7 and 20..23
// the 4 KiB modes, 8..11, 16..19 and 24..27 the 64 KiB ones; ASSUMED from the values, see
// libs/runtime/xg/src/xg.cpp): the mode fixes the block size, whatever Alignment was asked for.
// The title writes 0x105 (SW_4KB_S) into the desc of its 3D LUTs and asks with Alignment 0:
// ttdb_graphics record 901, 256x32x8 R16_FLOAT, has the 0x40000 footprint of 4 KiB thick blocks
// (64 KiB ones give 0x80000, 4 KiB thin ones 0x20000; boot vulkan-rai12 allocall-headless, with
// D3D12XS_ALLOCINFO_LOG=1). Returns log2 of the block bytes (12 or 16), or 0 when the layout names
// no such mode: 0 / ROW_MAJOR, linear (0x100) and the 256-byte modes (0x101..0x103; 0x102 is also
// what xg_xs's XGSuggestSwizzleMode answers for a desc without a layout) keep the rules below
// (not modelled). `display` receives whether it is a D mode (thin even for a 3D texture).
constexpr uint32_t explicit_swizzle(uint32_t layout, bool* display) {
    *display = false;
    if (layout < 0x100 || layout > 0x11b)
        return 0;
    const uint32_t mode = layout - 0x100;
    *display = (mode & 3) == 2;
    if ((mode >= 4 && mode <= 7) || (mode >= 20 && mode <= 23))
        return 12;
    if ((mode >= 8 && mode <= 11) || (mode >= 16 && mode <= 19) || mode >= 24)
        return 16;
    return 0;
}

// D3D12 small-resource placement (D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT): a texture asked
// for with Alignment = 4096 that is neither a render target nor a depth-stencil buffer (flags
// ALLOW_RENDER_TARGET 0x1, ALLOW_DEPTH_STENCIL 0x2) and has one sample. The title asks only when
// its own tile-padded estimate is at most 512 KiB (exe+0x14034410a) and keeps the 4 KiB answer.
// Whether the request is granted depends on the size as well (resource_alignment below).
constexpr bool small_resource(uint32_t dimension, uint64_t alignment, uint32_t flags,
                              uint32_t sample_count) {
    return dimension >= 2 && dimension <= 4 && alignment == 4096 && (flags & 0x3) == 0 &&
           sample_count <= 1;
}

namespace resource_size_detail {
constexpr uint64_t k64K = 64 << 10;

constexpr uint64_t align_up(uint64_t v, uint64_t a) {
    return (v + a - 1) & ~(a - 1);
}
constexpr uint32_t log2_up(uint32_t v) {
    uint32_t n = 0;
    while ((1u << n) < v)
        ++n;
    return n;
}
constexpr uint32_t shift_ceil(uint64_t v, uint32_t s) { // AMD addrlib ShiftCeil, at least 1
    const uint64_t r = (v + (uint64_t{1} << s) - 1) >> s;
    return r == 0 ? 1u : static_cast<uint32_t>(r);
}

struct Block {
    uint32_t w, h, d;
};
// Swizzle block shapes in elements for a block of 2^log2_block bytes (4 KiB: 12, 64 KiB: 16), as
// AMD addrlib computes them for GFX10 (Lib::ComputeThinBlockDimension, single sample, and
// Lib::ComputeThickBlockDimension, src/amd/addrlib/src/core/addrlib2.cpp in Mesa). 12-byte
// elements take the 16-byte shapes. Thin: 2D textures and arrays; thick: 3D textures.
constexpr Block block_thin(uint32_t bytes, uint32_t log2_block) {
    const uint32_t elements = log2_block - log2_up(bytes), log2_w = (elements + 1) / 2;
    return {1u << log2_w, 1u << (elements - log2_w), 1};
}
constexpr Block block_thick(uint32_t bytes, uint32_t log2_block) {
    constexpr Block k1K[] = {{16, 8, 8}, {8, 8, 8}, {8, 8, 4}, {8, 4, 4}, {4, 4, 4}}; // Block1K_3d
    const Block b = k1K[log2_up(bytes)];
    const uint32_t amp = (log2_block - 10) / 3, rest = (log2_block - 10) % 3;
    return {b.w << amp, b.h << (amp + rest / 2), b.d << (amp + (rest != 0 ? 1 : 0))};
}

// The mip-tail rule of GFX10 addrlib (Gfx10Lib::ComputeSurfaceInfoMacroTiled): a mip level and
// those after it are packed into one block (per block-depth of slices) once the level fits the
// tail dimensions (Lib::GetMipTailDim: half the block in one dimension) and at most
// GetMaxNumMipsInTail levels remain. Only mipmapped textures have a tail.
constexpr Block tail_dims(Block b, bool thick, uint32_t log2_block) {
    if (!thick)
        b.w >>= 1;
    else if (log2_block % 3 == 0)
        b.h >>= 1;
    else if (log2_block % 3 == 1)
        b.w >>= 1;
    else
        b.d >>= 1;
    return b;
}
constexpr uint32_t max_mips_in_tail(uint32_t log2_block, bool thick) {
    const uint32_t e = thick ? log2_block - (log2_block - 8) / 3 : log2_block;
    return e <= 11 ? 1 + (1u << (e - 9)) : e - 4;
}

} // namespace resource_size_detail

// Alignment the console grants: 4 KiB for a small-resource request (ResourceShape::small) whose
// mip 0 of one slice (one depth slice for 3D) fits 16 4 KiB tiles of its thin block shape, as
// the D3D12 small-placement rule; 64 KiB otherwise, and then 64 KiB blocks size the texture.
// Title packs: a 1024x128 BC7 texture asked for small takes 0x40000 (64 KiB blocks), not the
// 0x20000 of 4 KiB blocks; the three 3D textures in them (32x32x32, 32x64x32 RGBA16F and
// 256x32x8 R16_FLOAT, whose pack data has the 16-deep 4 KiB block's empty half) take 4 KiB
// blocks (tools/ttdb-resource-sizes on nexus/progression, with 3D records read as 3D: the
// descriptor's type field, bits 54-55, is 1 for exactly these three). At run time the title asks
// for them with layout 0x105 and Alignment 0: an explicit swizzle mode's block size is the
// alignment (explicit_swizzle). 0 for an invalid desc or an unknown format.
constexpr uint64_t resource_alignment(const ResourceShape& d) {
    using namespace resource_size_detail;
    if (d.dimension == 1)
        return k64K;
    const FormatInfo f = format_info(d.format);
    if (d.dimension < 2 || d.dimension > 4 || d.width == 0 || d.height == 0 || f.bytes == 0)
        return 0;
    bool display = false;
    if (const uint32_t log2_block = explicit_swizzle(d.layout, &display); log2_block != 0)
        return uint64_t{1} << log2_block;
    if (!d.small)
        return k64K;
    const uint32_t bytes = depth_planes(d.format).depth_bytes != 0 ? depth_planes(d.format).depth_bytes : f.bytes;
    const uint64_t ew = (d.width + f.block - 1) / f.block;
    const uint64_t eh = d.dimension == 2 ? 1 : (d.height + f.block - 1) / f.block;
    const Block b = d.dimension == 2 ? Block{4096 / bytes, 1, 1} : block_thin(bytes, 12);
    return ((ew + b.w - 1) / b.w) * ((eh + b.h - 1) / b.h) <= 16 ? 4096 : k64K;
}

// Estimated size of one resource; 0 when the desc is invalid or the format unknown.
constexpr uint64_t resource_bound_bytes(const ResourceShape& d, bool* unknown_format) {
    using namespace resource_size_detail;
    *unknown_format = false;
    if (d.dimension == 1)
        return d.width == 0 ? 0 : align_up(d.width, k64K);
    if (d.dimension < 2 || d.dimension > 4 || d.width == 0 || d.height == 0)
        return 0;
    const FormatInfo f = format_info(d.format);
    if (f.bytes == 0) {
        *unknown_format = true;
        return 0;
    }
    const bool is_3d = d.dimension == 4;
    bool display = false;
    const bool explicit_mode = explicit_swizzle(d.layout, &display) != 0;
    // Thick blocks hold whole depth slices; a 3D texture in an explicit 4 / 64 KiB D mode is thin
    // (addrlib IsThick: 3D and not a display swizzle), its depth slices laid out as array slices
    // (ASSUMED: no title resource seen).
    const bool thick = is_3d && !(explicit_mode && display);
    const uint64_t block_bytes = resource_alignment(d);
    const uint32_t log2_block = block_bytes == 4096 ? 12 : 16;
    // Full chain (mips 0): as many levels as the largest dimension needs, depth included for 3D,
    // the same count rt/texture_layout.hpp uses (rounded up to a power of two: never fewer).
    uint64_t largest = d.width > d.height ? d.width : d.height;
    if (is_3d && d.depth_or_array_size > largest)
        largest = d.depth_or_array_size;
    const uint32_t mips =
        d.mip_levels == 0 ? 1 + log2_up(static_cast<uint32_t>(largest)) : d.mip_levels;
    const uint32_t layers = is_3d ? 1 : (d.depth_or_array_size == 0 ? 1 : d.depth_or_array_size);
    const uint32_t depth0 = is_3d ? (d.depth_or_array_size == 0 ? 1 : d.depth_or_array_size) : 1;
    const uint32_t samples = d.sample_count == 0 ? 1 : d.sample_count;
    // One plane of `bytes`-byte elements, all layers: GFX10 addrlib's surface size
    // (Gfx10Lib::ComputeSurfaceInfoMacroTiled). Each level outside the mip tail is padded to
    // whole blocks; the tail is one block. A 3D texture's levels each count the block-padded
    // depth of mip 0 (thick blocks hold whole depth slices). Mip dimensions are in elements
    // (4x4 texel blocks for BC formats), halved rounding up (ShiftCeil). Checked against all
    // 87993 resources of the title's ttdb packs: every size equals the pack's footprint. MSAA
    // block shapes (fewer elements per block) are not modelled: samples multiply (ASSUMED).
    // 1D textures (dimension 2) keep a row of one block's bytes with the older packing rule
    // (not checked against anything).
    auto plane = [&](uint32_t bytes) -> uint64_t {
        const uint32_t ew0 = static_cast<uint32_t>((d.width + f.block - 1) / f.block);
        if (d.dimension == 2) {
            const uint32_t bw = static_cast<uint32_t>(block_bytes / bytes);
            uint64_t sum = 0, tail = 0;
            bool packing = false;
            for (uint32_t m = 0; m < mips; ++m) {
                const uint32_t w = shift_ceil(ew0, m);
                packing = packing || w < bw;
                if (packing)
                    tail += align_up(uint64_t{w} * bytes, 512);
                else
                    sum += align_up(w, bw) * bytes;
            }
            return (sum + align_up(tail, block_bytes)) * layers;
        }
        const uint32_t eh0 = (d.height + f.block - 1) / f.block;
        const Block blk = thick ? block_thick(bytes, log2_block) : block_thin(bytes, log2_block);
        const uint64_t slices = thick ? align_up(depth0, blk.d) : is_3d ? depth0 : layers;
        if (mips == 1)
            return align_up(ew0, blk.w) * align_up(eh0, blk.h) * bytes * slices;
        const Block tail = tail_dims(blk, thick, log2_block);
        const uint32_t tail_mips = max_mips_in_tail(log2_block, thick);
        uint64_t chain = 0; // bytes of one slice (one depth slice for 3D) of every level
        for (uint32_t m = 0; m < mips; ++m) {
            const uint32_t w = shift_ceil(ew0, m), h = shift_ceil(eh0, m);
            if (w <= tail.w && h <= tail.h && mips - m <= tail_mips) {
                chain += block_bytes / blk.d;
                break;
            }
            chain += align_up(w, blk.w) * align_up(h, blk.h) * bytes;
        }
        return chain * slices;
    };
    // Depth formats: a depth plane plus an 8-bit stencil plane when there is stencil (they were
    // counted as one 8-byte element: D32_S8 render targets came out 8 / 5 of their planes and
    // pushed the title's transient render-target pool over its budget, boot s14).
    const DepthPlanes dp = depth_planes(d.format);
    uint64_t total = dp.depth_bytes != 0 ? plane(dp.depth_bytes) + (dp.stencil ? plane(1) : 0)
                                         : plane(f.bytes);
    total *= samples;
    return align_up(total, block_bytes);
}

} // namespace rt
