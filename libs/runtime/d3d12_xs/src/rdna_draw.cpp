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
//   48 IASetVertexBuffers   50 OMSetRenderTargets   12 DrawInstanced   13 DrawIndexedInstanced
//   (forwarded to the bridge when its pipeline is bound).
// Slots 70, 75, 126 and 142 are called between those with arguments whose meaning is not
// established: they are counted as unresolved operations (stats) and logged, never treated as
// implemented.
#include <rt/texture_swizzle.hpp>
#include <rt/diag.hpp>
#include <rt/rdna_draw_rules.hpp>

#include "objects.hpp"
#include "recording.hpp"
#include "stats.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) rt::DWORD GetCurrentThreadId();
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
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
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
    // Root arguments by root index: kind 1 table handle, 2 CBV, 3 SRV, 4 UAV; value = handle / VA;
    // kind 5 root 32-bit constants, kept in consts[index] (up to 16 words per parameter).
    struct Arg {
        uint8_t kind;
        uint64_t value;
    } args[16];
    uint32_t consts[16][16];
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
// Console slots 38 / 40: SetGraphicsRoot32BitConstant(index, value, offset) and
// SetGraphicsRoot32BitConstants(index, count, data, offset) (public 34 / 36 plus the list shift;
// 40 seen with (1, 2, data) at exe+0x140032472, boot s14). The values are recorded; which user
// SGPRs a root constant reaches is not known yet: a draw whose stages read a user SGPR this path
// does not supply is refused (see the draw), while root constants no stage reads do not matter.
void set_root_constants(CommandList* l, uint32_t index, uint32_t count, const void* data,
                        uint32_t offset) {
    static constinit uint64_t calls = 0;
    log_call(&l->meta, 40, "SetGraphicsRoot32BitConstants (recorded, not mapped to SGPRs)",
             &calls, __builtin_return_address(0), index, count, offset);
    auto* s = rdna(l);
    if (s == nullptr || index >= 16 || data == nullptr || offset + count > 16) {
        Line().str("d3d12_xs.dll: graphics root constants out of range").kv("index", index)
            .kv("count", count).kv("offset", offset).emit();
        return;
    }
    __builtin_memcpy(&s->consts[index][offset], data, count * 4);
    s->args[index] = {5, 0};
}
void set_root_constant(CommandList* l, uint32_t index, uint32_t value, uint32_t offset) {
    set_root_constants(l, index, 1, &value, offset);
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

// Input tracing (diagnostic): the inputs of the last recorded draws, re-read later (at a frame dump,
// after their lists were submitted) to tell values the title writes late from values that stay 0.
struct TracedDraw {
    const void* pso;
    uint64_t table, cb, cb_bytes;
};
constinit TracedDraw g_traced[4] = {};
constinit uint32_t g_traced_next = 0;
void trace_inputs(const void* pso, uint64_t table, uint64_t cb, uint64_t cb_bytes) {
    for (const TracedDraw& t : g_traced)
        if (t.pso == pso && t.table == table && t.cb == cb)
            return;
    // The stages' code of a newly traced pipeline (once per code hash; written with
    // D3D12XS_IMAGE_DUMP / D3D12XS_SHADER_DUMP) and its hashes in the log.
    {
        bool known = false;
        for (const TracedDraw& t : g_traced)
            known |= t.pso == pso;
        const uint8_t* code = nullptr;
        uint64_t bytes = 0, hash[2] = {};
        for (uint32_t k = 0; !known && k < 2; ++k)
            if (final_pipeline_isa(pso, k, &code, &bytes, &hash[k]))
                dump_blob(k == 0 ? "trace-ps" : "trace-vs", code, bytes);
        if (!known)
            Line().str("d3d12_xs.dll: traced pipeline").kv("pso", reinterpret_cast<uint64_t>(pso))
                .kv("ps", hash[0]).kv("vs", hash[1]).emit();
    }
    g_traced[g_traced_next++ % 4] = {pso, table, cb, cb_bytes};
}

// Render targets the recorded draws wrote since the last frame dump (diagnostic): each is read
// back at the dump, next to the presented resource, to tell draws that produce nothing from
// output that never reaches the presented image.
struct TracedTarget {
    const void* owner;
    uint32_t width, height, draws, indexed;
};
// Each traced target holds a reference (taken here, dropped at the dump) so the dump never reads
// a released resource; title threads record draws while the present thread dumps, so the table
// is locked. Only active with D3D12XS_FRAME_DUMP_EVERY (without it a dangling, unlocked table made
// the title's hang watchdog fire, 6 of 6 boots).
constinit TracedTarget g_targets[16] = {};
constinit uint32_t g_target_overflow = 0;
constinit void* g_targets_lock = nullptr;
int frame_dump_enabled() {
    static constinit int on = 0; // 0 unknown, 1 off, 2 on
    if (on == 0) {
        char v[12] = {};
        on = GetEnvironmentVariableA("D3D12XS_FRAME_DUMP_EVERY", v, sizeof v) != 0 && v[0] != '0' ? 2 : 1;
    }
    return on == 2;
}
int target_dump_enabled() {
    static constinit int on = 0; // 0 unknown, 1 off, 2 on
    if (on == 0) {
        char v[4] = {};
        on = GetEnvironmentVariableA("D3D12XS_TARGET_DUMP", v, sizeof v) == 1 && v[0] == '1' ? 2 : 1;
    }
    return on == 2;
}
void trace_target(const void* owner, uint32_t width, uint32_t height, bool indexed) {
    if (!frame_dump_enabled() || owner == nullptr)
        return;
    AcquireSRWLockExclusive(&g_targets_lock);
    bool found = false;
    for (TracedTarget& t : g_targets) {
        if (t.owner == owner || t.owner == nullptr) {
            if (t.owner == nullptr) {
                auto* o = static_cast<Object*>(const_cast<void*>(owner));
                using AddRef = uint32_t (*)(Object*);
                reinterpret_cast<AddRef>(o->vtable[1])(o);
            }
            t = {owner, width, height, t.draws + 1, t.indexed + (indexed ? 1u : 0u)};
            found = true;
            break;
        }
    }
    if (!found)
        ++g_target_overflow;
    ReleaseSRWLockExclusive(&g_targets_lock);
}

// Per-draw log (diagnostic, D3D12XS_DRAW_LOG=<first>,<count>): every RDNA draw whose sequence
// number (all draws reaching draw_any, from 1) is in [first, first + count) logs its pipeline's
// stage hashes, its render target, its textures (render target or guest texels, size, format) and
// its refusal, to tell which draw produces which part of a frame. Off by default.
struct DrawLogWindow {
    uint64_t first, count;
};
const DrawLogWindow& draw_log_window() {
    static constinit DrawLogWindow w = {};
    static constinit int parsed = 0;
    if (parsed == 0) {
        char v[48] = {};
        if (GetEnvironmentVariableA("D3D12XS_DRAW_LOG", v, sizeof v) != 0) {
            uint64_t n[2] = {0, 0};
            unsigned k = 0;
            for (const char* c = v; *c != 0 && k < 2; ++c) {
                if (*c >= '0' && *c <= '9')
                    n[k] = n[k] * 10 + static_cast<uint64_t>(*c - '0');
                else if (*c == ',')
                    ++k;
            }
            w = {n[0], n[1]};
        }
        parsed = 1;
    }
    return w;
}
constinit uint64_t g_draw_seq = 0;
// The draw each recording thread is in (seq 0: not logged). No CRT TLS in these modules: a small
// table keyed by thread id (slots are claimed once per thread and never freed; 64 is far more
// than the title's recording threads, others are simply not logged).
struct DrawLogSlot {
    uint32_t tid;
    uint64_t seq;
    const void* pso;
};
constinit DrawLogSlot g_draw_log_slots[64] = {};
DrawLogSlot* draw_log_slot(bool claim) {
    const uint32_t tid = GetCurrentThreadId();
    for (DrawLogSlot& d : g_draw_log_slots) {
        uint32_t cur = __atomic_load_n(&d.tid, __ATOMIC_ACQUIRE);
        if (cur == tid)
            return &d;
        if (cur == 0 && claim && __atomic_compare_exchange_n(&d.tid, &cur, tid, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return &d;
    }
    return nullptr;
}
void draw_log_begin(const void* pso) {
    const DrawLogWindow& w = draw_log_window();
    if (w.count == 0)
        return;
    const uint64_t seq = __atomic_add_fetch(&g_draw_seq, 1, __ATOMIC_RELAXED);
    const bool in = seq >= w.first && seq - w.first < w.count;
    if (DrawLogSlot* d = draw_log_slot(in); d != nullptr) {
        d->seq = in ? seq : 0;
        d->pso = pso;
    }
}
// The sequence number of this thread's draw when it is logged (and stops logging it), else 0.
uint64_t draw_log_take(const void** pso) {
    if (draw_log_window().count == 0)
        return 0;
    DrawLogSlot* d = draw_log_slot(false);
    if (d == nullptr || d->seq == 0)
        return 0;
    const uint64_t seq = d->seq;
    d->seq = 0;
    *pso = d->pso;
    return seq;
}
void draw_log_pipeline(Line& ln, const void* pso) {
    const uint8_t* code = nullptr;
    uint64_t bytes = 0, hash[2] = {};
    for (uint32_t k = 0; k < 2; ++k)
        if (pso == nullptr || !final_pipeline_isa(pso, k, &code, &bytes, &hash[k]))
            hash[k] = 0;
    ln.kv("pso", reinterpret_cast<uint64_t>(pso)).kv("ps", hash[0]).kv("vs", hash[1]);
}

// With D3D12XS_DRAW_LOG_TEXDUMP=1, the per-draw log also writes mip 0 of each texture it lists
// (the guest memory at its address, also for a render target) (linear rows, width * height * texel_bytes, at most 32 MiB; once per address) through
// dump_blob (D3D12XS_SHADER_DUMP) as txdraw-<hash>.bin and prints the hash, so a texture can be
// inspected offline (derived from the title: outside the repository). Diagnostic only.
__attribute__((noinline)) void draw_log_texture_dump(Line& ln, const TextureView& v) {
    static constinit int on = -1;
    if (on < 0) {
        char e[4] = {};
        on = GetEnvironmentVariableA("D3D12XS_DRAW_LOG_TEXDUMP", e, sizeof e) == 1 && e[0] == '1';
    }
    if (on != 1)
        return;
    static constinit uint64_t done[64] = {};
    for (uint64_t a : done)
        if (a == v.address)
            return;
    for (uint64_t& a : done)
        if (a == 0) {
            a = v.address;
            break;
        }
    uint64_t bytes = static_cast<uint64_t>(v.width) * v.height * v.texel_bytes;
    if (bytes == 0)
        return;
    if (bytes > (32ull << 20))
        bytes = 32ull << 20;
    void* buffer = HeapAlloc(GetProcessHeap(), 0, bytes);
    if (buffer == nullptr)
        return;
    if (read_guest_memory(v.address, buffer, bytes))
        ln.str(":dump").hex(dump_blob("txdraw", buffer, bytes));
    HeapFree(GetProcessHeap(), 0, buffer);
}

// Guest-texel peek of the per-draw log: non-zero dwords and a hash of the first 64 KiB at the
// texture's address, its VirtualQuery allocation, and the same count at its GPU-only alias.
// Kept out of line: its buffer must not grow draw_any's frame (a draw_any frame over 4 KiB made
// the title's Bink decode fault with a corrupted pitch, boots c5/c6/c8/c12/c13A vs c14; the
// title's recording threads are suspected to run on tight stacks).
__attribute__((noinline)) void draw_log_texel_peek(Line& ln, uint64_t address) {
    uint32_t nonzero = 0;
    uint64_t h = 0xcbf29ce484222325ull;
    uint32_t chunk[64];
    for (uint32_t off = 0; off < 0x10000; off += sizeof chunk) {
        if (!read_guest(address + off, chunk, sizeof chunk))
            break;
        for (uint32_t w : chunk) {
            nonzero += w != 0;
            h = (h ^ w) * 0x100000001b3ull;
        }
    }
    ln.str(":nz").dec(nonzero).str(":h").hex_digits(static_cast<uint32_t>(h >> 32), 8);
    ProbeMemInfo m{};
    if (VirtualQuery(reinterpret_cast<const void*>(address), &m, sizeof m) != 0)
        ln.str(":ab").hex(reinterpret_cast<uint64_t>(m.allocation_base)).str(":ty").hex(m.type);
    uint64_t alias = 0;
    if (gpu_alias_resolve(address, 0x10000, &alias)) {
        uint32_t anz = 0;
        for (uint32_t off = 0; off < 0x10000; off += sizeof chunk) {
            if (!read_guest(alias + off, chunk, sizeof chunk))
                break;
            for (uint32_t w : chunk)
                anz += w != 0;
        }
        ln.str(":alias").hex(alias).str(":anz").dec(anz);
    }
    // The title's CPU view of its GPU range (diagnostic, boot c18: GPU VA - 0x6_0000_0000).
    if (address >= 0x600000000ull) {
        uint32_t cnz = 0;
        for (uint32_t off = 0; off < 0x10000; off += sizeof chunk) {
            if (!read_guest(address - 0x600000000ull + off, chunk, sizeof chunk))
                break;
            for (uint32_t w : chunk)
                cnz += w != 0;
        }
        ln.str(":cpunz").dec(cnz);
    }
}

// Video capture (diagnostic, D3D12XS_VIDEO_DUMP_PS=<pixel shader hash, hex>): the descriptor
// table of the latest recorded draw with that pixel shader is kept; at each periodic frame dump
// (rdna_video_dump) the table's 2D T#s at +0x20, +0x40, +0x60 are read back through the GPU
// page mappings and written with dump_blob ("txplane-<table offset / 0x20>", D3D12XS_IMAGE_DUMP), with the CB of the V# at
// +0xc0 logged, so a presented frame can be recomputed on the CPU from the decoded planes.
constinit uint64_t g_vdump_ps = 0, g_vdump_table = 0;
constinit int g_vdump_parsed = 0;
uint64_t video_dump_ps() {
    if (g_vdump_parsed == 0) {
        char v[24] = {};
        const rt::DWORD n = GetEnvironmentVariableA("D3D12XS_VIDEO_DUMP_PS", v, sizeof v);
        uint64_t h = 0;
        for (rt::DWORD i = 0; i < n; ++i) {
            const char c = v[i];
            h = h * 16 + static_cast<uint64_t>(c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0);
        }
        g_vdump_ps = h;
        g_vdump_parsed = 1;
    }
    return g_vdump_ps;
}
__attribute__((noinline)) void video_note_draw(const void* pso, uint64_t table) {
    const uint64_t want = video_dump_ps();
    if (want == 0)
        return;
    const uint8_t* code = nullptr;
    uint64_t bytes = 0, hash = 0;
    if (final_pipeline_isa(pso, 0, &code, &bytes, &hash) && hash == want)
        __atomic_store_n(&g_vdump_table, table, __ATOMIC_RELEASE);
}
// Copies [va, va + bytes) as the GPU sees it (GPU page mappings first) into `out`.
bool read_gpu_view(uint64_t va, uint8_t* out, uint64_t bytes) {
    for (uint64_t done = 0; done < bytes;) {
        uint64_t cpu = 0, n = 0;
        if (gpu_alias_run(va + done, bytes - done, &cpu, &n)) {
            if (!read_guest(cpu, out + done, n))
                return false;
            done += n;
        } else {
            uint64_t step = 0x10000 - ((va + done) & 0xffff);
            if (step > bytes - done)
                step = bytes - done;
            if (!read_guest(va + done, out + done, step))
                return false;
            done += step;
        }
    }
    return true;
}

void refuse(const char* why, uint64_t a = 0, uint64_t b = 0) {
    static constinit uint64_t n = 0;
    stats::add(stats::kRdnaDrawsRefused);
    stats::note_refusal(why);
    if (rt::should_log(rt::bump(&n), 16))
        Line().str("d3d12_xs.dll: RDNA draw refused: ").str(why).kv("a", a).kv("b", b).emit();
    const void* pso = nullptr;
    if (const uint64_t seq = draw_log_take(&pso); seq != 0) {
        Line ln;
        ln.str("d3d12_xs.dll: draw-log").kv("seq", seq);
        draw_log_pipeline(ln, pso);
        ln.str(" REFUSED: ").str(why).kv("a", a).kv("b", b).emit();
    }
}

// Guest dword for the descriptor evaluator: the memory is imported (held by the recording) so the
// evaluator reads only what a shader could reach. Descriptor heaps are read in place: a heap the
// runtime allocated is no title memory to import, and the shaders reach it through the heap
// address they are given (the UI's textured color-transform PS loads its S# from the bound
// sampler heap: every such draw was refused at this read). The evaluator's reads are CPU-side.
int read_guest_dword(void* context, uint64_t address, uint32_t* out) {
    if (heap_read(address, out))
        return 1;
    auto* l = static_cast<CommandList*>(context);
    return va_import_guest(address, 4, l->ownership) && read_guest(address, out, 4) ? 1 : 0;
}

// References on the render-target resources a draw samples, dropped after it is recorded.
struct Sampled {
    void* resource[kMaxTextures] = {};
    ~Sampled() {
        for (void* r : resource)
            if (r != nullptr) {
                auto* o = static_cast<Object*>(r);
                reinterpret_cast<uint32_t (*)(Object*)>(o->vtable[2])(o);
            }
    }
};

constexpr uint32_t kUser = 13; // user SGPRs the draw provides

struct DescriptorWords {
    uint32_t t[8], s[4];
};

bool evaluate_pair(CommandList* l, const ExprNode* nodes, uint32_t node_count, const TextureRef& ref,
                   const uint32_t* user, DescriptorWords& out) {
    return evaluate_descriptor(nodes, node_count, ref.image, 8, user, kUser, &read_guest_dword, l,
                               out.t) &&
           evaluate_descriptor(nodes, node_count, ref.sampler, 4, user, kUser, &read_guest_dword, l,
                               out.s);
}

// The MIMG dim of the instructions sampling pair i (xsh_rdna_texture.dim: 1 2D, 2 3D, 5 2D
// array), from the stage when it says (FinalStages::ps_texture_dims), else from TextureRef.arrayed.
uint32_t texture_dim(const FinalStages& st, uint32_t i) {
    return st.ps_texture_dims != nullptr ? st.ps_texture_dims[i]
                                         : st.ps_texture_refs[i].arrayed != 0 ? 5u : 1u;
}

// Turns evaluated descriptors into what the draw binds; the reason when it cannot, else null.
// `dim` is the pair's MIMG dim (texture_dim): the view bound must have the same type.
void texture_gather_free(RdnaDraw::Texture* t, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        if (t[i].gather != nullptr) {
            HeapFree(GetProcessHeap(), 0, t[i].gather);
            t[i].gather = nullptr;
            t[i].gather_count = 0;
        }
}
// Frees the gathers of a draw's textures when it goes out of scope (refusals included).
struct GatherScope {
    RdnaDraw::Texture* t;
    uint32_t count;
    ~GatherScope() { texture_gather_free(t, count); }
};

// Guest texels behind GPU page mappings whose pool pages are not consecutive: each run's CPU
// alias is imported and recorded as a piece of `out.gather`. Null on success, else the reason.
const char* gather_texels(CommandList* l, uint64_t address, uint64_t bytes, RdnaDraw::Texture& out) {
    uint64_t pieces = 0;
    for (uint64_t at = address, left = bytes; left != 0; ++pieces) {
        uint64_t cpu = 0, n = 0;
        if (!gpu_alias_run(at, left, &cpu, &n) || n == 0)
            return "texel memory only partly behind a GPU page mapping";
        at += n;
        left -= n;
    }
    auto* runs = static_cast<RdnaDraw::GatherRun*>(HeapAlloc(GetProcessHeap(), 0, pieces * sizeof(RdnaDraw::GatherRun)));
    if (runs == nullptr)
        return "out of memory";
    uint32_t k = 0;
    for (uint64_t at = address, left = bytes; left != 0; ++k) {
        uint64_t cpu = 0, n = 0;
        VkBuffer buffer = VK_NULL_HANDLE;
        uint64_t offset = 0;
        if (!gpu_alias_run(at, left, &cpu, &n) || !va_import_guest(cpu, n, l->ownership) ||
            !va_to_buffer(cpu, n, &buffer, &offset, l->ownership)) {
            HeapFree(GetProcessHeap(), 0, runs);
            return "texel memory behind a GPU page mapping is not importable";
        }
        runs[k] = {reinterpret_cast<uint64_t>(buffer), offset, n};
        at += n;
        left -= n;
    }
    out.gather = runs;
    out.gather_count = k;
    out.gather_bytes = bytes;
    static constinit uint64_t shown = 0;
    if (rt::should_log(rt::bump(&shown), 16))
        Line().str("d3d12_xs.dll: texels gathered from scattered GPU page mappings").kv("address", address)
            .kv("bytes", bytes).kv("pieces", k).emit();
    return nullptr;
}

const char* resolve_texture(CommandList* l, const DescriptorWords& words, uint32_t dim,
                            VkImage target, RdnaDraw::Texture& out, void** held, char* why,
                            uint32_t why_bytes) {
    out = {};
    if (dim != 1 && dim != 2 && dim != 5)
        return "texture pair sampled with a MIMG dim other than 2D, 3D and 2D array";
    const bool arrayed = dim == 5, volume = dim == 2;
    // An all-zero T# is a null descriptor: the title binds one where a texture is unused (boot
    // s11). Sampled as 0 in every channel (D3D12's null SRV; that AMD hardware returns 0 for an
    // all-zero T# is a HYPOTHESIS). The S# must still be one we support.
    bool null_t = true;
    for (unsigned k = 0; k < 8; ++k)
        null_t &= words.t[k] == 0;
    if (null_t) {
        if (!describe_sampler(words.s, &out.sampler, why, why_bytes))
            return why[0] != 0 ? why : "S# refused";
        out.null_texture = true;
        out.view.format = VK_FORMAT_R8G8B8A8_UNORM;
        out.view.texel_bytes = 4;
        out.view.width = out.view.height = 1;
        out.view.levels = out.view.layers = 1;
        out.view.arrayed = arrayed ? 1 : 0;
        out.view.depth = 1;
        out.view.view_type = volume ? VK_IMAGE_VIEW_TYPE_3D
                             : arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                       : VK_IMAGE_VIEW_TYPE_2D;
        for (unsigned c = 0; c < 4; ++c)
            out.view.swizzle[c] = VK_COMPONENT_SWIZZLE_ZERO;
        stats::add(stats::kNullTextures);
        return nullptr;
    }
    // A T# of a texture in the console's tiled layout (views.cpp: SW_MODE and MAX_MIP set,
    // rt/texture_swizzle.hpp): the decoder takes linear T#s only, so it reads a copy with those
    // fields cleared, and the texel copy detiles (graphics.cpp texture_image).
    uint32_t t_sharp[8];
    __builtin_memcpy(t_sharp, words.t, sizeof t_sharp);
    const uint32_t sw_mode = (t_sharp[3] >> 20) & 0x1f, max_mip = (t_sharp[5] >> 4) & 0xf;
    t_sharp[3] &= ~(0x1fu << 20);
    t_sharp[5] &= ~(0xfu << 4);
    // A 3D pair takes the ABI 13 description (depth, view_type); the ABI 12 one refuses 3D T#s.
    if (volume ? !describe_texture_view(t_sharp, &out.view, why, why_bytes)
               : !describe_texture(t_sharp, &out.view, why, why_bytes))
        return why[0] != 0 ? why : "T# refused";
    if (sw_mode != 0) {
        if (volume)
            return "3D T# in a tiled layout";
        if (sw_mode != rt::kSw4KbS && sw_mode != rt::kSw4KbD && sw_mode != rt::kSw64KbS && sw_mode != rt::kSw64KbD)
            return "T# swizzle mode not modelled (rt/texture_swizzle.hpp: XOR-free 4 / 64 KiB modes)";
        if (max_mip + 1 < out.view.levels)
            return "tiled T#: MAX_MIP below LAST_LEVEL";
        out.sw_mode = sw_mode;
        out.tiled_mips = max_mip + 1;
    }
    if (!volume) {
        out.view.depth = 1;
        out.view.view_type = arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    }
    // The instruction's dim and the T# type agree (what the hardware does otherwise is not
    // established: refused rather than guessed).
    if (volume && (out.view.view_type != VK_IMAGE_VIEW_TYPE_3D || out.view.depth == 0 ||
                   out.view.layers != 1 || out.view.arrayed != 0))
        return "3D sample of a T# that is not 3D";
    if (!volume && (out.view.arrayed != 0) != arrayed)
        return arrayed ? "2D array sample of a T# that is not a 2D array"
                       : "2D sample of a 2D array T#";
    if (!describe_sampler(words.s, &out.sampler, why, why_bytes))
        return why[0] != 0 ? why : "S# refused";
    ImageRef source{};
    *held = resource_rendered_at(out.view.address, &source);
    if (*held != nullptr) {
        if (out.view.levels != 1 || out.view.arrayed != 0 || volume)
            return "mipmapped, array or 3D sampling of a render target is not supported";
        if (source.image == target)
            return "the draw samples its own render target";
        // The T#'s format may be the UNORM / SRGB twin of the image's (rt::view_format): the view
        // (graphics.cpp texture_image) then decodes as the T# says.
        uint32_t swizzle[4];
        for (unsigned c = 0; c < 4; ++c)
            swizzle[c] = static_cast<uint32_t>(out.view.swizzle[c]);
        const uint32_t view_vk =
            rt::render_target_sampled_view(static_cast<uint32_t>(source.format), static_cast<uint32_t>(out.view.format), swizzle);
        if (source.width != out.view.width || source.height != out.view.height || view_vk == 0)
            return "T# does not match the render target at its address";
        out.view.format = static_cast<VkFormat>(view_vk);
        for (unsigned c = 0; c < 4; ++c)
            out.view.swizzle[c] = static_cast<decltype(out.view.swizzle[0])>(swizzle[c]);
        out.image = reinterpret_cast<uint64_t>(source.image);
        out.owner = *held;
        {
            static constinit uint64_t shown = 0;
            if (rt::should_log(rt::bump(&shown), 16))
                Line().str("d3d12_xs.dll: draw samples a render target").kv("resource", reinterpret_cast<uint64_t>(*held))
                    .kv("address", out.view.address).kv("width", out.view.width).kv("height", out.view.height).emit();
        }
        return nullptr;
    }
    {
        static constinit uint64_t shown = 0;
        if (rt::should_log(rt::bump(&shown), 16))
            Line().str("d3d12_xs.dll: draw samples guest texels").kv("address", out.view.address)
                .kv("width", out.view.width).kv("height", out.view.height).kv("vk_format", out.view.format).emit();
    }
    // Guest memory holds the layer's linear layout (rt/texture_layout.hpp: what xg_xs writes), so
    // the levels of a mipmapped texture are where that layout puts them; or, for a tiled T#, the
    // console's layout of the whole resource (every mip: the tail depends on the count).
    rt::TextureShape shape{};
    uint64_t bytes = guest_texture_shape(out.view, &shape) ? rt::layout_bytes(shape) : 0;
    if (bytes != 0 && out.sw_mode != 0) {
        shape.mip_levels = static_cast<uint16_t>(out.tiled_mips);
        rt::TiledLayout tiled{};
        bytes = rt::tiled_layout(shape, out.sw_mode, &tiled) ? rt::tiled_bytes(tiled) : 0;
    }
    if (bytes == 0)
        return "no layout for this texture format";
    // Behind a GPU page mapping that is not one run of pool pages: gathered piece by piece (the
    // whole range then is the mapping's, not whatever CPU pages its GPU addresses also have).
    if (uint64_t cpu = 0, first = 0; gpu_alias_run(out.view.address, bytes, &cpu, &first) && first < bytes) {
        if (out.view.texel_bytes == 0)
            return "texel memory is not aligned to the format's element size";
        return gather_texels(l, out.view.address, bytes, out);
    }
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0;
    if (!va_import_guest(out.view.address, bytes, l->ownership) ||
        !va_to_buffer(out.view.address, bytes, &buffer, &offset, l->ownership) || (offset & 3) != 0) {
        static constinit uint64_t missed = 0;
        uint64_t alias = 0;
        const bool aliased = gpu_alias_resolve(out.view.address, bytes, &alias);
        if (rt::should_log(rt::bump(&missed), 16))
            Line().str("d3d12_xs.dll: texel memory not importable").kv("address", out.view.address)
                .kv("bytes", bytes).kv("width", out.view.width).kv("height", out.view.height)
                .kv("vk_format", out.view.format).kv("gpu_only_alias", aliased ? alias : 0).emit();
        return "texel memory is not importable";
    }
    // A buffer-to-image copy starts at a multiple of the element (texel or BC block) size; the
    // layout's subresources are 256-byte multiples from the base.
    if (out.view.texel_bytes == 0 || offset % out.view.texel_bytes != 0)
        return "texel memory is not aligned to the format's element size";
    out.buffer = reinterpret_cast<uint64_t>(buffer);
    out.offset = offset;
    return nullptr;
}

} // namespace

// What a textured draw needs to be re-checked when its list is submitted.
struct LateBinding {
    LateBinding* next;
    VkDescriptorSet set;
    VkImage target;
    uint32_t count, node_count;
    uint32_t user[kUser];
    TextureRef refs[kMaxTextures];
    uint32_t dims[kMaxTextures]; // texture_dim of each pair
    DescriptorWords words[kMaxTextures];
    ExprNode nodes[1]; // node_count entries (allocated past the struct)
};

void late_bindings_free(LateBinding* head) {
    while (head != nullptr) {
        LateBinding* next = head->next;
        HeapFree(GetProcessHeap(), 0, head);
        head = next;
    }
}

VkCommandBuffer rdna_refresh_descriptors(CommandList* l) {
    VkCommandBuffer prologue = VK_NULL_HANDLE;
    for (LateBinding* b = l->ownership->late; b != nullptr; b = b->next) {
        DescriptorWords now[kMaxTextures];
        bool changed = false, ok = true;
        for (uint32_t i = 0; ok && i < b->count; ++i) {
            ok = evaluate_pair(l, b->nodes, b->node_count, b->refs[i], b->user, now[i]);
            for (unsigned k = 0; ok && k < 8; ++k)
                changed |= now[i].t[k] != b->words[i].t[k];
            for (unsigned k = 0; ok && k < 4; ++k)
                changed |= now[i].s[k] != b->words[i].s[k];
        }
        if (ok && !changed)
            continue;
        // A set that an earlier submission may still be reading cannot be rewritten.
        const char* reason = !ok                                   ? "descriptors no longer readable"
                             : !vkb::get().update_after_bind       ? "update-after-bind unavailable"
                             : __atomic_load_n(&l->ownership->pending, __ATOMIC_ACQUIRE) != 0
                                 ? "the list is still executing"
                                 : nullptr;
        RdnaDraw::Texture textures[kMaxTextures] = {};
        Sampled sampled;
        GatherScope gathers{textures, kMaxTextures};
        char why[96] = {};
        for (uint32_t i = 0; reason == nullptr && i < b->count; ++i)
            reason = resolve_texture(l, now[i], b->dims[i], b->target, textures[i],
                                     &sampled.resource[i], why, sizeof why);
        if (reason == nullptr && prologue == VK_NULL_HANDLE)
            prologue = graphics_prologue(l);
        if (reason == nullptr && (prologue == VK_NULL_HANDLE ||
                                  !graphics_write_textures(l, prologue, b->set, textures, b->count)))
            reason = "the new textures could not be created";
        if (reason != nullptr) {
            // The draw keeps what it was recorded with: wrong if the title relied on the change.
            stats::add(stats::kDescriptorsStale);
            Line().str("d3d12_xs.dll: descriptors changed after recording but the recorded ones are kept: ").str(reason).emit();
            continue;
        }
        stats::add(stats::kDescriptorsUpdated);
        for (uint32_t i = 0; i < b->count; ++i)
            b->words[i] = now[i];
    }
    if (prologue != VK_NULL_HANDLE && vkb::get().end_command_buffer(prologue) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return prologue;
}

namespace {

// DrawInstanced on a final RDNA2 graphics pipeline. The shader ABI is the one decoded from the
// first title pipeline pair (PS c4ec50ad3da88a5a, VS 66479e9f045dd1aa): VS user SGPRs s[0:1] = the
// address of a table whose first four dwords are the V# of vertex buffer 0 (built here from the
// IA view: stride and size of the view; typed fetch formats come from the instructions), s2 = base
// vertex (0: gl_VertexIndex includes the first vertex); PS s8 = the 32-bit address of the root
// descriptor table the title built in its own memory, whose first dwords are the V# of a constant
// buffer. HYPOTHESES (not established for other pipelines): root parameter 0 is the PS table, and
// the VS needs only vertex buffer 0.
// DrawIndexedInstanced takes the same path with an index buffer (`index` non-null: first is the
// first index, base the base vertex). The IA index view is D3D12_INDEX_BUFFER_VIEW {address,
// bytes, format}: R16_UINT (57) or R32_UINT (42).
struct Indexed {
    int32_t base;
};
void draw_any(CommandList* l, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance,
              const Indexed* index);
void draw(CommandList* l, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance) {
    if (bridge_active(l)) {
        graphics_draw(l, count, instances, first, first_instance);
        return;
    }
    draw_any(l, count, instances, first, first_instance, nullptr);
}
void draw_indexed(CommandList* l, uint32_t count, uint32_t instances, uint32_t first, int32_t base,
                  uint32_t first_instance) {
    if (bridge_active(l)) {
        graphics_draw_indexed(l, count, instances, first, base, first_instance);
        return;
    }
    static constinit uint64_t calls = 0;
    stats::add(stats::kRdnaIndexedRequested);
    if (rt::should_log(rt::bump(&calls), 16))
        Line().str("d3d12_xs.dll: DrawIndexedInstanced (RDNA path)").kv("count", count).kv("instances", instances)
            .kv("first", first).kv("base", static_cast<uint32_t>(base)).emit();
    const Indexed ix{base};
    draw_any(l, count, instances, first, first_instance, &ix);
}
void draw_any(CommandList* l, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance,
              const Indexed* index) {
    if (count == 0 || instances == 0)
        return;
    static constinit uint64_t calls = 0;
    stats::add(stats::kRdnaDrawsRequested);
    auto* s = rdna(l);
    draw_log_begin(s != nullptr ? s->pso : nullptr);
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
    if (st.ps_textures > kMaxTextures)
        return refuse("pixel shader samples too many (T#, S#) pairs", st.ps_textures);
    // Flat pixel-shader inputs (rt::flat_input_refusal): fine when something writes every flat
    // location: the vertex stage on triangle lists and strips (provoking vertex = the first, as
    // D3D's), rect_list.geom on rect lists (v0 provokes the whole rectangle; it writes the copies
    // 16 + n). The title's UI color transforms (multiply / add colors per object) are flat
    // attributes: refusing them left only the untinted white text (the "black and white" first-run
    // setup screens).
    if (const char* flat = rt::flat_input_refusal(s->topology, st.ps_flat, st.vs_params); flat != nullptr) {
        static constinit uint64_t flat_logged = 0;
        if (rt::should_log(rt::bump(&flat_logged), 32))
            Line().str("d3d12_xs.dll: RDNA draw with flat attributes refused").kv("topology", s->topology)
                .kv("count", count).kv("indexed", index != nullptr ? 1u : 0u).kv("ps_flat", st.ps_flat)
                .kv("ps_smooth", st.ps_smooth).kv("vs_params", st.vs_params).emit();
        return refuse(flat);
    }
    // D3D_PRIMITIVE_TOPOLOGY: 4 triangle list, 5 triangle strip, 0x11 the console's rect list.
    // Indexed strips are refused: whether the console pipeline enables primitive restart (cut
    // indices) is not established, and drawing through a cut index would join unrelated strips.
    const bool rect = s->topology == 0x11, strip = s->topology == 5;
    if (!rect && s->topology != 4 && !(strip && vkb::get().cmd_set_primitive_topology))
        return refuse("topology not supported", s->topology);
    if (strip && index != nullptr)
        return refuse("indexed triangle strip (primitive restart state not established)");
    if (rect && count != 3)
        return refuse("rect list with a vertex count other than 3", count);
    if (rect && index != nullptr)
        return refuse("indexed rect list");
    if (s->rtv_count != 1)
        return refuse("render target configuration", s->rtv_count, s->dsv);
    // A bound depth-stencil view without a depth state on the pipeline is IGNORED (no depth test or
    // write): the console's depth state is not located. Such draws are counted so that a frame using
    // them is not mistaken for a verified one.
    if (s->dsv != 0 && !st.depth.set)
        stats::add(stats::kRdnaDrawsDepthIgnored);
    if (s->viewports != 1 || s->scissors != 1)
        return refuse("viewport / scissor not set");
    if (s->vertex_views == 0 || s->vb[0].stride == 0 || s->vb[0].stride > 0x3fff)
        return refuse("no usable vertex buffer 0");
    if (s->args[0].kind != 1)
        return refuse("root parameter 0 is not a descriptor table");
    // User SGPRs this path supplies (push words): VS s[0:1] the vertex table (from the IA view), s2
    // the base vertex, s8 the table of root parameter 0; PS s8 the same table. That root parameter
    // 0 lands in s8 of the VS too is a HYPOTHESIS: the title's VS efc741a5 loads its constant
    // buffer's V# through s8, and its metadata has the same 0x41 record (field 0x302) as the PS
    // c4ec50ad, whose s8 table is verified.
    // Root constants named by the stages' metadata (kind 0x2 records: root parameter `param`'s
    // first constant in user SGPR `sgpr`), and PS s11 (the UI's textured color-transform pixel
    // shaders load their S# from {s11, 0} + (s9 << 4); their metadata names s9: {0x2, param 1,
    // sgpr 9}). HYPOTHESES from a diagnostic boot (every refused draw of that kind): the kind 0x2
    // record's SGPR gets the parameter's first root constant (param 1 held root constants, a small
    // index below the sampler heap's size), and s11 = the bound sampler heap's address (below
    // 4 GiB, and 16-byte sampler descriptors match the shift by 4). Each is supplied only when
    // its source exists: the parameter holding root constants, a bound sampler heap below 4 GiB.
    // A stage reading any other user SGPR (a second table, an unnamed root constant) is refused:
    // those are not mapped yet. Root constants a stage does not read do not matter.
    uint32_t vs_supplied = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 8), ps_supplied = 1u << 8;
    uint32_t root_constant_sgpr[2][16] = {}; // [PS, VS][sgpr]
    if (st.records_ok)
        for (uint32_t k = 0; k < 2; ++k)
            for (uint32_t i = 0; i < st.record_count[k]; ++i) {
                const GfxRecord& r = st.records[k][i];
                if (r.kind != 0x2 || r.sgpr == 8 || (k == 1 && r.sgpr < 3) || s->args[r.param].kind != 5)
                    continue;
                root_constant_sgpr[k][r.sgpr] = s->consts[r.param][0];
                (k == 0 ? ps_supplied : vs_supplied) |= 1u << r.sgpr;
            }
    uint32_t ps_s11 = 0;
    if (const uint64_t sampler_heap = heap_base(l->descriptor_heaps[1]);
        sampler_heap != 0 && (sampler_heap >> 32) == 0 && (ps_supplied & (1u << 11)) == 0) {
        ps_supplied |= 1u << 11;
        ps_s11 = static_cast<uint32_t>(sampler_heap);
    }
    if ((st.vs_user_reads & ~vs_supplied) != 0 || (st.ps_user_reads & ~ps_supplied) != 0) {
        // Diagnostic for unmapped user SGPRs: the root arguments, the root constants and the
        // bound descriptor heaps, to tie each SGPR to its source.
        static constinit uint64_t shown = 0;
        if (rt::should_log(rt::bump(&shown), 6)) {
            Line ln;
            ln.str("d3d12_xs.dll: unsupplied user SGPRs").kv("vs_reads", st.vs_user_reads)
                .kv("ps_reads", st.ps_user_reads).kv("pso", reinterpret_cast<uint64_t>(s->pso))
                .kv("root_sig", reinterpret_cast<uint64_t>(s->root_sig));
            for (uint32_t i = 0; i < 4; ++i)
                if (s->args[i].kind != 0) {
                    ln.str(" arg").dec(i).str("=").dec(s->args[i].kind).str(":").hex(s->args[i].value);
                    if (s->args[i].kind == 5)
                        ln.str(" c").dec(i).str("=").hex(s->consts[i][0]).str(",").hex(s->consts[i][1])
                            .str(",").hex(s->consts[i][2]).str(",").hex(s->consts[i][3]);
                }
            for (uint32_t h = 0; h < 2; ++h) {
                uint32_t type = 0, n = 0, flags = 0;
                if (l->descriptor_heaps[h] != nullptr && heap_info(l->descriptor_heaps[h], &type, &n, &flags))
                    ln.str(" heap").dec(h).str("=type ").dec(type).str(" count ").dec(n).str(" base ")
                        .hex(heap_base(l->descriptor_heaps[h]));
            }
            ln.emit();
        }
        return refuse("a stage reads user SGPRs this path does not supply (VS mask a, PS mask b)",
                      st.vs_user_reads, st.ps_user_reads);
    }
    const uint64_t table_va = s->args[0].value;
    if ((table_va >> 32) != 0)
        return refuse("pixel-shader table address does not fit 32 bits", table_va);
    // The render target.
    HeapSlot slot{};
    ImageRef img{};
    if (!heap_locate(s->rtv[0], &slot) || slot.canonical == nullptr ||
        slot.canonical->kind != DescriptorKind::rtv || !resource_image(slot.canonical->resource, &img))
        return refuse("render target view does not resolve to an image");
    // The attachment's format is the RTV's (D3D12_RENDER_TARGET_VIEW_DESC.Format, 0 = the
    // resource's): an SRGB view encodes on write, as D3D12. Only UNORM <-> SRGB casts of 8-bit
    // RGBA / BGRA images are made (those images are created mutable, resource.cpp).
    uint32_t rtv_dxgi = 0;
    __builtin_memcpy(&rtv_dxgi, slot.canonical->view_desc, sizeof rtv_dxgi);
    const uint32_t rtv_vk = rtv_dxgi != 0 ? static_cast<uint32_t>(dxgi_vk_format(rtv_dxgi)) : 0;
    const uint32_t target_vk = rt::view_format(static_cast<uint32_t>(img.format), rtv_vk);
    if (target_vk == 0 || !rt::color_target_format(target_vk)) {
        static constinit uint64_t shown = 0;
        if (rt::should_log(rt::bump(&shown), 16))
            Line().str("d3d12_xs.dll: RDNA draw target format refused").kv("image_vk", static_cast<uint32_t>(img.format))
                .kv("rtv_dxgi", rtv_dxgi).kv("rtv_vk", rtv_vk).kv("width", img.width).kv("height", img.height).emit();
        return refuse("render target format not supported (a image VkFormat, b RTV DXGI format)",
                      static_cast<uint32_t>(img.format), rtv_dxgi);
    }
    img.format = static_cast<VkFormat>(target_vk);
    // Guest memory the shaders read: the vertex buffer, the descriptor table (as far as the
    // stages' s8 records reach, at least 64 bytes) and the constant buffer of every CBV record in
    // it (parse_graphics_records). Without usable metadata: one CBV, the table's first four
    // dwords (the earlier assumption, verified for the first title draws and right for them).
    uint32_t cbv_offset[2 * kGfxMaxRecords] = {};
    uint32_t cbv_count = 0;
    uint64_t table_bytes = 64;
    if (st.records_ok) {
        for (uint32_t k = 0; k < 2; ++k)
            for (uint32_t i = 0; i < st.record_count[k]; ++i) {
                const GfxRecord& r = st.records[k][i];
                if (r.kind == 0x2 || r.sgpr != 8) // root constants; other tables are refused above
                    continue;                      // when a stage reads their SGPR
                if ((r.offset + r.dwords) * 4ull > table_bytes)
                    table_bytes = (r.offset + r.dwords) * 4ull;
                bool seen = false;
                for (uint32_t j = 0; j < cbv_count; ++j)
                    seen |= cbv_offset[j] == r.offset;
                if (r.kind == 0x302 && !seen)
                    cbv_offset[cbv_count++] = r.offset;
            }
    } else {
        cbv_count = 1;
    }
    if (!va_import_guest(s->vb[0].address, s->vb[0].bytes, l->ownership) ||
        !va_import_guest(table_va, table_bytes, l->ownership))
        return refuse("guest memory of the vertex buffer or the table is not importable", s->vb[0].address, table_va);
    // The first CBV's V# and buffer are kept for the diagnostics below.
    uint32_t vsharp[4] = {};
    uint64_t cb_base = 0, cb_bytes = 0;
    for (uint32_t j = 0; j < cbv_count; ++j) {
        uint32_t v[4] = {};
        if (!read_guest(table_va + cbv_offset[j] * 4ull, v, sizeof v))
            return refuse("guest memory of the table is not readable", table_va, cbv_offset[j]);
        const uint64_t base = v[0] | (uint64_t{v[1] & 0xffff} << 32);
        // num_records counts elements of `stride` bytes, or bytes when the stride is 0 (as the
        // translator's range check). A V# with no records is never dereferenced (every read is
        // out of range and returns 0), so it needs no memory: the title binds such tables (s11).
        const uint64_t stride = (v[1] >> 16) & 0x3fff;
        const uint64_t bytes = stride != 0 ? stride * v[2] : v[2];
        if (bytes != 0 && !va_import_guest(base, bytes, l->ownership))
            return refuse("constant buffer of a table V# is not importable (a base, b bytes)", base, bytes);
        if (j == 0) {
            __builtin_memcpy(vsharp, v, sizeof v);
            cb_base = base;
            cb_bytes = bytes;
        }
    }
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
    trace_inputs(s->pso, table_va, cb_base, cb_bytes);
    {
        // Diagnostic: the root arguments and user SGPR reads of the first draws of each pipeline.
        static constinit const void* seen[64] = {};
        static constinit uint32_t seen_n = 0;
        bool known = false;
        for (uint32_t i = 0; i < seen_n; ++i)
            known |= seen[i] == s->pso;
        if (!known && seen_n < 64) {
            seen[seen_n++] = s->pso;
            Line ln;
            ln.str("d3d12_xs.dll: draw root arguments").kv("pso", reinterpret_cast<uint64_t>(s->pso))
                .kv("root_sig", reinterpret_cast<uint64_t>(s->root_sig))
                .kv("vs_reads", st.vs_user_reads).kv("ps_reads", st.ps_user_reads).kv("ps_textures", st.ps_textures);
            for (uint32_t i = 0; i < 8; ++i)
                if (s->args[i].kind != 0)
                    ln.str(" arg").dec(i).str("=").dec(s->args[i].kind).str(":").hex(s->args[i].value);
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
    d.strip = strip;
    d.cull_mode = st.cull_mode;
    d.front_face = st.front_face;
    // The depth-stencil view: a D32, D32S8 or D16 image, at the view's mip and slice (one slice:
    // the render pass has one layer), of the target's size. A read-only-depth view
    // (D3D12_DSV_FLAG_READ_ONLY_DEPTH) turns the pipeline's depth writes off.
    if (s->dsv != 0 && st.depth.set && st.depth.test) {
        HeapSlot ds{};
        ImageRef depth{};
        DsvTarget view{};
        const auto extent = [](uint32_t size, uint32_t mip) { return size >> mip != 0 ? size >> mip : 1u; };
        if (!heap_locate(s->dsv, &ds) || ds.canonical == nullptr ||
            ds.canonical->kind != DescriptorKind::dsv ||
            !resource_image(ds.canonical->resource, &depth) ||
            dsv_target(*ds.canonical, depth, &view) != nullptr || view.layers != 1 ||
            extent(depth.width, view.mip) != img.width || extent(depth.height, view.mip) != img.height)
            return refuse("depth-stencil view does not resolve to one depth slice of the target's size");
        d.depth = st.depth;
        if ((view.flags & 1) != 0)
            d.depth.write = 0;
        d.depth_image = reinterpret_cast<uint64_t>(depth.image);
        d.depth_owner = const_cast<void*>(ds.canonical->resource);
        d.depth_format = static_cast<uint32_t>(depth.format);
        d.depth_mip = view.mip;
        d.depth_layer = view.first_layer;
    }
    if (!st.blend_ok)
        return refuse(st.state_refusal != nullptr ? st.state_refusal : "pipeline state not supported");
    // Blending on the 32-bit float formats is optional in Vulkan (COLOR_ATTACHMENT_BLEND).
    if (st.blend.enable != 0 && (img.format == VK_FORMAT_R32_SFLOAT || img.format == VK_FORMAT_R32G32_SFLOAT ||
                                 img.format == VK_FORMAT_R32G32B32A32_SFLOAT) &&
        !vkb::get().blend_32bit_float)
        return refuse("blending on a 32-bit float target the device cannot blend", img.format);
    d.blend = st.blend;
    for (unsigned i = 0; i < 4; ++i)
        d.blend_constants[i] = s->blend_factor_set ? s->blend_factor[i] : 1.0f;
    if (rect) {
        // The geometry shader passes locations 0..n-1 and writes their flat copies 16..16+n-1
        // itself: the vertex outputs below 16 must be exactly 0..n-1 (the copies the vertex
        // shader also writes at 16 + n go unread), and the pixel shader may read only those.
        const uint32_t m = st.vs_params & 0xffff;
        const uint32_t reads_low = st.ps_smooth | (st.ps_flat & 0xffff), copies = st.ps_flat >> 16;
        if (m == 0 || (m & (m + 1)) != 0 || m > 0xff || (reads_low & ~m) != 0 || (copies & ~m) != 0)
            return refuse("vertex outputs are not locations 0..n-1 (rect list emulation)", st.vs_params,
                          st.ps_smooth | st.ps_flat);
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
    push[8] = static_cast<uint32_t>(table_va); // VS s8: root parameter 0 (HYPOTHESIS, above)
    push[16 + 8] = static_cast<uint32_t>(table_va);
    // Root constants named by the metadata, then PS s11 (HYPOTHESES, above).
    for (uint32_t r = 0; r < 16; ++r) {
        if ((ps_supplied >> r) & 1 && r != 8)
            push[16 + r] = root_constant_sgpr[0][r];
        if ((vs_supplied >> r) & 1 && r > 2 && r != 8)
            push[r] = root_constant_sgpr[1][r];
    }
    if (ps_s11 != 0)
        push[16 + 11] = ps_s11;
    Sampled sampled;
    GatherScope gathers{d.textures, kMaxTextures};
    LateBinding* late = nullptr;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (st.ps_textures != 0) {
        late = static_cast<LateBinding*>(HeapAlloc(
            GetProcessHeap(), 8, sizeof(LateBinding) + st.ps_node_count * sizeof(ExprNode)));
        if (late == nullptr)
            return refuse("out of memory");
        late->target = img.image;
        late->count = st.ps_textures;
        late->node_count = st.ps_node_count;
        __builtin_memcpy(late->user, push + 16, sizeof late->user);
        __builtin_memcpy(late->refs, st.ps_texture_refs, st.ps_textures * sizeof(TextureRef));
        __builtin_memcpy(late->nodes, st.ps_nodes, st.ps_node_count * sizeof(ExprNode));
        for (uint32_t i = 0; i < st.ps_textures; ++i)
            late->dims[i] = texture_dim(st, i);
        for (uint32_t i = 0; i < st.ps_textures; ++i) {
            char why[96] = {};
            const char* reason =
                evaluate_pair(l, late->nodes, late->node_count, late->refs[i], late->user, late->words[i])
                    ? resolve_texture(l, late->words[i], late->dims[i], img.image,
                                      d.textures[i], &sampled.resource[i], why, sizeof why)
                    : "T# / S# cannot be evaluated from the user SGPRs and memory";
            if (reason != nullptr) {
                refuse(reason, i, st.ps_textures);
                late_bindings_free(late);
                return;
            }
        }
        d.set_out = &set;
    }
    d.vertex_count = count;
    d.instances = instances;
    d.first_vertex = first;
    d.first_instance = first_instance;
    if (index != nullptr) {
        const uint64_t ia = s->index_view[0];
        const uint32_t ib_bytes = static_cast<uint32_t>(s->index_view[1]);
        const uint32_t format = static_cast<uint32_t>(s->index_view[1] >> 32);
        const uint32_t size = format == 57 ? 2 : format == 42 ? 4 : 0;
        if (size == 0)
            return refuse("index format not R16_UINT / R32_UINT", format);
        if ((uint64_t{first} + count) * size > ib_bytes)
            return refuse("index range outside the index buffer view", first, count);
        VkBuffer ib = VK_NULL_HANDLE;
        uint64_t ib_offset = 0;
        if (ia == 0 || (ia % size) != 0 || !va_import_guest(ia, ib_bytes, l->ownership) ||
            !va_to_buffer(ia, ib_bytes, &ib, &ib_offset, l->ownership))
            return refuse("index buffer memory is not importable", ia, ib_bytes);
        d.indexed = true;
        d.vertex_offset = index->base;
        d.index_buffer = reinterpret_cast<uint64_t>(ib);
        d.index_offset = ib_offset;
        d.index_type = size == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    }
    d.cache = st.cache;
    if (!graphics_rdna_draw(l, d)) {
        late_bindings_free(late);
        return refuse("pipeline creation or recording failed");
    }
    if (late != nullptr) {
        late->set = set;
        late->next = l->ownership->late;
        l->ownership->late = late;
    }
    stats::add(stats::kRdnaDrawsRecorded);
    trace_target(d.owner, d.width, d.height, index != nullptr);
    video_note_draw(s->pso, table_va);
    if (const void* logged_pso = nullptr; const uint64_t seq = draw_log_take(&logged_pso)) {
        Line ln;
        ln.str("d3d12_xs.dll: draw-log").kv("seq", seq);
        draw_log_pipeline(ln, s->pso);
        ln.kv("target", reinterpret_cast<uint64_t>(d.owner)).kv("w", d.width).kv("h", d.height)
            .kv("fmt", static_cast<uint32_t>(d.format)).kv("textures", st.ps_textures);
        for (uint32_t i = 0; i < st.ps_textures; ++i) {
            const RdnaDraw::Texture& t = d.textures[i];
            ln.str(" tex").dec(i).str("=");
            if (t.null_texture)
                ln.str("null");
            else
                ln.str(t.image != 0 ? "rt:" : "guest:").hex(t.view.address).str(":").dec(t.view.width)
                    .str("x").dec(t.view.height).str(":vk").dec(t.view.format).str(":m").dec(t.view.levels)
                    .str(":sw").dec(t.view.swizzle[0]).dec(t.view.swizzle[1]).dec(t.view.swizzle[2])
                    .dec(t.view.swizzle[3]);
            if (!t.null_texture && t.image == 0)
                draw_log_texel_peek(ln, t.view.address);
            // A render target's guest memory too: what the title wrote there on the CPU, which
            // the target's own image does not see.
            if (!t.null_texture)
                draw_log_texture_dump(ln, t.view);
        }
        ln.kv("count", count).kv("indexed", index != nullptr ? 1u : 0u).kv("topology", s->topology)
            .kv("blend", st.blend.enable != 0 ? (st.blend.src | st.blend.dst << 8 | st.blend.src_alpha << 16 | st.blend.dst_alpha << 24) : 0u)
            .kv("wmask", st.blend.write_mask);
        uint32_t cb[8] = {};
        if (cb_bytes >= sizeof cb && read_guest(cb_base, cb, sizeof cb)) {
            ln.str(" cb:");
            for (uint32_t i = 0; i < 8; ++i)
                ln.str(" ").hex_digits(cb[i], 8);
        }
        ln.emit();
    }
    if (index != nullptr)
        stats::add(stats::kRdnaIndexedRecorded);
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

__attribute__((noinline)) void rdna_video_dump() {
    const uint64_t table = __atomic_load_n(&g_vdump_table, __ATOMIC_ACQUIRE);
    if (video_dump_ps() == 0 || table == 0)
        return;
    uint32_t t[64] = {};
    if (!read_guest(table, t, sizeof t))
        return;
    Line ln;
    ln.str("d3d12_xs.dll: video capture").kv("table", table);
    const uint32_t offs[3] = {0x20u, 0x40u, 0x60u};
    for (uint32_t off : offs) {
        TextureView v{};
        char why[96] = {};
        if (!describe_texture(t + off / 4, &v, why, sizeof why)) {
            ln.str(" T#").hex(off).str("=undescribed");
            continue;
        }
        const uint64_t bytes = uint64_t{v.width} * v.height * (v.texel_bytes ? v.texel_bytes : 1);
        auto* buf = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), 0, bytes));
        if (buf == nullptr)
            continue;
        char kind[48] = "txplane-";
        kind[8] = static_cast<char>('0' + off / 0x20);
        kind[9] = 0;
        const uint64_t h = read_gpu_view(v.address, buf, bytes) ? dump_blob(kind, buf, bytes) : 0;
        HeapFree(GetProcessHeap(), 0, buf);
        ln.str(" T#").hex(off).str("=").hex(v.address).str(":").dec(v.width).str("x").dec(v.height)
            .str(":vk").dec(v.format).str(":blob").hex(h);
    }
    ln.emit();
    // The CB of the V# at table + 0xc0 (36 dwords: the matrix, offsets, 0x70 LUT switch, 0x80 Y floor).
    const uint64_t cb = t[0xc0 / 4] | (uint64_t{t[0xc0 / 4 + 1] & 0xffff} << 32);
    uint32_t c[36] = {};
    if (read_guest(cb, c, sizeof c)) {
        Line l2;
        l2.str("d3d12_xs.dll: video capture cb").kv("address", cb).str(":");
        for (uint32_t i = 0; i < 36; ++i)
            l2.str(" ").hex_digits(c[i], 8);
        l2.emit();
    }
}

void rdna_trace_dump(const void* presented) {
    rdna_video_dump();
    TracedTarget taken[16];
    AcquireSRWLockExclusive(&g_targets_lock);
    for (uint32_t i = 0; i < 16; ++i) {
        taken[i] = g_targets[i];
        g_targets[i] = {};
    }
    const uint32_t overflow = g_target_overflow;
    g_target_overflow = 0;
    ReleaseSRWLockExclusive(&g_targets_lock);
    for (TracedTarget& t : taken) {
        if (t.owner == nullptr)
            continue;
        Line()
            .str("d3d12_xs.dll: draw target since the last dump")
            .kv("resource", reinterpret_cast<uint64_t>(t.owner))
            .kv("width", t.width)
            .kv("height", t.height)
            .kv("draws", t.draws)
            .kv("indexed", t.indexed)
            .str(t.owner == presented ? " (the presented resource)" : "")
            .emit();
        // Reading targets back (D3D12XS_TARGET_DUMP=1) stalls the present thread for seconds per
        // 4K target: in the first frames that trips the title's frame watchdog (boot s15: 8 of 8
        // boots; a 3 s Sleep in its place did the same), so it is opt-in.
        if (t.owner != presented && target_dump_enabled())
            resource_dump_ppm(t.owner, "target");
        auto* o = static_cast<Object*>(const_cast<void*>(t.owner));
        using Release = uint32_t (*)(Object*);
        reinterpret_cast<Release>(o->vtable[2])(o);
    }
    if (overflow != 0)
        Line().str("d3d12_xs.dll: draw targets not traced (more than 16)").kv("draws", overflow).emit();
    for (const TracedDraw& t : g_traced) {
        if (t.pso == nullptr)
            continue;
        Line l;
        l.str("d3d12_xs.dll: traced draw inputs now").kv("pso", reinterpret_cast<uint64_t>(t.pso))
            .kv("table", t.table).str(" table:");
        uint32_t w[32] = {};
        const bool got = read_guest(t.table, w, sizeof w);
        if (got)
            for (uint32_t v : w)
                l.str(" ").hex_digits(v, 8);
        l.emit();
        // Every 4-dword group of the table that looks like a buffer V# (records != 0, a 48-bit
        // base): the first dwords of its buffer now.
        for (uint32_t g = 0; got && g < 32; g += 4) {
            const uint64_t base = w[g] | (uint64_t{w[g + 1] & 0xffff} << 32);
            const uint32_t stride = (w[g + 1] >> 16) & 0x3fff, records = w[g + 2];
            if (base == 0 || records == 0 || records > (1u << 24))
                continue;
            Line v;
            v.str("d3d12_xs.dll: traced V# at table +").hex(g * 4).kv("base", base).kv("stride", stride)
                .kv("records", records).str(" data:");
            uint32_t d[16] = {};
            if (read_guest(base, d, sizeof d))
                for (uint32_t x : d)
                    v.str(" ").hex_digits(x, 8);
            else
                v.str(" (not readable)");
            v.emit();
        }
        Line c;
        c.str("d3d12_xs.dll: traced draw inputs now").kv("cb", t.cb).kv("bytes", t.cb_bytes).str(" cb:");
        uint32_t cbw[24] = {};
        const uint64_t n = t.cb_bytes < sizeof cbw ? t.cb_bytes : sizeof cbw;
        if (n != 0 && read_guest(t.cb, cbw, n))
            for (uint64_t i = 0; i < n / 4; ++i)
                c.str(" ").hex_digits(cbw[i], 8);
        c.emit();
    }
}

void rdna_setup(void** vt) {
    vt[12] = reinterpret_cast<void*>(&draw);
    vt[13] = reinterpret_cast<void*>(&draw_indexed);
    vt[20] = reinterpret_cast<void*>(&set_topology);
    vt[21] = reinterpret_cast<void*>(&set_viewports);
    vt[22] = reinterpret_cast<void*>(&set_scissors);
    vt[23] = reinterpret_cast<void*>(&set_blend_factor);
    vt[24] = reinterpret_cast<void*>(&set_stencil_ref);
    vt[34] = reinterpret_cast<void*>(&set_root_signature);
    vt[36] = reinterpret_cast<void*>(&set_root_table);
    vt[38] = reinterpret_cast<void*>(&set_root_constant);
    vt[40] = reinterpret_cast<void*>(&set_root_constants);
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

bool read_guest_memory(uint64_t va, void* out, uint64_t bytes) {
    return read_guest(va, out, bytes);
}

} // namespace d3d

// Test hook (exported): reads `count` (x, y) RGBA8 pixels of a title render-target resource into
// `rgba`. Waits for the queue to go idle. Returns 0 on success.
extern "C" int32_t XRuntimeProbeTexture(void* resource, const uint32_t* xy, uint32_t count, uint32_t* rgba) {
    return d3d::resource_probe_pixels(resource, xy, count, rgba) ? 0 : static_cast<int32_t>(0x80004005);
}
// Test hook (exported): reads `count` (x, y) pixels of mip `mip`, slice `layer` of a depth resource:
// the stored depth (D32 float bits, D16 value) and the stencil (0 without one). Returns 0 on success.
extern "C" int32_t XRuntimeProbeDepthStencil(void* resource, const uint32_t* xy, uint32_t count, uint32_t mip,
                                             uint32_t layer, uint32_t* depth, uint32_t* stencil) {
    return d3d::resource_probe_depth(resource, xy, count, mip, layer, depth, stencil)
               ? 0 : static_cast<int32_t>(0x80004005);
}
