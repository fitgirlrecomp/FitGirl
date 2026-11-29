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
extern "C" {
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
struct ProbeMemInfo {
    void* base;
    void* allocation_base;
    rt::DWORD allocation_protect;
    uint16_t partition;
    size_t region_size;
    rt::DWORD state, protect, type;
};
__declspec(dllimport) size_t VirtualQuery(const void*, ProbeMemInfo*, size_t);
}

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
    bool blend_factor_set; // D3D12 default is (1, 1, 1, 1)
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
    if (auto* s = rdna(l); s != nullptr && f != nullptr) {
        __builtin_memcpy(s->blend_factor, f, sizeof s->blend_factor);
        s->blend_factor_set = true;
    }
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

// Reads `bytes` of title memory at `va` when it is committed and readable.
bool read_guest(uint64_t va, void* out, uint64_t bytes) {
    ProbeMemInfo m{};
    if (va < 0x10000 || VirtualQuery(reinterpret_cast<const void*>(va), &m, sizeof m) == 0 ||
        m.state != 0x1000 || (m.protect & 0x101) != 0 || m.protect == 0 ||
        va + bytes > reinterpret_cast<uint64_t>(m.base) + m.region_size)
        return false;
    __builtin_memcpy(out, reinterpret_cast<const void*>(va), bytes);
    return true;
}

void refuse(const char* why, uint64_t a = 0, uint64_t b = 0) {
    static constinit uint64_t n = 0;
    stats::add(stats::kRdnaDrawsRefused);
    if (rt::should_log(rt::bump(&n), 16))
        Line().str("d3d12_xs.dll: RDNA draw refused: ").str(why).kv("a", a).kv("b", b).emit();
}

// The dwords of a descriptor the stage reads from `ref`, given its user SGPRs. Read at record
// time (LIMITATION: D3D12 lets descriptors in a table change until execution).
bool read_descriptor(CommandList* l, const DescriptorRef& ref, const uint32_t* user, uint32_t* out,
                     uint32_t dwords) {
    constexpr uint32_t kUser = 13; // user SGPRs the draw provides
    if (ref.dwords != dwords || dwords > 8)
        return false;
    if (ref.kind == 3) {
        __builtin_memcpy(out, ref.literal, 4 * dwords);
        return true;
    }
    if (ref.kind == 0) {
        if (ref.sgpr + dwords > kUser)
            return false;
        __builtin_memcpy(out, user + ref.sgpr, 4 * dwords);
        return true;
    }
    if ((ref.kind != 1 && ref.kind != 2) || ref.sgpr + (ref.kind == 2 ? 2 : 1) > kUser ||
        ref.index_sgpr >= static_cast<int32_t>(kUser) || ref.index_shift > 31)
        return false;
    uint64_t address = user[ref.sgpr];
    if (ref.kind == 2)
        address |= uint64_t{user[ref.sgpr + 1]} << 32;
    address += ref.offset;
    if (ref.index_sgpr >= 0)
        address += uint64_t{user[ref.index_sgpr]} << ref.index_shift;
    return va_import_guest(address, 4 * dwords, l->ownership) && read_guest(address, out, 4 * dwords);
}

// DrawInstanced on a final RDNA2 graphics pipeline. The shader ABI is the one decoded from the
// first title pipeline pair (PS c4ec50ad3da88a5a, VS 66479e9f045dd1aa): VS user SGPRs s[0:1] = the
// address of a table whose first four dwords are the V# of vertex buffer 0 (built here from the
// IA view: stride and size of the view; typed fetch formats come from the instructions), s2 = base
// vertex (0: gl_VertexIndex includes the first vertex); PS s8 = the 32-bit address of the root
// descriptor table the title built in its own memory, whose first dwords are the V# of a constant
// buffer. HYPOTHESES (not established for other pipelines): root parameter 0 is the PS table, and
// the VS needs only vertex buffer 0.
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
            .kv("topology", s ? s->topology : 0)
            .kv("rtvs", s ? s->rtv_count : 0)
            .kv("vertex_views", s ? s->vertex_views : 0);
        if (s != nullptr && s->vertex_views != 0)
            ln.kv("vb0", s->vb[0].address).kv("vb0_bytes", s->vb[0].bytes).kv("vb0_stride", s->vb[0].stride);
        ln.emit();
    }
    if (s == nullptr || s->pso == nullptr)
        return refuse("no final graphics pipeline bound");
    FinalStages st{};
    if (!final_pipeline_stages(s->pso, &st))
        return refuse("a stage did not translate");
    if (st.ps_textures > 1)
        return refuse("pixel shader samples more than one (T#, S#) pair", st.ps_textures);
    if (st.ps_flat != 0)
        return refuse("flat attributes with the rect list emulation");
    const bool rect = s->topology == 0x11;
    if (!rect && s->topology != 4)
        return refuse("topology not supported", s->topology);
    if (rect && count != 3)
        return refuse("rect list with a vertex count other than 3", count);
    if (s->rtv_count != 1)
        return refuse("render target configuration", s->rtv_count, s->dsv);
    // A bound depth-stencil view is IGNORED (no depth test or write): the pipeline's depth state
    // is not decoded. Such draws are counted so that a frame using them is not mistaken for a
    // verified one.
    if (s->dsv != 0)
        stats::add(stats::kRdnaDrawsDepthIgnored);
    if (s->viewports != 1 || s->scissors != 1)
        return refuse("viewport / scissor not set");
    if (s->vertex_views == 0 || s->vb[0].stride == 0 || s->vb[0].stride > 0x3fff)
        return refuse("no usable vertex buffer 0");
    if (s->args[0].kind != 1)
        return refuse("root parameter 0 is not a descriptor table");
    const uint64_t table_va = s->args[0].value;
    if ((table_va >> 32) != 0)
        return refuse("pixel-shader table address does not fit 32 bits", table_va);
    // The render target.
    HeapSlot slot{};
    ImageRef img{};
    if (!heap_locate(s->rtv[0], &slot) || slot.canonical == nullptr ||
        slot.canonical->kind != DescriptorKind::rtv ||
        !resource_image(slot.canonical->resource, &img) || img.format != VK_FORMAT_R8G8B8A8_UNORM)
        return refuse("render target view does not resolve to an RGBA8 image");
    // Guest memory the shaders read: the vertex buffer, the descriptor table and the constant
    // buffer its first V# describes.
    uint32_t vsharp[4] = {};
    if (!va_import_guest(s->vb[0].address, s->vb[0].bytes, l->ownership) || !va_import_guest(table_va, 64, l->ownership) ||
        !read_guest(table_va, vsharp, sizeof vsharp))
        return refuse("guest memory of the vertex buffer or the table is not importable", s->vb[0].address, table_va);
    const uint64_t cb_base = vsharp[0] | (uint64_t{vsharp[1] & 0xffff} << 32);
    const uint64_t cb_bytes = uint64_t{(vsharp[1] >> 16) & 0x3fff} * (vsharp[2] != 0 ? vsharp[2] : 1);
    if (cb_bytes == 0 || !va_import_guest(cb_base, cb_bytes, l->ownership))
        return refuse("constant buffer of the table's first V# is not importable", cb_base, cb_bytes);
    {
        static constinit uint64_t shown = 0;
        if (rt::should_log(rt::bump(&shown), 4)) {
            Line ln;
            ln.str("d3d12_xs.dll: draw inputs: table V#").hex_digits(vsharp[0], 8).str(" ").hex_digits(vsharp[1], 8).str(" ").hex_digits(vsharp[2], 8).str(" ").hex_digits(vsharp[3], 8).str(" CB:");
            uint32_t cb[24] = {};
            const uint64_t n = cb_bytes < sizeof cb ? cb_bytes : sizeof cb;
            if (read_guest(cb_base, cb, n))
                for (uint64_t i = 0; i < n / 4; ++i)
                    ln.str(" ").hex_digits(cb[i], 8);
            ln.emit();
        }
    }
    // The vertex fetch table: one V# (4 dwords): base, stride, records, dst_sel XYZW.
    uint8_t* host = nullptr;
    uint64_t vs_table = 0;
    if (!arena_alloc(l->ownership, 64, &host, &vs_table))
        return refuse("descriptor arena exhausted");
    auto* v = reinterpret_cast<uint32_t*>(host);
    v[0] = static_cast<uint32_t>(s->vb[0].address);
    v[1] = static_cast<uint32_t>(s->vb[0].address >> 32) | (s->vb[0].stride << 16);
    v[2] = s->vb[0].bytes / s->vb[0].stride;
    v[3] = 0xfac;
    RdnaDraw d{};
    d.vs = st.vs;
    d.ps = st.ps;
    d.vs_bytes = st.vs_bytes;
    d.ps_bytes = st.ps_bytes;
    d.ps_textures = st.ps_textures;
    d.rect_list = rect;
    if (!st.blend_ok)
        return refuse("blend state not supported");
    d.blend = st.blend;
    for (unsigned i = 0; i < 4; ++i)
        d.blend_constants[i] = s->blend_factor_set ? s->blend_factor[i] : 1.0f;
    if (rect) {
        // The geometry shader passes locations 0..n-1: the vertex outputs must be exactly those.
        const uint32_t m = st.vs_params;
        if (m == 0 || (m & (m + 1)) != 0 || m > 0xff || (st.ps_smooth & ~m) != 0)
            return refuse("vertex outputs are not locations 0..n-1 (rect list emulation)", m, st.ps_smooth);
        d.gs_params = static_cast<uint32_t>(__builtin_popcount(m));
    }
    d.image = reinterpret_cast<uint64_t>(img.image);
    d.format = img.format;
    d.width = img.width;
    d.height = img.height;
    d.owner = const_cast<void*>(slot.canonical->resource);
    __builtin_memcpy(d.viewport, s->viewport, sizeof d.viewport);
    __builtin_memcpy(d.scissor, s->scissor, sizeof d.scissor);
    auto* push = reinterpret_cast<uint32_t*>(d.push);
    push[0] = static_cast<uint32_t>(vs_table);
    push[1] = static_cast<uint32_t>(vs_table >> 32);
    push[2] = 0;
    push[16 + 8] = static_cast<uint32_t>(table_va);
    // The held reference of a sampled render target, dropped after the draw is recorded.
    struct Held {
        void* resource = nullptr;
        ~Held() {
            if (resource != nullptr) {
                auto* o = static_cast<Object*>(resource);
                reinterpret_cast<uint32_t (*)(Object*)>(o->vtable[2])(o);
            }
        }
    } sampled;
    if (st.ps_textures == 1) {
        const uint32_t* user = push + 16; // the pixel stage's user SGPRs
        uint32_t t_sharp[8] = {}, s_sharp[4] = {};
        if (!read_descriptor(l, st.ps_texture.image, user, t_sharp, 8) ||
            !read_descriptor(l, st.ps_texture.sampler, user, s_sharp, 4))
            return refuse("T# / S# not readable from the user SGPRs");
        char why[96] = {};
        if (!describe_texture(t_sharp, &d.texture, why, sizeof why))
            return refuse(why[0] != 0 ? why : "T# refused", t_sharp[1], t_sharp[3]);
        if (!describe_sampler(s_sharp, &d.sampler, why, sizeof why))
            return refuse(why[0] != 0 ? why : "S# refused", s_sharp[0], s_sharp[2]);
        ImageRef source{};
        sampled.resource = resource_rendered_at(d.texture.address, &source);
        if (sampled.resource != nullptr) {
            if (source.image == img.image)
                return refuse("the draw samples its own render target");
            if (source.width != d.texture.width || source.height != d.texture.height ||
                static_cast<uint32_t>(source.format) != d.texture.format)
                return refuse("T# does not match the render target at its address", d.texture.width, d.texture.height);
            d.texture_image = reinterpret_cast<uint64_t>(source.image);
            d.texture_owner = sampled.resource;
        } else {
            const uint64_t bytes = uint64_t{d.texture.width} * d.texture.height * d.texture.texel_bytes;
            VkBuffer buffer = VK_NULL_HANDLE;
            uint64_t offset = 0;
            if (!va_import_guest(d.texture.address, bytes, l->ownership) ||
                !va_to_buffer(d.texture.address, bytes, &buffer, &offset, l->ownership) || (offset & 3) != 0)
                return refuse("texel memory is not importable", d.texture.address, bytes);
            d.texture_buffer = reinterpret_cast<uint64_t>(buffer);
            d.texture_offset = offset;
        }
    }
    d.vertex_count = count;
    d.instances = instances;
    d.first_vertex = first;
    d.first_instance = first_instance;
    d.cache = st.cache;
    if (!graphics_rdna_draw(l, d))
        return refuse("pipeline creation or recording failed");
    stats::add(stats::kRdnaDrawsRecorded);
    {
        static constinit int mode = 0; // 0 unknown, 1 off, 2 on
        if (mode == 0) {
            char v[4] = {};
            // D3D12XS_RDNA_IMMEDIATE: 1 execute at once; 2 prefill the target with magenta, then draw;
            // 3 prefill only (negative control). Stored as mode + 1 (1 = off).
            mode = GetEnvironmentVariableA("D3D12XS_RDNA_IMMEDIATE", v, sizeof v) == 1 && v[0] >= '1' && v[0] <= '3'
                       ? 1 + (v[0] - '0')
                       : 1;
        }
        static constinit uint32_t executed = 0;
        if (mode >= 2 && executed < 6) {
            const bool ok = graphics_rdna_draw_immediate(d, static_cast<uint32_t>(mode - 1));
            ++executed;
            Line().str("d3d12_xs.dll: RDNA draw executed immediately (diagnostic)").kv("ok", ok ? 1u : 0u).emit();
            if (ok) {
                const uint32_t w = img.width, h = img.height;
                const uint32_t xy[] = {0, 0, w / 2, h / 2, w - 1, h - 1, w / 4, h / 4, 3 * w / 4, 3 * h / 4};
                uint32_t px[5] = {};
                if (resource_probe_pixels(slot.canonical->resource, xy, 5, px)) {
                    Line ln;
                    ln.str("d3d12_xs.dll: pixels after the draw (RGBA8):");
                    for (unsigned i = 0; i < 5; ++i)
                        ln.str(" (").dec(xy[2 * i]).str(",").dec(xy[2 * i + 1]).str(")=").hex_digits(px[i], 8);
                    ln.emit();
                }
                resource_dump_ppm(slot.canonical->resource, "immediate-frame");
            }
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

// Test hook (exported): reads `count` (x, y) RGBA8 pixels of a title render-target resource into
// `rgba`. Waits for the queue to go idle. Returns 0 on success.
extern "C" int32_t XRuntimeProbeTexture(void* resource, const uint32_t* xy, uint32_t count, uint32_t* rgba) {
    return d3d::resource_probe_pixels(resource, xy, count, rgba) ? 0 : static_cast<int32_t>(0x80004005);
}
