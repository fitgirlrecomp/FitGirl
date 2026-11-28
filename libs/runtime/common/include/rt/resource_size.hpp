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
};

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
    const uint32_t bytes = f.depth_stencil ? 8 : f.bytes;
    const bool is_3d = d.dimension == 4;
    const Block blk = is_3d ? block_3d(bytes) : block_2d(bytes);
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
    uint64_t total = 0;
    for (uint32_t m = 0; m < mips; ++m) {
        uint32_t w = static_cast<uint32_t>(d.width >> m), h = d.height >> m, z = depth0 >> m;
        w = w == 0 ? 1 : w;
        h = h == 0 ? 1 : h;
        z = z == 0 ? 1 : z;
        // Elements (blocks of 4x4 texels for BC formats).
        w = (w + f.block - 1) / f.block;
        h = (h + f.block - 1) / f.block;
        if (mips > 1) {
            w = pow2_up(w);
            h = pow2_up(h);
            z = pow2_up(z);
        }
        const uint64_t ew = align_up(w, blk.w), eh = align_up(h, blk.h),
                       ez = is_3d ? align_up(z, blk.d) : 1;
        total += ew * eh * ez * bytes * samples;
    }
    total *= layers;
    return align_up(total, k64K);
}


} // namespace rt
