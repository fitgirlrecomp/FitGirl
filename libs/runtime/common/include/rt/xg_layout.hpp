// XGTextureAddressComputer::GetResourceLayout (console vtable slot 2) answered in the layer's
// linear texture layout (rt/texture_layout.hpp), the layout CopyIntoSubresource writes and
// d3d12_xs reads back. Pure and freestanding (<stdint.h> only); unit-tested natively
// (tests/test_xg_layout.cpp).
//
// What is VERIFIED from the title's own use: exe+0x145121980 passes a 0x1b40-byte buffer and copies
// plane k's 0x6c8 bytes from buffer + 0x18 + k * 0x6c8 (exe+0x145121a9d); exe+0x1451217c3 reads, for
// mip m, the 0x70-byte record at plane + 0x38 + m * 0x70 (an earlier version put plane 0 at 0 and
// the title read alignment as the offset and the height as the pitch, boot c22). The texture lock
// (exe+0x145121a84, boot t11: a stack layout gave it a 1.0f row pitch and it wrote 11 GiB past the
// texture) and the readback object (exe+0x140979c9f) use the same buffer; the lock also reads
//   plane  +0x10 u64  array-slice stride (exe+0x145121854 multiplies it by the array slice)
//   record +0x00 u64  bytes of the mip (the title maps [offset, offset + size))
//   record +0x08 u64  byte offset of the mip from the start of the resource
//   record +0x10 u64  bytes of one 2D slice of the mip
//   record +0x1c u32  row pitch in bytes (handed to the Bink video decoder as BufferPitch)
// A plane is 0x6c8 = 0x38 + 15 * 0x70 bytes: a header, then 15 mip records (XG_MAX_MIP_LEVELS);
// the layout is 0x18 + 4 planes + a dimension dword = 0x1b40 (the title's buffer size).
// HYPOTHESES (public XG layout names, field order not observed in use): resource +0x00 u64 total
// bytes, +0x08 u64 base alignment, +0x10 u32 mip levels, +0x14 u32 planes, +0x1b38 u32
// dimension; plane +0x08 u64 bytes, +0x18 u64 base alignment, +0x20 u32
// bytes per element; record +0x18 u32 pitch in pixels,
// +0x20 alignment, +0x24 padded width, +0x28 padded height, +0x2c padded depth/array size,
// +0x30 width, +0x34 height, +0x38 depth/array size (elements), +0x3c sample count,
// +0x40 tile mode (0 = linear here). Alignments are 256, the linear layout's subresource alignment.
// Depth formats have no layout here: their data lives in Vulkan images, not in the linear layout
// (CopyIntoSubresource refuses them too), so describing it would let the title write memory
// d3d12_xs never reads.
#pragma once

#include <stdint.h>

#include <rt/texture_layout.hpp>

namespace rt {

inline constexpr uint32_t kXgLayoutBytes = 0x1b40, kXgPlaneBase = 0x18, kXgPlaneBytes = 0x6c8,
                          kXgMipRecord = 0x70, kXgMipBase = 0x38, kXgMaxMips = 15, kXgDimension = 0x1b38;

namespace xg_layout_detail {
constexpr void put32(uint8_t* p, uint32_t off, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i)
        p[off + i] = static_cast<uint8_t>(v >> (8 * i));
}
constexpr void put64(uint8_t* p, uint32_t off, uint64_t v) {
    for (unsigned i = 0; i < 8; ++i)
        p[off + i] = static_cast<uint8_t>(v >> (8 * i));
}
} // namespace xg_layout_detail

// Fills `out` (kXgLayoutBytes) for `t`; false (nothing written) when the shape has no layout.
constexpr bool xg_resource_layout(const TextureShape& t, uint8_t* out) {
    using namespace xg_layout_detail;
    const uint64_t total = layout_bytes(t);
    const FormatInfo f = format_info(t.format);
    const uint32_t mips = mip_count(t);
    if (total == 0 || f.bytes == 0 || mips == 0 || mips > kXgMaxMips || depth_planes(t.format).depth_bytes != 0)
        return false;
    for (uint32_t i = 0; i < kXgLayoutBytes; ++i)
        out[i] = 0;
    const bool volume = t.dimension == 4;
    const uint32_t slices = volume ? 1u : (t.depth_or_array_size != 0 ? t.depth_or_array_size : 1u);
    // Array slices repeat the mip chain at a fixed stride: the offset of slice 1, mip 0 (every
    // subresource starts at a multiple of 256), or the whole resource when there is one slice.
    SubresourceLayout slice1{};
    const uint64_t slice_stride = slices > 1 && subresource_layout(t, mips, &slice1)
                                      ? slice1.offset
                                      : texture_layout_detail::align_up(total, 256);
    put64(out, 0x00, total);
    put64(out, 0x08, 256);
    put32(out, 0x10, mips);
    put32(out, 0x14, 1);
    put32(out, kXgDimension, t.dimension);
    uint8_t* plane = out + kXgPlaneBase;
    put64(plane, 0x08, total);
    put64(plane, 0x10, slice_stride);
    put64(plane, 0x18, 256);
    put32(plane, 0x20, f.bytes);
    for (uint32_t m = 0; m < mips; ++m) {
        SubresourceLayout l{};
        if (!subresource_layout(t, m, &l)) // mip m of slice 0
            return false;
        uint8_t* r = plane + kXgMipBase + m * kXgMipRecord;
        const uint32_t elements_per_row = l.row_bytes / f.bytes;
        put64(r, 0x00, l.bytes);
        put64(r, 0x08, l.offset);
        put64(r, 0x10, l.slice_pitch);
        put32(r, 0x18, l.row_pitch / f.bytes * f.block);
        put32(r, 0x1c, l.row_pitch);
        put32(r, 0x20, 256);
        put32(r, 0x24, l.row_pitch / f.bytes);
        put32(r, 0x28, l.rows);
        put32(r, 0x2c, volume ? l.depth : slices);
        put32(r, 0x30, elements_per_row);
        put32(r, 0x34, l.rows);
        put32(r, 0x38, volume ? l.depth : slices);
        put32(r, 0x3c, 1);
        put32(r, 0x40, 0);
    }
    return true;
}

} // namespace rt
