// DXGI formats (public dxgi.h numbering, which the title's code uses: its block-compression
// tests at exe+0x140343f6d check 0x49-0x54 and 0x5e-0x63, the BC2-BC5 and BC6H/BC7 ranges).
// Only what sizing needs so far: bytes per element and the element's block width (4 for the
// block-compressed formats, 1 otherwise). Formats outside the table are unknown: callers stop
// with a diagnostic instead of guessing.
#pragma once

#include <stdint.h>

namespace rt {

struct FormatInfo {
    uint8_t bytes; // per element (per 4x4 block for BC formats); 0 = unknown
    uint8_t block; // 1, or 4 for BC
    bool depth_stencil;
};

constexpr FormatInfo format_info(uint32_t f) {
    if (f >= 1 && f <= 4)
        return {16, 1, false}; // R32G32B32A32
    if (f >= 5 && f <= 8)
        return {12, 1, false}; // R32G32B32
    if (f >= 9 && f <= 18)
        return {8, 1, false}; // R16G16B16A16, R32G32
    if (f >= 19 && f <= 22)
        return {8, 1, f == 20 || f == 19}; // R32G8X24 family, D32_FLOAT_S8X24_UINT
    if (f >= 23 && f <= 43)
        return {4, 1, f == 40}; // R10G10B10A2 .. R32 (D32_FLOAT = 40)
    if (f >= 44 && f <= 47)
        return {4, 1, f == 44 || f == 45}; // R24G8 family, D24_UNORM_S8_UINT
    if (f >= 48 && f <= 59)
        return {2, 1, f == 55}; // R8G8, R16 (D16_UNORM = 55)
    if (f >= 60 && f <= 65)
        return {1, 1, false}; // R8, A8
    if (f == 67 || f == 68 || f == 69)
        return {4, 1, false}; // R9G9B9E5, R8G8_B8G8, G8R8_G8B8
    if ((f >= 70 && f <= 72) || (f >= 79 && f <= 81))
        return {8, 4, false}; // BC1, BC4
    if ((f >= 73 && f <= 78) || (f >= 82 && f <= 84) || (f >= 94 && f <= 99))
        return {16, 4, false}; // BC2, BC3, BC5, BC6H, BC7
    if (f == 85 || f == 86 || f == 115)
        return {2, 1, false}; // B5G6R5, B5G5R5A1, B4G4R4A4
    if (f >= 87 && f <= 93)
        return {4, 1, false}; // B8G8R8A8/X8 family, R10G10B10_XR_BIAS_A2
    // Xbox extensions (DirectXTex, MIT: XBOX_DXGI_FORMAT_*): 116 R10G10B10_7E3_A2_FLOAT and
    // 117 R10G10B10_6E4_A2_FLOAT (32-bit packed); 118 D16_UNORM_S8_UINT and its views 119
    // R16_UNORM_X8_TYPELESS / 120 X16_TYPELESS_G8_UINT. On the console the depth and stencil
    // are separate planes (2 + 1 bytes); 4 bytes per element is an upper bound used for sizes
    // here (HYPOTHESIS for the console's own size).
    if (f == 116 || f == 117)
        return {4, 1, false};
    if (f >= 118 && f <= 120)
        return {4, 1, f == 118};
    return {0, 0, false};
}

// Depth-stencil formats as AMD stores them: a depth plane and, when the format has stencil, a
// separate 8-bit stencil plane (Mesa radv / AMD addrlib, MIT: depth and stencil are distinct
// surfaces; D24 is kept in a 32-bit depth word). depth_bytes 0: not a depth-stencil format.
struct DepthPlanes {
    uint8_t depth_bytes;
    bool stencil;
};
constexpr DepthPlanes depth_planes(uint32_t f) {
    switch (f) {
    case 19: case 20: return {4, true};  // R32G8X24_TYPELESS, D32_FLOAT_S8X24_UINT
    case 40: return {4, false};          // D32_FLOAT
    case 44: case 45: return {4, true};  // R24G8_TYPELESS, D24_UNORM_S8_UINT
    case 55: return {2, false};          // D16_UNORM
    case 118: return {2, true};          // D16_UNORM_S8_UINT (Xbox)
    default: return {0, false};
    }
}

} // namespace rt
