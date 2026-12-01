// Decisions of d3d12_xs's RDNA2 draw path that depend only on the draw's shape, kept pure and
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

} // namespace rt
