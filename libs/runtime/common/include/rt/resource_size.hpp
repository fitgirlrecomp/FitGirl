// The size this layer reports for a resource (GetResourceAllocationInfo) and reserves for a
// committed one: an estimate of the console's AMD tiled size (see libs/runtime/d3d12_xs/src/
// allocation.cpp for the evidence and its limits). Pure and freestanding, shared with the native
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
    bool small = false; // 4 KiB swizzle blocks and alignment (small_resource below)
};

// D3D12 small-resource placement (D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT): a texture asked
// for with Alignment = 4096 that is neither a render target nor a depth-stencil buffer (flags
// ALLOW_RENDER_TARGET 0x1, ALLOW_DEPTH_STENCIL 0x2) and has one sample. The title asks only when
// its own tile-padded estimate is at most 512 KiB (exe+0x14034410a) and keeps the 4 KiB answer.
// The console's own acceptance rule is not known; this layer accepts every such request
// (HYPOTHESIS), and sizes the texture with 4 KiB blocks.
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
constexpr uint32_t pow2_up(uint32_t v) {
    uint32_t p = 1;
    while (p < v)
        p <<= 1;
    return p;
}
constexpr uint32_t log2_exact(uint32_t v) {
    uint32_t n = 0;
    while ((1u << n) < v)
        ++n;
    return n;
}

struct Block {
    uint32_t w, h, d;
};
// 64 KiB swizzle block shape in elements, by element size (the D3D12 64KB standard-swizzle
// shapes, which have the same element counts as the AMD 64 KiB modes).
constexpr Block block_2d(uint32_t bytes) {
    switch (bytes) {
    case 1: return {256, 256, 1};
    case 2: return {256, 128, 1};
    case 4: return {128, 128, 1};
    case 8: return {128, 64, 1};
    default: return {64, 64, 1}; // 12 and 16
    }
}
// 4 KiB block shapes: the 64 KiB shapes with a sixteenth of the elements (D3D12 4KB standard
// swizzle; the AMD 4 KiB modes have the same element counts).
constexpr Block block_2d_4k(uint32_t bytes) {
    switch (bytes) {
    case 1: return {64, 64, 1};
    case 2: return {64, 32, 1};
    case 4: return {32, 32, 1};
    case 8: return {32, 16, 1};
    default: return {16, 16, 1};
    }
}
constexpr Block block_3d_4k(uint32_t bytes) {
    switch (bytes) {
    case 1: return {16, 16, 16};
    case 2: return {16, 8, 16};
    case 4: return {8, 8, 16};
    case 8: return {8, 8, 8};
    default: return {8, 4, 8};
    }
}
constexpr Block block_3d(uint32_t bytes) {
    switch (bytes) {
    case 1: return {64, 32, 32};
    case 2: return {32, 32, 32};
    case 4: return {32, 32, 16};
    case 8: return {32, 16, 16};
    default: return {16, 16, 16};
    }
}

// Estimated size of one resource; 0 when the desc is invalid or the format unknown.
} // namespace resource_size_detail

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
    const uint64_t block_bytes = d.small ? 4096 : k64K;
    // Full chain (mips 0): as many levels as the largest dimension needs, depth included for 3D,
    // the same count rt/texture_layout.hpp uses (rounded up to a power of two: never fewer).
    uint64_t largest = d.width > d.height ? d.width : d.height;
    if (is_3d && d.depth_or_array_size > largest)
        largest = d.depth_or_array_size;
    const uint32_t mips =
        d.mip_levels == 0 ? 1 + log2_exact(pow2_up(static_cast<uint32_t>(largest))) : d.mip_levels;
    const uint32_t layers = is_3d ? 1 : (d.depth_or_array_size == 0 ? 1 : d.depth_or_array_size);
    const uint32_t depth0 = is_3d ? (d.depth_or_array_size == 0 ? 1 : d.depth_or_array_size) : 1;
    const uint32_t samples = d.sample_count == 0 ? 1 : d.sample_count;
    // One plane of `bytes`-byte elements, per layer. The mips at least one block in every
    // dimension are padded to whole blocks; from the first mip smaller than a block in some
    // dimension on, the mips are packed together (the AMD mip tail; the D3D12 "packed mips" of
    // rt/texture_tiling.hpp): their tight bytes, each from a 512-byte boundary as in the linear
    // layout, rounded up to whole blocks. Padding each small mip to its own block overstated
    // mipmapped and 3D textures up to 69 times (boot s14). 1D textures (dimension 2) use a row
    // of one block's bytes.
    auto plane = [&](uint32_t bytes) -> uint64_t {
        const Block blk = d.dimension == 2 ? Block{static_cast<uint32_t>(block_bytes / bytes), 1, 1}
                          : d.small       ? (is_3d ? block_3d_4k(bytes) : block_2d_4k(bytes))
                                          : (is_3d ? block_3d(bytes) : block_2d(bytes));
        uint64_t sum = 0, tail = 0;
        bool packing = false;
        for (uint32_t m = 0; m < mips; ++m) {
            uint32_t w = static_cast<uint32_t>(d.width >> m), h = d.height >> m, z = depth0 >> m;
            w = w == 0 ? 1 : w;
            h = h == 0 ? 1 : h;
            z = z == 0 ? 1 : z;
            // Elements (blocks of 4x4 texels for BC formats).
            w = (w + f.block - 1) / f.block;
            h = d.dimension == 2 ? 1 : (h + f.block - 1) / f.block;
            packing = packing || w < blk.w || h < blk.h || (is_3d && z < blk.d);
            if (packing) {
                tail += align_up(uint64_t{w} * h * z * bytes, 512);
                continue;
            }
            if (mips > 1) {
                w = pow2_up(w);
                h = pow2_up(h);
                z = pow2_up(z);
            }
            const uint64_t ew = align_up(w, blk.w), eh = align_up(h, blk.h),
                           ez = is_3d ? align_up(z, blk.d) : 1;
            sum += ew * eh * ez * bytes;
        }
        return sum + align_up(tail, block_bytes);
    };
    // Depth formats: a depth plane plus an 8-bit stencil plane when there is stencil (they were
    // counted as one 8-byte element: D32_S8 render targets came out 8 / 5 of their planes and
    // pushed the title's transient render-target pool over its budget, boot s14).
    const DepthPlanes dp = depth_planes(d.format);
    uint64_t total = dp.depth_bytes != 0 ? plane(dp.depth_bytes) + (dp.stencil ? plane(1) : 0)
                                         : plane(f.bytes);
    total *= samples;
    total *= layers;
    return align_up(total, block_bytes);
}


} // namespace rt
