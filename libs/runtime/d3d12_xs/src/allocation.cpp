// ID3D12Device::GetResourceAllocationInfo (device slot 25, public order): the size and alignment
// of memory that can hold a resource. The title (exe+0x140343e60 .. 0x1403441a7) uses the public
// small-resource pattern: for a small texture that is not a render target or depth buffer it
// asks with Alignment = 4096 and keeps the answer only if the returned alignment is 4096;
// otherwise it asks again with Alignment = 0. It stops (int3) on a size of 4 GiB or more. It
// then places the resource in memory it allocates itself, so the size bounds what the title may
// write there.
//
// The console answers with the size of the AMD tiled layout. This layer does not compute that
// layout; it estimates it:
//   buffers: width rounded up to 64 KiB;
//   textures: every subresource on its own, each dimension rounded up to a power of two when
//     the resource has mips, then up to the 64 KiB swizzle block of its element size (2D or 3D
//     block shapes), times samples; depth formats count 8 bytes per element (depth plus a
//     stencil plane); the total rounded up to 64 KiB.
// Alignment: 64 KiB for everything (so the title's small-resource request falls back to 0).
// The size must be neither small nor large: the title sub-allocates committed render targets
// from a fixed budget and asserts on the result (exe+0x14247ad10: 64 MiB, or 82 MiB when the
// registry ConsoleMode is 0x60, for its full-screen targets; at most 2 MiB may stay unused, and
// an overrun hits an int3 in its bump allocator at exe+0x1456a2a60). A first estimate that added
// an eighth for compression metadata overran it (boot rtv1: 2 x 37.7 MiB > 64 MiB). Without it,
// two 3840x2160 RGBA8 targets take 2 x 31.875 MiB, 0.25 MiB under the budget. Mipmapped and
// MSAA sizes are not checked against anything yet (ASSUMED). Unknown formats stop with a
// diagnostic.
//
// Return: D3D12_RESOURCE_ALLOCATION_INFO (16 bytes) through the hidden pointer in rcx, `this` in
// rdx; visibleMask, count, descs follow. An invalid desc gives SizeInBytes = UINT64_MAX, as
// D3D12 does.
#include <rt/diag.hpp>

#include "formats.hpp"
#include "objects.hpp"

namespace d3d {
namespace {

using rt::Line;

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
uint32_t log2_exact(uint32_t v) {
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
Block block_2d(uint32_t bytes) {
    switch (bytes) {
    case 1: return {256, 256, 1};
    case 2: return {256, 128, 1};
    case 4: return {128, 128, 1};
    case 8: return {128, 64, 1};
    default: return {64, 64, 1}; // 12 and 16
    }
}
Block block_3d(uint32_t bytes) {
    switch (bytes) {
    case 1: return {64, 32, 32};
    case 2: return {32, 32, 32};
    case 4: return {32, 32, 16};
    case 8: return {32, 16, 16};
    default: return {16, 16, 16};
    }
}

// Estimated size of one resource; 0 when the desc is invalid or the format unknown.
uint64_t bound_bytes(const ResourceDesc& d, bool* unknown_format) {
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
    const uint32_t mips = d.mip_levels == 0 ? 1 + log2_exact(pow2_up(static_cast<uint32_t>(
                                                      d.width > d.height ? d.width : d.height)))
                                            : d.mip_levels;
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

struct AllocationInfo {
    uint64_t size;
    uint64_t alignment;
};

} // namespace

uint64_t resource_bound_bytes(const ResourceDesc& desc) {
    bool unknown = false;
    return bound_bytes(desc, &unknown);
}

void* get_resource_allocation_info(void* ret, uint32_t visible_mask, uint32_t count,
                                   const ResourceDesc* descs, void* caller) {
    auto* out = static_cast<AllocationInfo*>(ret);
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    uint64_t total = 0;
    bool invalid = descs == nullptr || count == 0;
    for (uint32_t i = 0; !invalid && i < count; ++i) {
        bool unknown = false;
        const uint64_t b = bound_bytes(descs[i], &unknown);
        if (unknown) {
            Line()
                .str("d3d12_xs.dll: GetResourceAllocationInfo: unknown DXGI format")
                .kv("format", descs[i].format)
                .emit();
            rt::stub("d3d12_xs.dll", "ID3D12Device::GetResourceAllocationInfo(format)", caller,
                     descs[i].format, descs[i].dimension, descs[i].width, descs[i].height);
        }
        invalid = b == 0;
        total = align_up(total, k64K) + b;
    }
    *out = invalid ? AllocationInfo{~0ull, 0} : AllocationInfo{total, k64K};
    if (rt::should_log(n, 32)) {
        Line l;
        l.str("d3d12_xs.dll: GetResourceAllocationInfo #")
            .dec(n)
            .kv("mask", visible_mask)
            .kv("count", count);
        if (descs != nullptr && count > 0)
            l.kv("dim", descs[0].dimension)
                .kv("align_in", descs[0].alignment)
                .kv("width", descs[0].width)
                .kv("height", descs[0].height)
                .kv("depth_or_array", descs[0].depth_or_array_size)
                .kv("mips", descs[0].mip_levels)
                .kv("format", descs[0].format)
                .kv("samples", descs[0].sample_count)
                .kv("layout", descs[0].layout)
                .kv("flags", descs[0].flags);
        l.kv("size", out->size).kv("alignment", out->alignment)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
    }
    return ret;
}

} // namespace d3d
