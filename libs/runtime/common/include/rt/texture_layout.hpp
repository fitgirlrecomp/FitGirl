// The layer's own layout of texture data inside a resource's memory (ADR-0002 follow-up).
//
// On the console, XG's texture computer copies linear texel data into the AMD tiled layout. Here
// xg_xs.dll (our implementation) copies it into this linear layout instead, and d3d12_xs reads
// the same layout when it uploads to the host image: no AMD swizzle is needed for data the title
// writes through XG. Both sides use this header, so they cannot disagree.
//
// Layout: subresources in D3D order (index = mip + slice * mips; for 3D textures one subresource
// per mip holding every depth slice), each starting at a multiple of 256 bytes (the T# base
// address unit, rt/rdna_descriptors.hpp); rows of elements
// (4x4 blocks for BC formats) packed tightly (row pitch = row bytes: a Vulkan buffer-to-image
// copy takes any row length); depth slices of a 3D mip one after another. It never exceeds the
// size d3d12_xs reports for the resource (GetResourceAllocationInfo, rt/resource_size.hpp), which
// pads the large mips to whole blocks and packs the small ones into one block, the console's
// mip tail (tests/test_texture_layout.cpp; a first version with 256-byte row pitches did exceed
// it for narrow 3D textures, and 512-byte subresource offsets did for mip tails of a full
// block: 64x128 RGBA8 with a full chain, 4 KiB blocks).
//
// Pure and freestanding (<stdint.h> and rt/dxgi_formats.hpp only); unit-tested natively.
#pragma once

#include <stdint.h>

#include <rt/dxgi_formats.hpp>

namespace rt {

struct TextureShape {
    uint32_t dimension; // D3D12_RESOURCE_DIMENSION: 2/3/4 texture 1D/2D/3D
    uint64_t width;
    uint32_t height;
    uint16_t depth_or_array_size;
    uint16_t mip_levels; // 0: full chain
    uint32_t format;     // DXGI_FORMAT
};

struct SubresourceLayout {
    uint64_t offset;      // from the start of the resource memory
    uint32_t row_pitch;   // bytes between rows of elements
    uint32_t rows;        // rows of elements (blocks for BC formats)
    uint32_t row_bytes;   // bytes of element data in one row
    uint32_t depth;       // depth slices (1 unless 3D)
    uint64_t slice_pitch; // bytes between depth slices
    uint64_t bytes;       // bytes of this subresource (slice_pitch * depth)
};

namespace texture_layout_detail {
constexpr uint64_t align_up(uint64_t v, uint64_t a) {
    return (v + a - 1) & ~(a - 1);
}
constexpr uint32_t max1(uint64_t v) {
    return v == 0 ? 1u : static_cast<uint32_t>(v);
}
} // namespace texture_layout_detail

constexpr uint32_t mip_count(const TextureShape& t) {
    if (t.mip_levels != 0)
        return t.mip_levels;
    uint64_t m = t.width > t.height ? t.width : t.height;
    if (t.dimension == 4 && t.depth_or_array_size > m)
        m = t.depth_or_array_size;
    uint32_t n = 1;
    while (m > 1) {
        m >>= 1;
        ++n;
    }
    return n;
}

constexpr uint32_t subresource_count(const TextureShape& t) {
    const uint32_t slices = t.dimension == 4 ? 1u : texture_layout_detail::max1(t.depth_or_array_size);
    return mip_count(t) * slices;
}

// The layout of one mip level of one slice (no offset).
constexpr bool mip_layout(const TextureShape& t, uint32_t mip, SubresourceLayout* out) {
    using namespace texture_layout_detail;
    const FormatInfo f = format_info(t.format);
    if (f.bytes == 0 || t.width == 0 || t.height == 0 || t.dimension < 2 || t.dimension > 4)
        return false;
    const uint32_t w = max1(t.width >> mip), h = t.dimension == 2 ? 1u : max1(t.height >> mip);
    const uint32_t d = t.dimension == 4 ? max1(uint64_t{t.depth_or_array_size} >> mip) : 1u;
    const uint32_t elements_x = (w + f.block - 1) / f.block, rows = (h + f.block - 1) / f.block;
    out->row_bytes = elements_x * f.bytes;
    out->row_pitch = out->row_bytes;
    out->rows = rows;
    out->depth = d;
    out->slice_pitch = uint64_t{out->row_pitch} * rows;
    out->bytes = out->slice_pitch * d;
    out->offset = 0;
    return true;
}

// Layout of subresource `index`; false for an unknown format, a bad shape or index.
constexpr bool subresource_layout(const TextureShape& t, uint32_t index, SubresourceLayout* out) {
    using namespace texture_layout_detail;
    const uint32_t mips = mip_count(t);
    if (index >= subresource_count(t))
        return false;
    uint64_t offset = 0;
    for (uint32_t i = 0;; ++i) {
        SubresourceLayout l{};
        if (!mip_layout(t, i % mips, &l))
            return false;
        offset = align_up(offset, 256);
        if (i == index) {
            *out = l;
            out->offset = offset;
            return true;
        }
        offset += l.bytes;
    }
}

// Bytes the whole layout takes; 0 when it cannot be computed.
constexpr uint64_t layout_bytes(const TextureShape& t) {
    const uint32_t n = subresource_count(t);
    SubresourceLayout last{};
    if (n == 0 || !subresource_layout(t, n - 1, &last))
        return 0;
    return last.offset + last.bytes;
}

} // namespace rt
