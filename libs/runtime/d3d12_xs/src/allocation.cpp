// ID3D12Device::GetResourceAllocationInfo (device slot 25, public order): the size and alignment
// of memory that can hold a resource. The title (exe+0x140343e60 .. 0x1403441a7) uses the public
// small-resource pattern: for a small texture that is not a render target or depth buffer it
// asks with Alignment = 4096 and keeps the answer only if the returned alignment is 4096;
// otherwise it asks again with Alignment = 0. It stops (int3) on a size of 4 GiB or more. It
// then places the resource in memory it allocates itself, so the size bounds what the title may
// write there.
//
// The console answers with the size of the AMD tiled layout, which this layer computes as GFX10
// addrlib does (rt/resource_size.hpp):
//   buffers: width rounded up to 64 KiB;
//   textures: the levels padded to whole swizzle blocks of their element size (thin blocks for
//     2D, thick for 3D), the small levels packed into one block (the mip tail), times slices
//     and samples; depth formats count a depth plane plus a stencil plane; the total rounded up
//     to the alignment. The title reads a pack texture of exactly this many bytes, and its read
//     planner stops (int3 exe+0x144ffd879) when that is not the pack's footprint: the sizes
//     equal the footprints of all 87993 resources of its ttdb packs (tools/ttdb-resource-sizes).
// Alignment: 64 KiB, except a small-resource request (rt::small_resource: Alignment 4096 on a
// single-sample texture that is no render target or depth buffer) whose mip 0 of one slice fits
// 16 4 KiB tiles (rt::resource_alignment), answered with 4 KiB and sized with 4 KiB blocks; the
// title then keeps the answer, and asks again with Alignment 0 for a 64 KiB one. A desc whose
// Layout names a 4 KiB or 64 KiB AMD swizzle mode (0x100 + mode, rt::explicit_swizzle) gets that
// block size and alignment whatever it asked: the title's 3D LUTs come with 0x105 (SW_4KB_S) and
// Alignment 0, and their pack footprints are 4 KiB thick blocks (ttdb_graphics record 901,
// 256x32x8 R16_FLOAT: 0x40000; 64 KiB blocks answered 0x80000). Answering
// 64 KiB to all small requests made the title's group of 642 resources need 0x2d2d0000 bytes
// against its 0x2c600000 budget (assert at exe+0x142473e86, boot s13).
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
//
// Console slot 108 = GetResourceAllocationInfo1 (ASSUMED from the call, exe+0x140abfe07: the same
// return convention, mask 1, count 1, descs, then an infos1 pointer, and the same small-resource
// check on Alignment == 4096 and the 4 GiB assert as for slot 25). infos1, when not null,
// receives per resource D3D12_RESOURCE_ALLOCATION_INFO1 {Offset, Alignment, SizeInBytes}, with
// the offsets of the same 64 KiB-aligned packing the total uses.
#include <rt/diag.hpp>

#include <rt/resource_size.hpp>

extern "C" __declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
#include "objects.hpp"

namespace d3d {
namespace {

using rt::Line;

rt::ResourceShape shape(const ResourceDesc& d) {
    return {d.dimension, d.width, d.height, d.depth_or_array_size, d.mip_levels, d.format, d.sample_count,
            rt::small_resource(d.dimension, d.alignment, d.flags, d.sample_count), d.layout};
}

uint64_t bound_bytes(const ResourceDesc& d, bool* unknown_format) {
    return rt::resource_bound_bytes(shape(d), unknown_format);
}

constexpr uint64_t k64K = 64 << 10;
constexpr uint64_t align_up(uint64_t v, uint64_t a) {
    return (v + a - 1) & ~(a - 1);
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
                                   const ResourceDesc* descs, void* caller, void* infos1_out) {
    struct Info1 {
        uint64_t offset, alignment, size;
    };
    auto* infos1 = static_cast<Info1*>(infos1_out);
    auto* out = static_cast<AllocationInfo*>(ret);
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    uint64_t total = 0, max_align = 4096;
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
        const uint64_t align = invalid ? k64K : rt::resource_alignment(shape(descs[i]));
        if (align > max_align)
            max_align = align;
        const uint64_t offset = align_up(total, align);
        if (infos1 != nullptr)
            infos1[i] = invalid ? Info1{~0ull, 0, ~0ull} : Info1{offset, align, b};
        total = offset + b;
    }
    *out = invalid ? AllocationInfo{~0ull, 0} : AllocationInfo{align_up(total, max_align), max_align};
    // D3D12XS_ALLOCINFO_LOG=1 (diagnostic): every call, for memory-accounting analysis.
    static constinit int log_all = 0;
    if (log_all == 0) {
        char v[4] = {};
        log_all = GetEnvironmentVariableA("D3D12XS_ALLOCINFO_LOG", v, sizeof v) == 1 && v[0] == '1' ? 2 : 1;
    }
    if (log_all == 2 || rt::should_log(n, 32)) {
        Line l;
        l.str(infos1 != nullptr ? "d3d12_xs.dll: GetResourceAllocationInfo1 #"
                                : "d3d12_xs.dll: GetResourceAllocationInfo #")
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
