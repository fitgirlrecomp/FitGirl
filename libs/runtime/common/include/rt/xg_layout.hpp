// XGTextureAddressComputer::GetResourceLayout (console vtable slot 2) answered in the layer's
// linear texture layout (rt/texture_layout.hpp), the layout CopyIntoSubresource writes and
// d3d12_xs reads back. Pure and freestanding (<stdint.h> only); unit-tested natively
// (tests/test_xg_layout.cpp).
//
// What is VERIFIED from the title's own use (exe+0x145121980 copies 0x6c8 bytes of the layout it
// gets; exe+0x1451217c3 reads, for mip m, the 0x70-byte record at 0x38 + m * 0x70):
//   record +0x00 u64  bytes of the mip (the title maps [offset, offset + size))
//   record +0x08 u64  byte offset of the mip from the start of the resource
//   record +0x10 u64  bytes of one 2D slice of the mip
//   record +0x1c u32  row pitch in bytes (handed to the Bink video decoder as BufferPitch)
// 0x6c8 = 0x38 + 15 * 0x70: a header, then 15 mip records (XG_MAX_MIP_LEVELS).
// HYPOTHESES (public XG layout names, field order not observed in use): header +0x00 u64 total
// bytes, +0x08 u64 base alignment, +0x10 u32 mip levels, +0x14 u32 planes, +0x20 u64 plane bytes,
// +0x28 u64 plane base offset, +0x30 u32 bytes per element; record +0x18 u32 pitch in pixels,
// +0x20 alignment, +0x24 padded width, +0x28 padded height, +0x2c padded depth/array size,
// +0x30 width, +0x34 height, +0x38 depth/array size (elements), +0x3c sample count,
// +0x40 tile mode (0 = linear here).
#pragma once

#include <stdint.h>

#include <rt/texture_layout.hpp>

namespace rt {

inline constexpr uint32_t kXgLayoutBytes = 0x6c8, kXgMipRecord = 0x70, kXgMipBase = 0x38, kXgMaxMips = 15;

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
    if (total == 0 || f.bytes == 0 || mips == 0 || mips > kXgMaxMips)
        return false;
    for (uint32_t i = 0; i < kXgLayoutBytes; ++i)
        out[i] = 0;
    const bool volume = t.dimension == 4;
    const uint32_t slices = volume ? 1u : (t.depth_or_array_size != 0 ? t.depth_or_array_size : 1u);
    put64(out, 0x00, total);
    put64(out, 0x08, 256);
    put32(out, 0x10, mips);
    put32(out, 0x14, 1);
    put64(out, 0x20, total);
    put64(out, 0x28, 0);
    put32(out, 0x30, f.bytes);
    for (uint32_t m = 0; m < mips; ++m) {
        SubresourceLayout l{};
        if (!subresource_layout(t, m, &l)) // mip m of slice 0
            return false;
        uint8_t* r = out + kXgMipBase + m * kXgMipRecord;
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
