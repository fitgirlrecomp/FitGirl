// Title graphics state of a console command list (the console numbering, evidence from the title's
// first frames) and, for final RDNA2 graphics pipelines, the draw. Pipelines made through the
// explicit bridge (graphics.cpp) keep their own path: the hooks below forward to it when one is
// bound.
//
// Console list slots handled here (public ID3D12GraphicsCommandList position, +4 from public 28;
// the argument shapes are the public methods' and were checked against the first frame's calls):
//   20 IASetPrimitiveTopology   21 RSSetViewports   22 RSSetScissorRects   23 OMSetBlendFactor
//   24 OMSetStencilRef   34 SetGraphicsRootSignature   36 SetGraphicsRootDescriptorTable
//   42 SetGraphicsRootCBV   44 SetGraphicsRootSRV   46 SetGraphicsRootUAV   47 IASetIndexBuffer
//   48 IASetVertexBuffers   50 OMSetRenderTargets   12 DrawInstanced (all four forwarded to the
//   bridge when its pipeline is bound).
// Slots 70, 75, 126 and 142 are called between those with arguments whose meaning is not
// established: they are counted as unresolved operations (stats) and logged, never treated as
// implemented.
#include <rt/diag.hpp>

#include "objects.hpp"
#include "stats.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

} // namespace

struct RdnaState {
    const void* pso;          // the bound final graphics pipeline (null: another kind)
    const void* root_sig;     // SetGraphicsRootSignature
    uint32_t topology;        // D3D_PRIMITIVE_TOPOLOGY
    uint32_t viewports;       // count set
    float viewport[6];        // the first one
    uint32_t scissors;
    int32_t scissor[4];
    float blend_factor[4];
    uint32_t stencil_ref;
    // Root arguments by root index: kind 1 table handle, 2 CBV, 3 SRV, 4 UAV; value = handle / VA.
    struct Arg {
        uint8_t kind;
        uint64_t value;
    } args[16];
    uint32_t vertex_views; // count of IA vertex buffer views set (slot 48)
    struct Vb {
        uint64_t address;
        uint32_t bytes, stride;
    } vb[8];
    uint64_t index_view[2]; // raw IASetIndexBuffer view (address, bytes/format), unparsed
    uint32_t rtv_count;
    uint64_t rtv[8]; // CPU descriptor handles
    uint64_t dsv;
};

namespace {

RdnaState* rdna(CommandList* l) {
    if (l->rdna == nullptr)
        l->rdna = static_cast<RdnaState*>(HeapAlloc(GetProcessHeap(), 8, sizeof(RdnaState)));
    return l->rdna;
}

bool bridge_active(CommandList* l) {
    return graphics_bridge_pipeline_bound(l);
}

void set_topology(CommandList* l, uint32_t topology) {
    if (bridge_active(l)) {
        graphics_topology(l, topology);
        return;
    }
    if (auto* s = rdna(l))
        s->topology = topology;
}
void set_viewports(CommandList* l, uint32_t count, const void* p) {
    if (bridge_active(l)) {
        graphics_viewports(l, count, p);
        return;
    }
    if (auto* s = rdna(l); s != nullptr && p != nullptr && count != 0) {
        s->viewports = count;
        __builtin_memcpy(s->viewport, p, sizeof s->viewport);
    }
}
void set_scissors(CommandList* l, uint32_t count, const void* p) {
    if (bridge_active(l)) {
        graphics_scissors(l, count, p);
        return;
    }
    if (auto* s = rdna(l); s != nullptr && p != nullptr && count != 0) {
        s->scissors = count;
        __builtin_memcpy(s->scissor, p, sizeof s->scissor);
    }
}
void set_blend_factor(CommandList* l, const float* f) {
    if (auto* s = rdna(l); s != nullptr && f != nullptr)
        __builtin_memcpy(s->blend_factor, f, sizeof s->blend_factor);
}
void set_stencil_ref(CommandList* l, uint32_t v) {
    if (auto* s = rdna(l))
        s->stencil_ref = v;
}
void set_root_signature(CommandList* l, const void* rs) {
    if (auto* s = rdna(l))
        s->root_sig = rs;
}
void set_arg(CommandList* l, uint32_t index, uint8_t kind, uint64_t value) {
    auto* s = rdna(l);
    if (s == nullptr || index >= 16) {
        Line().str("d3d12_xs.dll: graphics root argument index out of range").kv("index", index).emit();
        return;
    }
    s->args[index] = {kind, value};
}
void set_root_table(CommandList* l, uint32_t index, uint64_t handle) { set_arg(l, index, 1, handle); }
void set_root_cbv(CommandList* l, uint32_t index, uint64_t va) { set_arg(l, index, 2, va); }
void set_root_srv(CommandList* l, uint32_t index, uint64_t va) { set_arg(l, index, 3, va); }
void set_root_uav(CommandList* l, uint32_t index, uint64_t va) { set_arg(l, index, 4, va); }
void set_index_buffer(CommandList* l, const uint64_t* view) {
    if (auto* s = rdna(l); s != nullptr && view != nullptr)
        __builtin_memcpy(s->index_view, view, sizeof s->index_view);
}
void set_vertex_buffers(CommandList* l, uint32_t start, uint32_t count, const void* views) {
    auto* s = rdna(l);
    if (s == nullptr || views == nullptr || start + count > 8) {
        Line().str("d3d12_xs.dll: IASetVertexBuffers out of range").kv("start", start).kv("count", count).emit();
        return;
    }
    struct View { // D3D12_VERTEX_BUFFER_VIEW
        uint64_t address;
        uint32_t bytes, stride;
    };
    const auto* v = static_cast<const View*>(views);
    for (uint32_t i = 0; i < count; ++i)
        s->vb[start + i] = {v[i].address, v[i].bytes, v[i].stride};
    if (start + count > s->vertex_views)
        s->vertex_views = start + count;
}
void set_render_targets(CommandList* l, uint32_t count, const uint64_t* handles, uint32_t single,
                        const uint64_t* dsv) {
    auto* s = rdna(l);
    if (s == nullptr || count > 8 || (count != 0 && handles == nullptr)) {
        Line().str("d3d12_xs.dll: OMSetRenderTargets out of range").kv("count", count).emit();
        return;
    }
    s->rtv_count = count;
    for (uint32_t i = 0; i < count; ++i)
        s->rtv[i] = handles[i];
    s->dsv = dsv != nullptr ? *dsv : 0;
    (void)single; // ASSUMED 0 (the first call passes 0): a single handle for a range is not handled
    if (single != 0)
        Line().str("d3d12_xs.dll: OMSetRenderTargets with a single descriptor range handle: not handled").emit();
}

// Calls with an unestablished meaning: counted, logged with their arguments, nothing executed.
template <unsigned Slot>
void unresolved(CommandList* l, uint64_t a, uint64_t b, uint64_t c) {
    static constinit uint64_t calls = 0;
    stats::add(stats::kUnresolvedListOps);
    if (rt::should_log(rt::bump(&calls), 8))
        Line()
            .str("d3d12_xs.dll: list slot ")
            .dec(Slot)
            .str(" NOT IMPLEMENTED: recorded as an unresolved op")
            .kv("list", reinterpret_cast<uint64_t>(l))
            .kv("a", a)
            .kv("b", b)
            .kv("c", c)
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
}

void draw(CommandList* l, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance) {
    if (bridge_active(l)) {
        graphics_draw(l, count, instances, first, first_instance);
        return;
    }
    static constinit uint64_t calls = 0;
    stats::add(stats::kRdnaDrawsRequested);
    auto* s = rdna(l);
    if (rt::should_log(rt::bump(&calls), 16)) {
        Line ln;
        ln.str("d3d12_xs.dll: DrawInstanced (RDNA path)")
            .kv("count", count)
            .kv("instances", instances)
            .kv("first", first)
            .kv("pso", reinterpret_cast<uint64_t>(s ? s->pso : nullptr))
            .kv("root_sig", reinterpret_cast<uint64_t>(s ? s->root_sig : nullptr))
            .kv("topology", s ? s->topology : 0)
            .kv("rtvs", s ? s->rtv_count : 0)
            .kv("vertex_views", s ? s->vertex_views : 0);
        if (s != nullptr) {
            if (s->vertex_views != 0)
                ln.kv("vb0", s->vb[0].address).kv("vb0_bytes", s->vb[0].bytes).kv("vb0_stride", s->vb[0].stride);
            for (uint32_t i = 0; i < 4; ++i)
                if (s->args[i].kind != 0)
                    ln.str(" arg").dec(i).str("=").dec(s->args[i].kind).str(":").hex(s->args[i].value);
        }
        ln.emit();
        // Diagnostic: whether the vertex memory is reachable by the GPU (an import holds it) and
        // what it contains (the title's memory is readable in this process at the same address).
        if (s != nullptr && s->vertex_views != 0 && s->vb[0].bytes >= 72) {
            uint64_t device = 0;
            const bool mapped = va_to_device(s->vb[0].address, s->vb[0].bytes, &device);
            Line v;
            v.str("d3d12_xs.dll: draw vertex data").kv("va", s->vb[0].address).kv("gpu_mapped", mapped ? 1u : 0u);
            const auto* d = reinterpret_cast<const uint32_t*>(s->vb[0].address);
            for (unsigned i = 0; i < 18; ++i)
                v.str(" ").hex_digits(d[i], 8);
            v.emit();
        }
    }
}

} // namespace

void rdna_reset(CommandList* l) {
    if (l->rdna != nullptr)
        __builtin_memset(l->rdna, 0, sizeof(RdnaState));
}
void rdna_destroy(CommandList* l) {
    if (l->rdna != nullptr)
        HeapFree(GetProcessHeap(), 0, l->rdna);
    l->rdna = nullptr;
}
void rdna_pipeline_bound(CommandList* l, const void* final_pipeline) {
    if (auto* s = rdna(l))
        s->pso = final_pipeline;
}

void rdna_setup(void** vt) {
    vt[12] = reinterpret_cast<void*>(&draw);
    vt[20] = reinterpret_cast<void*>(&set_topology);
    vt[21] = reinterpret_cast<void*>(&set_viewports);
    vt[22] = reinterpret_cast<void*>(&set_scissors);
    vt[23] = reinterpret_cast<void*>(&set_blend_factor);
    vt[24] = reinterpret_cast<void*>(&set_stencil_ref);
    vt[34] = reinterpret_cast<void*>(&set_root_signature);
    vt[36] = reinterpret_cast<void*>(&set_root_table);
    vt[42] = reinterpret_cast<void*>(&set_root_cbv);
    vt[44] = reinterpret_cast<void*>(&set_root_srv);
    vt[46] = reinterpret_cast<void*>(&set_root_uav);
    vt[47] = reinterpret_cast<void*>(&set_index_buffer);
    vt[48] = reinterpret_cast<void*>(&set_vertex_buffers);
    vt[50] = reinterpret_cast<void*>(&set_render_targets);
    vt[70] = reinterpret_cast<void*>(&unresolved<70>);
    vt[75] = reinterpret_cast<void*>(&unresolved<75>);
    vt[126] = reinterpret_cast<void*>(&unresolved<126>);
    vt[142] = reinterpret_cast<void*>(&unresolved<142>);
}

} // namespace d3d
