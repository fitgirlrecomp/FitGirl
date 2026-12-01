// RDNA2 resource descriptors (T#, V#) built from D3D12 shader-resource views, so a view call can
// leave in the descriptor heap the bytes the console GPU would read there. The title's SRV wrapper
// (exe+0x140164ee0) calls CreateShaderResourceView and then copies / writes back the descriptor
// bytes; its pixel shaders load T#s from tables it fills with those bytes (boot s15: the composite
// pass's PS f961cb1a loads its T# from table + 0x20, which held zeros while views wrote none).
//
// Field positions: the AMD RDNA2 ISA guide, table 45 (image resource descriptor), and data formats
// of table 47. They are the inverse of shader::rdna::describe_texture (the frontend's decoder):
// base address >> 8 [39:0], DATA_FORMAT [60:52], WIDTH - 1 [77:62], HEIGHT - 1 [93:78],
// RESOURCE_LEVEL [95] (1 on gfx10+), DST_SEL_X..W [107:96], BASE_LEVEL [111:108], LAST_LEVEL
// [115:112], SW_MODE [120:116] (0 linear), TYPE [127:124] (9 2D, 13 2D array), DEPTH [140:128]
// (2D array: layers - 1), BASE_ARRAY [156:144], MAX_MIP [167:164] (tiled views). Words 5-7 otherwise
// (metadata, compression) stay 0.
//
// Supported: Texture2D / Texture2DArray views of 2D resources with one sample, most detailed mip 0
// and first array slice 0, in the float-class formats of rdna_image_format (the decoder takes the
// same set), with the layer's linear texture layout (SW mode 0: what xg_xs reports to the title)
// or, for textures in the console's tiled layout, its swizzle mode (rt/texture_swizzle.hpp).
// Anything else returns false and the caller leaves the bytes zero (a null T#), counted: never an
// approximate descriptor.
#pragma once

#include <stdint.h>

#include "dxgi_formats.hpp"
#include "texture_layout.hpp"

namespace rt {

namespace rdna_detail {
inline void put(uint32_t* d, unsigned lo, unsigned width, uint32_t v) {
    for (unsigned b = 0; b < width; ++b) {
        const unsigned bit = lo + b;
        d[bit / 32] = (d[bit / 32] & ~(1u << (bit % 32))) | (((v >> b) & 1u) << (bit % 32));
    }
}
} // namespace rdna_detail

// Hardware data format and the dst_sel that gives the D3D channel c (0 R .. 3 A) of a DXGI
// format: 4..7 select the descriptor's X..W, 0 is zero, 1 is one.
struct RdnaImageFormat {
    uint32_t data_format;
    uint8_t channel_sel[4];
};
// GFX10 IMG_FORMAT numbers: Mesa src/amd/registers/gfx10-rsrc.json (GFX10_FORMAT, used for
// gfx10.3 too) and the PIPE_FORMAT mapping of src/amd/common/gfx10_format_table.py (Mesa main
// 34d4699a, 2026-11-30; MIT). AMD names list channels from the most significant bits, so
// R10G10B10A2 is 2_10_10_10 and R11G11B10_FLOAT is 10_11_11_FLOAT. Only float-class formats
// (UNORM, SNORM, FLOAT, SRGB, BC): an integer format needs a uint / sint SPIR-V image, which the
// translator does not emit, so those views stay null descriptors (counted by the census).
inline bool rdna_image_format(uint32_t dxgi, RdnaImageFormat* out) {
    constexpr uint8_t R = 4, G = 5, B = 6, A = 7, Z = 0, O = 1; // dst_sel X, Y, Z, W, 0, 1
    switch (dxgi) {
    case 2:
        *out = {77, {R, G, B, A}};
        return true; // R32G32B32A32_FLOAT: 32_32_32_32_FLOAT
    case 10:
        *out = {71, {R, G, B, A}};
        return true; // R16G16B16A16_FLOAT
    case 11:
        *out = {65, {R, G, B, A}};
        return true; // R16G16B16A16_UNORM
    case 13:
        *out = {66, {R, G, B, A}};
        return true; // R16G16B16A16_SNORM
    case 16:
        *out = {64, {R, G, Z, O}};
        return true; // R32G32_FLOAT
    case 24:
        *out = {50, {R, G, B, A}};
        return true; // R10G10B10A2_UNORM: 2_10_10_10_UNORM
    case 26:
        *out = {36, {R, G, B, O}};
        return true; // R11G11B10_FLOAT: 10_11_11_FLOAT
    case 28:
        *out = {56, {R, G, B, A}};
        return true; // R8G8B8A8_UNORM: 8_8_8_8_UNORM
    case 29:
        *out = {130, {R, G, B, A}};
        return true; // R8G8B8A8_UNORM_SRGB: 8_8_8_8_SRGB
    case 31:
        *out = {57, {R, G, B, A}};
        return true; // R8G8B8A8_SNORM
    case 34:
        *out = {29, {R, G, Z, O}};
        return true; // R16G16_FLOAT
    case 35:
        *out = {23, {R, G, Z, O}};
        return true; // R16G16_UNORM
    case 37:
        *out = {24, {R, G, Z, O}};
        return true; // R16G16_SNORM
    case 41:
        *out = {22, {R, Z, Z, O}};
        return true; // R32_FLOAT
    case 49:
        *out = {14, {R, G, Z, O}};
        return true; // R8G8_UNORM
    case 51:
        *out = {15, {R, G, Z, O}};
        return true; // R8G8_SNORM
    case 54:
        *out = {13, {R, Z, Z, O}};
        return true; // R16_FLOAT
    case 56:
        *out = {7, {R, Z, Z, O}};
        return true; // R16_UNORM
    case 58:
        *out = {8, {R, Z, Z, O}};
        return true; // R16_SNORM
    case 61:
        *out = {1, {R, Z, Z, O}};
        return true; // R8_UNORM
    case 63:
        *out = {2, {R, Z, Z, O}};
        return true; // R8_SNORM
    case 65:
        *out = {1, {Z, Z, Z, R}};
        return true; // A8_UNORM: the byte is alpha
    case 67:
        *out = {132, {R, G, B, O}};
        return true; // R9G9B9E5_SHAREDEXP: 5_9_9_9_FLOAT
    case 71:
        *out = {169, {R, G, B, A}};
        return true; // BC1_UNORM
    case 72:
        *out = {170, {R, G, B, A}};
        return true; // BC1_UNORM_SRGB
    case 74:
        *out = {171, {R, G, B, A}};
        return true; // BC2_UNORM
    case 75:
        *out = {172, {R, G, B, A}};
        return true; // BC2_UNORM_SRGB
    case 77:
        *out = {173, {R, G, B, A}};
        return true; // BC3_UNORM
    case 78:
        *out = {174, {R, G, B, A}};
        return true; // BC3_UNORM_SRGB
    case 80:
        *out = {175, {R, Z, Z, O}};
        return true; // BC4_UNORM
    case 81:
        *out = {176, {R, Z, Z, O}};
        return true; // BC4_SNORM
    case 83:
        *out = {177, {R, G, Z, O}};
        return true; // BC5_UNORM
    case 84:
        *out = {178, {R, G, Z, O}};
        return true; // BC5_SNORM
    case 87:
        *out = {56, {B, G, R, A}};
        return true; // B8G8R8A8_UNORM: bytes B, G, R, A are X..W
    case 88:
        *out = {56, {B, G, R, O}};
        return true; // B8G8R8X8_UNORM
    case 91:
        *out = {130, {B, G, R, A}};
        return true; // B8G8R8A8_UNORM_SRGB
    case 95:
        *out = {179, {R, G, B, O}};
        return true; // BC6H_UF16
    case 96:
        *out = {180, {R, G, B, O}};
        return true; // BC6H_SF16
    case 98:
        *out = {181, {R, G, B, A}};
        return true; // BC7_UNORM
    case 99:
        *out = {182, {R, G, B, A}};
        return true; // BC7_UNORM_SRGB
    default:
        return false;
    }
}

struct TextureSrv {
    uint64_t address;     // GPU virtual address of mip 0, layer 0 (256-byte aligned)
    uint32_t dxgi_format; // the view's format
    uint32_t width, height;
    uint32_t levels; // mip levels the view covers, from 0
    uint32_t layers; // 1 for a Texture2D view
    bool array;      // Texture2DArray view
    uint32_t mapping; // D3D12 Shader4ComponentMapping (0x1688: identity)
    // The console's tiled layout (rt/texture_swizzle.hpp), or 0: the layer's linear layout. A
    // tiled view starts at mip 0 / layer 0 of its resource, and MAX_MIP carries the resource's
    // mip count, which places its levels (the tail depends on it): T# SW_MODE [120:116] and
    // MAX_MIP [167:164] (gfx10-rsrc.json SQ_IMG_RSRC_WORD5 bits 4-7), as the console GPU reads.
    uint32_t sw_mode = 0;
    uint32_t resource_mips = 0; // tiled: the resource's mip count (>= levels, <= 16)
};

// Writes the T# of `v` into t[8]; false (t untouched) when the view is outside the subset above.
inline bool encode_texture_srv(const TextureSrv& v, uint32_t* t) {
    RdnaImageFormat f{};
    if ((v.address & 0xff) != 0 || (v.address >> 48) != 0 || !rdna_image_format(v.dxgi_format, &f) ||
        v.width == 0 || v.height == 0 || v.width > 0x10000 || v.height > 0x10000 || v.levels == 0 ||
        v.levels > 16 || v.layers == 0 || v.layers > 0x2000 || (!v.array && v.layers != 1) ||
        v.sw_mode > 31 || (v.sw_mode != 0 && (v.resource_mips < v.levels || v.resource_mips > 16)))
        return false;
    uint32_t sel[4];
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t m = (v.mapping >> (3 * i)) & 7;
        if (m > 5)
            return false;
        sel[i] = m < 4 ? f.channel_sel[m] : m == 4 ? 0 : 1;
    }
    uint32_t d[8] = {};
    using rdna_detail::put;
    const uint64_t a = v.address >> 8;
    d[0] = static_cast<uint32_t>(a);
    put(d, 32, 8, static_cast<uint32_t>(a >> 32));
    put(d, 52, 9, f.data_format);
    put(d, 62, 16, v.width - 1);
    put(d, 78, 16, v.height - 1);
    put(d, 95, 1, 1); // RESOURCE_LEVEL
    for (unsigned i = 0; i < 4; ++i)
        put(d, 96 + 3 * i, 3, sel[i]);
    put(d, 108, 4, 0);            // BASE_LEVEL
    put(d, 112, 4, v.levels - 1); // LAST_LEVEL
    put(d, 116, 5, v.sw_mode);    // SW_MODE: 0 linear
    put(d, 124, 4, v.array ? 13 : 9);
    if (v.array)
        put(d, 128, 13, v.layers - 1); // DEPTH: the last layer
    if (v.sw_mode != 0)
        put(d, 164, 4, v.resource_mips - 1); // MAX_MIP
    for (unsigned i = 0; i < 8; ++i)
        t[i] = d[i];
    return true;
}

// Storage (UAV) image formats: the float-class formats above plus the integer ones. A UAV is read
// and written by image_load / image_store, which the translator emulates by addressing the linear
// texel memory itself (no sampler, no typed SPIR-V image), so integer formats need nothing more.
// GFX10 IMG_FORMAT numbers as above (Mesa gfx10-rsrc.json): 8_UINT 5, 8_SINT 6, 16_UINT 11,
// 16_SINT 12, 8_8_UINT 18, 32_UINT 20, 32_SINT 21, 16_16_UINT 27, 8_8_8_8_UINT 60, 8_8_8_8_SINT 61,
// 32_32_UINT 62, 16_16_16_16_UINT 69, 32_32_32_32_UINT 75, 32_32_32_32_SINT 76.
inline bool rdna_storage_format(uint32_t dxgi, RdnaImageFormat* out) {
    constexpr uint8_t R = 4, G = 5, B = 6, A = 7, Z = 0, O = 1;
    switch (dxgi) {
    case 62:
        *out = {5, {R, Z, Z, O}};
        return true; // R8_UINT
    case 64:
        *out = {6, {R, Z, Z, O}};
        return true; // R8_SINT
    case 57:
        *out = {11, {R, Z, Z, O}};
        return true; // R16_UINT
    case 59:
        *out = {12, {R, Z, Z, O}};
        return true; // R16_SINT
    case 50:
        *out = {18, {R, G, Z, O}};
        return true; // R8G8_UINT
    case 42:
        *out = {20, {R, Z, Z, O}};
        return true; // R32_UINT
    case 43:
        *out = {21, {R, Z, Z, O}};
        return true; // R32_SINT
    case 36:
        *out = {27, {R, G, Z, O}};
        return true; // R16G16_UINT
    case 30:
        *out = {60, {R, G, B, A}};
        return true; // R8G8B8A8_UINT
    case 32:
        *out = {61, {R, G, B, A}};
        return true; // R8G8B8A8_SINT
    case 17:
        *out = {62, {R, G, Z, O}};
        return true; // R32G32_UINT
    case 12:
        *out = {69, {R, G, B, A}};
        return true; // R16G16B16A16_UINT
    case 3:
        *out = {75, {R, G, B, A}};
        return true; // R32G32B32A32_UINT
    case 4:
        *out = {76, {R, G, B, A}};
        return true; // R32G32B32A32_SINT
    default:
        return rdna_image_format(dxgi, out);
    }
}

// An unordered-access view of one mip of a texture as an RDNA2 storage T#: TYPE 8 (1D), 9 (2D),
// 13 (2D array: DEPTH = layers - 1) or 10 (3D: DEPTH = depth - 1), BASE_LEVEL = LAST_LEVEL = 0,
// identity channels, SW_MODE 0 (the layer's linear layout: rows packed tightly, depth slices / array
// layers one after another, rt/texture_layout.hpp), the address being that of the view's mip.
struct TextureUav {
    uint64_t address;     // GPU virtual address of the view's mip, layer / depth slice 0
    uint32_t dxgi_format;
    uint32_t type;        // 8 1D, 9 2D, 10 3D, 13 2D array
    uint32_t width, height, depth; // height 1 for 1D; depth: layers (2D array) or slices (3D), else 1
};
inline bool encode_texture_uav(const TextureUav& v, uint32_t* t) {
    RdnaImageFormat f{};
    if ((v.address & 0xff) != 0 || (v.address >> 48) != 0 || !rdna_storage_format(v.dxgi_format, &f) ||
        v.width == 0 || v.height == 0 || v.depth == 0 || v.width > 0x10000 || v.height > 0x10000 ||
        v.depth > 0x2000 || (v.type != 8 && v.type != 9 && v.type != 10 && v.type != 13) ||
        (v.type == 8 && v.height != 1) || ((v.type == 8 || v.type == 9) && v.depth != 1))
        return false;
    uint32_t d[8] = {};
    using rdna_detail::put;
    const uint64_t a = v.address >> 8;
    d[0] = static_cast<uint32_t>(a);
    put(d, 32, 8, static_cast<uint32_t>(a >> 32));
    put(d, 52, 9, f.data_format);
    put(d, 62, 16, v.width - 1);
    put(d, 78, 16, v.height - 1);
    put(d, 95, 1, 1); // RESOURCE_LEVEL
    for (unsigned i = 0; i < 4; ++i)
        put(d, 96 + 3 * i, 3, f.channel_sel[i]);
    put(d, 116, 5, 0); // SW_MODE: linear
    put(d, 124, 4, v.type);
    if (v.type == 10 || v.type == 13)
        put(d, 128, 13, v.depth - 1);
    for (unsigned i = 0; i < 8; ++i)
        t[i] = d[i];
    return true;
}

// A view of a 2D texture that starts past mip 0 or slice 0 (MostDetailedMip / FirstArraySlice),
// encoded as a standalone texture whose mip 0 / layer 0 is the view's first subresource: the
// decoder takes BASE_LEVEL / BASE_ARRAY 0 only. Exact in the layer's linear layout
// (rt/texture_layout.hpp), where every subresource starts at a 256-byte multiple from the
// resource base and its size depends on its own extent only, so a texture of the rebased size
// lays out the view's subresources at the same relative offsets, when the view is one slice
// (any mip range) or covers every mip of each of its slices; otherwise (an array view of part of
// the mip chain: the slice stride would differ) it is refused. `r.mip_levels` must be explicit.
struct RebasedView {
    uint64_t offset;        // bytes from the resource base to the view's first subresource
    uint32_t width, height; // extent of the view's first mip
};
constexpr bool rebase_texture_view(const TextureShape& r, uint32_t first_mip, uint32_t levels,
                                   uint32_t first_slice, uint32_t slices, RebasedView* out) {
    if (r.dimension != 3 || r.mip_levels == 0 || levels == 0 || slices == 0)
        return false;
    const uint32_t mips = r.mip_levels, array = r.depth_or_array_size ? r.depth_or_array_size : 1u;
    if (first_mip >= mips || levels > mips - first_mip || first_slice >= array ||
        slices > array - first_slice)
        return false;
    if (slices > 1 && (first_mip != 0 || levels != mips))
        return false;
    SubresourceLayout at{};
    if (!subresource_layout(r, first_slice * mips + first_mip, &at))
        return false;
    const uint64_t w = r.width >> first_mip;
    const uint32_t h = r.height >> first_mip;
    *out = {at.offset, w != 0 ? static_cast<uint32_t>(w) : 1u, h != 0 ? h : 1u};
    return true;
}

// RDNA2 buffer resource descriptor (V#, 4 dwords; ISA guide table 44): BASE_ADDRESS [47:0],
// STRIDE [61:48] (14 bits), NUM_RECORDS [95:64] (elements of STRIDE bytes, or bytes when STRIDE
// is 0: what the translator's range check and rdna_draw.cpp assume), word 3 = DST_SEL / FORMAT /
// flags. Word 3 is the title's own constant-buffer V# template, 0x0002403c (the inline CBVs it
// writes, d3d12_xs.cpp device notes): only typed loads (buffer_load_format, which the translator
// refuses) read its format, so every view takes it as is. Typed views (a format, no stride) get
// the element size of their format as the stride; their DATA_FORMAT is NOT encoded (a typed
// load through such a V# on hardware would read the template's format).
struct BufferSrv {
    uint64_t address;     // the resource's GPU virtual address
    uint64_t first_element;
    uint32_t num_elements;
    uint32_t stride;      // StructureByteStride (structured); 0 otherwise
    uint32_t dxgi_format; // 0 (UNKNOWN) for structured; R32_TYPELESS (39) for raw
    bool raw;             // D3D12_BUFFER_SRV_FLAG_RAW / UAV_FLAG_RAW
};
constexpr uint32_t kTitleVsharpWord3 = 0x0002403cu;
inline bool encode_buffer_view(const BufferSrv& v, uint32_t* d) {
    uint32_t element = 0, stride = 0;
    if (v.raw) {
        if (v.dxgi_format != 39 || v.stride != 0)
            return false;
        element = 4; // records count bytes (stride 0)
    } else if (v.stride != 0 && v.dxgi_format == 0) {
        if (v.stride >= 0x4000)
            return false;
        element = stride = v.stride;
    } else if (v.stride == 0 && v.dxgi_format != 0) {
        const FormatInfo f = format_info(v.dxgi_format);
        if (f.bytes == 0 || f.block != 1 || f.depth_stencil)
            return false;
        element = stride = f.bytes;
    } else {
        return false;
    }
    const uint64_t base = v.address + v.first_element * element;
    const uint64_t records = v.raw ? uint64_t{v.num_elements} * 4 : v.num_elements;
    if (v.num_elements == 0 || (base >> 48) != 0 || records > 0xffffffffull)
        return false;
    d[0] = static_cast<uint32_t>(base);
    d[1] = static_cast<uint32_t>(base >> 32) | (stride << 16);
    d[2] = static_cast<uint32_t>(records);
    d[3] = kTitleVsharpWord3;
    return true;
}

} // namespace rt
