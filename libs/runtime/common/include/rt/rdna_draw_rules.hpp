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
// (rect_list.geom) passes smooth vec4s at locations 0..n-1 only, so rect lists with flat inputs are
// still refused. Returns the refusal, or null. Topology: D3D_PRIMITIVE_TOPOLOGY (0x11 the console's
// rect list).
constexpr const char* flat_input_refusal(uint32_t topology, uint32_t ps_flat, uint32_t vs_params) {
    if (ps_flat == 0)
        return nullptr;
    if (topology == 0x11)
        return "flat attributes with the rect list emulation";
    if ((ps_flat & ~vs_params) != 0)
        return "flat attributes the vertex stage does not write";
    return nullptr;
}

// The Vulkan format (VkFormat value: 37 R8G8B8A8_UNORM, 43 R8G8B8A8_SRGB) a color render target
// view is drawn with, or 0 when the RDNA draw path does not render it. `resource_dxgi` is the
// resource's DXGI format (27 R8G8B8A8_TYPELESS, 28 R8G8B8A8_UNORM, 29 R8G8B8A8_UNORM_SRGB),
// `view_dxgi` the RTV desc's (0: no desc, the resource's own). The VIEW's format decides: an sRGB
// view encodes on write and blends in linear space, in D3D12 as in Vulkan, and a UNORM view stores
// the shader's values as they are. The title casts: its grading pass (PS a2f907d8) writes a
// R8G8B8A8_UNORM_SRGB resource through a R8G8B8A8_UNORM view (boot rel-srgb-rt srgb-on), which
// the next pass samples through an sRGB view. So every RGBA8 resource's image is created
// MUTABLE_FORMAT with the two formats listed (resource.cpp), and takes either typed view.
constexpr uint32_t rgba8_target_format(uint32_t resource_dxgi, uint32_t view_dxgi) {
    if (resource_dxgi < 27 || resource_dxgi > 29)
        return 0;
    const uint32_t view = view_dxgi != 0 ? view_dxgi : resource_dxgi;
    return view == 28 ? 37u : view == 29 ? 43u : 0u;
}

} // namespace rt
