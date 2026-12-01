// Decisions of d3d12_xs's RDNA2 draw path that depend only on the draw's shape or formats, kept pure and
// freestanding (<stdint.h> only) so they are unit-tested natively (tests/test_rdna_draw_rules.cpp).
#pragma once

#include <stdint.h>

namespace rt {

// Pixel-shader inputs read flat (FinalStages ps_flat: input locations; xshader ABI 12, an
// attribute read both flat and interpolated has its flat read at location 16 + n, which the vertex
// stage writes when param_copies bit n is set). Vulkan interpolates a Flat fragment input from the
// provoking vertex, the first vertex of each triangle for lists and strips (the default
// convention), as D3D does, so such draws need nothing more when the vertex stage writes every
// flat location (vs_params: its output locations). The rect-list emulation's geometry shader
// (rect_list.geom) starts both triangles of a rectangle at v0 (its provoking vertex) and writes,
// for every vertex output n it passes, location n and its flat copy 16 + n; a rect list therefore
// supplies location 16 + n exactly when the vertex stage writes n. Returns the refusal, or null.
// Topology: D3D_PRIMITIVE_TOPOLOGY (0x11 the console's rect list).
constexpr const char* flat_input_refusal(uint32_t topology, uint32_t ps_flat, uint32_t vs_params) {
    if (ps_flat == 0)
        return nullptr;
    if (topology == 0x11)
        vs_params |= (vs_params & 0xffffu) << 16;
    if ((ps_flat & ~vs_params) != 0)
        return "flat attributes the vertex stage does not write";
    return nullptr;
}

// Color render targets of the RDNA draw path. VkFormat numbers (vulkan_core.h) so the rules stay
// freestanding: 37 R8G8B8A8_UNORM, 43 R8G8B8A8_SRGB, 44 B8G8R8A8_UNORM, 50 B8G8R8A8_SRGB,
// 64 A2B10G10R10_UNORM_PACK32, 97 R16G16B16A16_SFLOAT, 76 R16_SFLOAT, 100 R32_SFLOAT,
// 103 R32G32_SFLOAT, 109 R32G32B32A32_SFLOAT, 122 B10G11R11_UFLOAT_PACK32, 9 R8_UNORM. Every one
// is a mandatory COLOR_ATTACHMENT + BLEND format in Vulkan 1.3 except the 32-bit float ones (blend
// optional: checked by the backend when the draw blends) and B10G11R11 (attachment mandatory, blend
// mandatory as well).
constexpr bool color_target_format(uint32_t vk) {
    switch (vk) {
    case 9: case 37: case 43: case 44: case 50: case 64: case 76: case 97: case 100: case 103:
    case 109: case 122:
        return true;
    default:
        return false;
    }
}
// The UNORM / SRGB twin of an 8-bit RGBA or BGRA format (the pairs d3d12_xs creates its images
// mutable for: one image, views of either encoding), else 0.
constexpr uint32_t srgb_twin(uint32_t vk) {
    switch (vk) {
    case 37: return 43;
    case 43: return 37;
    case 44: return 50;
    case 50: return 44;
    default: return 0;
    }
}
// The format a view of an image of format `image` may take: its own, or its UNORM / SRGB twin (as
// D3D12 casts R8G8B8A8_TYPELESS / _UNORM / _UNORM_SRGB views of one resource). `view` 0 = the
// image's own. Returns the view's VkFormat, or 0 when the view cannot be made.
constexpr uint32_t view_format(uint32_t image, uint32_t view) {
    if (view == 0 || view == image)
        return image;
    return srgb_twin(image) == view ? view : 0;
}

} // namespace rt
