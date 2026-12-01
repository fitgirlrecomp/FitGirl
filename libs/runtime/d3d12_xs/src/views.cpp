// View creation: ID3D12Device::CreateShaderResourceView (device slot 18),
// CreateUnorderedAccessView (19), CreateRenderTargetView (20) and CreateDepthStencilView (21),
// public order. The title's SRV wrapper (exe+0x140164ee0)
// calls (resource, desc, dest) and then writes back the descriptor's cache lines with clwb, so
// the console GPU reads the bytes the call leaves in the heap memory.
//
// ADR-0001: a view call writes three things.
//   1. Guest bytes at `dest` (`increment` bytes; AMD hardware descriptor format, ASSUMED).
//   2. The canonical entry of the slot (objects.hpp CanonicalDescriptor).
//   3. The host descriptor: not built yet (no host descriptor heap exists until shaders run).
//
// Implemented: resource == null, the null descriptor. Guest bytes: all zero (ASSUMED: AMD treats
// an all-zero resource descriptor as invalid and reads through it return zero; not checked on
// AMD hardware). Host plan: a robustness2 null descriptor, which the T4 test
// tests/gpu/null_descriptor shows reads zero for all six descriptor types on the target host.
// That test also shows the NVIDIA null *image* descriptors are not zero bytes (ffffffff), so a
// zeroed host heap is not a heap of null descriptors; the host side has to write them.
// Also implemented: views of this layer's resources, buffer and texture (canonical entry with
// the resource, its address and desc). Guest bytes: a Texture2D / Texture2DArray SRV gets its
// RDNA2 T# (rt/rdna_descriptors.hpp; the title copies these bytes into the tables its shaders
// read, boot s15) when the view is in the encoder's subset, else zeros (a null T#, counted in
// srv_tsharp_not_encoded and logged). Buffer views and UAVs: zeros (V# and storage T# not
// encoded yet). Not implemented: default views (null desc), UAV counters. They stop with a
// diagnostic instead of pretending.
//
// Console slot 70 (exe+0x144ecc800, called from the texture-view builder at exe+0x144ecc510
// when a texture has no D3D resource object): (const D3D12_RESOURCE_DESC*, view struct, dest).
// The builder writes the resource desc with the public field layout (Dimension 3, Width, Height,
// DepthOrArraySize, MipLevels, Format, SampleDesc.Count = 1 << n, Flags) into exactly 56 bytes
// of its frame, and the view struct into 64 zeroed bytes: the SRV desc (40), the texture's GPU
// virtual address at +0x28 (exe+0x144ecc8f0: the resource's GetGPUVirtualAddress, or its
// address remapped through a title range table), and a u32 at +0x3c (3, or another value from
// texture flags; meaning unknown). Recorded: the canonical entry, with both structs and the
// address. Guest bytes: the T# (2D textures) or V# (buffers: the builder passes buffer descs
// through this slot too) the encoders below produce, else zeros.
//
// View descs: the public layouts (SRV/UAV 40 bytes, RTV/DSV 24). The title's first SRV calls confirm the SRV
// header (Format, ViewDimension, Shader4ComponentMapping = 0x1688, the D3D12 default mapping).
//   D3D12_SHADER_RESOURCE_VIEW_DESC:  Format, ViewDimension, Shader4ComponentMapping, union @16.
//   D3D12_UNORDERED_ACCESS_VIEW_DESC: Format, ViewDimension, union @8 (Buffer: FirstElement,
//                                     NumElements, StructureByteStride, CounterOffsetInBytes,
//                                     Flags).
//   D3D12_RENDER_TARGET_VIEW_DESC:    Format, ViewDimension, union @8 (16 bytes).
//   D3D12_DEPTH_STENCIL_VIEW_DESC:    Format, ViewDimension, Flags, union @12 (12 bytes).
#include <rt/diag.hpp>

#include "objects.hpp"
#include "stats.hpp"
#include <rt/rdna_descriptors.hpp>
#include <rt/resource_size.hpp>
#include <rt/texture_swizzle.hpp>

extern "C" {
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}

namespace d3d {
namespace {

using rt::Line;

constexpr uint32_t kViewDescBytes = 40; // the largest public view desc

enum class ViewType { srv, uav, rtv, dsv };

struct ViewCall {
    const char* name; // for diagnostics
    ViewType type;
    uint32_t desc_bytes; // public desc size: SRV/UAV 40, RTV/DSV 24
    DescriptorKind null_kind;
    DescriptorKind buffer_kind;  // RTV/DSV: same as texture_kind
    DescriptorKind texture_kind;
};
constexpr ViewCall kSrv{"CreateShaderResourceView", ViewType::srv, 40, DescriptorKind::null_srv,
                        DescriptorKind::srv_buffer, DescriptorKind::srv_texture};
constexpr ViewCall kUav{"CreateUnorderedAccessView", ViewType::uav, 40, DescriptorKind::null_uav,
                        DescriptorKind::uav_buffer, DescriptorKind::uav_texture};
constexpr ViewCall kRtv{"CreateRenderTargetView", ViewType::rtv, 24, DescriptorKind::null_rtv,
                        DescriptorKind::rtv, DescriptorKind::rtv};
constexpr ViewCall kDsv{"CreateDepthStencilView", ViewType::dsv, 24, DescriptorKind::null_dsv,
                        DescriptorKind::dsv, DescriptorKind::dsv};

// The resource dimension (1 buffer, 2/3/4 texture 1D/2D/3D) a view dimension needs; 0 unknown.
//   SRV: 1 BUFFER, 2/3 TEXTURE1D(ARRAY), 4-7 TEXTURE2D(ARRAY, MS, MSARRAY), 8 TEXTURE3D,
//        9/10 TEXTURECUBE(ARRAY), 11 RAYTRACING_ACCELERATION_STRUCTURE.
//   UAV, RTV: 1 BUFFER, 2/3 TEXTURE1D(ARRAY), 4/5 TEXTURE2D(ARRAY), 6/7 TEXTURE2DMS(ARRAY),
//        8 TEXTURE3D.
//   DSV: 1/2 TEXTURE1D(ARRAY), 3/4 TEXTURE2D(ARRAY), 5/6 TEXTURE2DMS(ARRAY).
uint32_t resource_dimension_for(const ViewCall& v, uint32_t view_dim) {
    if (v.type == ViewType::dsv) {
        if (view_dim == 1 || view_dim == 2)
            return 2;
        return view_dim >= 3 && view_dim <= 6 ? 3 : 0;
    }
    const bool srv = v.type == ViewType::srv;
    if (view_dim == 1 || (srv && view_dim == 11))
        return 1;
    if (view_dim == 2 || view_dim == 3)
        return 2;
    if ((view_dim >= 4 && view_dim <= 7) || (srv && (view_dim == 9 || view_dim == 10)))
        return 3;
    if (view_dim == 8)
        return 4;
    return 0;
}

// The Buffer member of the SRV/UAV desc union.
struct BufferView {
    uint64_t first_element;
    uint32_t num_elements;
    uint32_t stride;
    uint32_t flags; // D3D12_BUFFER_SRV/UAV_FLAG_RAW = 1
};
BufferView buffer_view(const ViewCall& v, const uint8_t* desc) {
    BufferView b{};
    const uint32_t at = v.type == ViewType::srv ? 16 : 8;
    __builtin_memcpy(&b.first_element, desc + at, 8);
    __builtin_memcpy(&b.num_elements, desc + at + 8, 4);
    __builtin_memcpy(&b.stride, desc + at + 12, 4);
    __builtin_memcpy(&b.flags, desc + 32, 4); // SRV: +16+16; UAV: +8+24 (after CounterOffset)
    return b;
}

void log_view(const ViewCall& v, uint64_t n, const void* resource, const void* desc,
              uint64_t dest, const HeapSlot& slot, void* caller) {
    Line l;
    l.str("d3d12_xs.dll: ")
        .str(v.name)
        .str(" #")
        .dec(n)
        .kv("resource", reinterpret_cast<uint64_t>(resource))
        .kv("dest", dest)
        .kv("heap_type", slot.heap_type)
        .kv("index", slot.index)
        .kv("caller", reinterpret_cast<uint64_t>(caller));
    if (desc != nullptr) {
        const auto* w = static_cast<const uint32_t*>(desc);
        l.kv("format", w[0]).kv("dimension", w[1]);
        if (v.type == ViewType::srv || v.type == ViewType::dsv)
            l.kv(v.type == ViewType::srv ? "mapping" : "dsv_flags", w[2]);
        l.str(" desc=");
        const auto* b = static_cast<const uint8_t*>(desc);
        for (uint32_t i = 0; i < v.desc_bytes; ++i)
            l.hex_digits(b[i], 2);
    }
    l.emit();
}

[[noreturn]] void unsupported(const ViewCall& v, const char* why, const void* resource,
                              const void* desc, uint64_t dest, void* caller) {
    Line().str("d3d12_xs.dll: ").str(v.name).str(": ").str(why).str(", not implemented")
        .kv("resource", reinterpret_cast<uint64_t>(resource))
        .kv("desc", reinterpret_cast<uint64_t>(desc))
        .kv("dest", dest)
        .emit();
    rt::stub("d3d12_xs.dll", "ID3D12Device::Create*View(unsupported view)", caller,
             reinterpret_cast<uint64_t>(resource), reinterpret_cast<uint64_t>(desc), dest, 0);
}

void write_null_view(const ViewCall& v, const void* desc, const HeapSlot& slot) {
    for (uint32_t i = 0; i < slot.increment; ++i)
        slot.guest[i] = 0;
    CanonicalDescriptor* c = slot.canonical;
    *c = CanonicalDescriptor{};
    c->kind = v.null_kind;
    c->resource = nullptr;
    __builtin_memcpy(c->view_desc, desc, v.desc_bytes);
    stats::add(stats::kViewsNull);
}

// Census of the texture SRVs, by (outcome, format, view dimension, resource layout): printed with
// the periodic frame stats (srv_census_dump) and every D3D12XS_CENSUS_EVERY presents, so encoder
// work follows what the title creates. The outcome is the reason a T# was not encoded, or
// kEncoded. The layout is the resource desc's Layout (console values 0x100 + an AMD swizzle mode:
// ASSUMED, xg.cpp); encoded T#s are linear (SW_MODE 0) whatever it says, so the census shows how
// many encoded views may describe tiled memory as linear.
struct CensusEntry {
    const char* why; // a string literal of encode_srv_bytes: compared by address
    uint32_t format, dim, layout;
    uint64_t count;
};
constexpr const char* kEncoded = "encoded";
constexpr const char* kEncodedRebased = "encoded, rebased at the first mip / slice";
constexpr const char* kEncodedTiled = "encoded, console tiled layout";
constexpr const char* kUavEncoded = "UAV: storage T# (linear)"; // texture UAVs share the census
constexpr unsigned kCensus = 128;
constinit CensusEntry g_census[kCensus] = {};
constinit void* g_census_lock = nullptr;
constinit uint64_t g_census_overflow = 0;

void srv_census_note(const char* why, uint32_t format, uint32_t dim, uint32_t layout) {
    AcquireSRWLockExclusive(&g_census_lock);
    bool done = false;
    for (CensusEntry& e : g_census) {
        if (e.why == nullptr) {
            e = CensusEntry{why, format, dim, layout, 1};
            done = true;
            break;
        }
        if (e.why == why && e.format == format && e.dim == dim && e.layout == layout) {
            ++e.count;
            done = true;
            break;
        }
    }
    if (!done)
        ++g_census_overflow;
    ReleaseSRWLockExclusive(&g_census_lock);
}

} // namespace

// Texture-memory samples (diagnostic, D3D12XS_SRV_SAMPLE_DUMP=1): the first texture SRV of each
// (format, Layout, slot 70 or resource view) is remembered, and at the next census dump its memory (the size of
// this layer's linear layout of the whole resource, at most 16 MiB) is written to
// D3D12XS_IMAGE_DUMP as txv-f<format> (slot 70) / txr-f<format> (resource view)-l<layout>-<width>x<height>x<depth>-m<mips>-d<dim>-<hash>.bin,
// so whether the title's streamed texels are linear or AMD-tiled can be checked offline. Derived
// from the title: outside the repository.
struct TextureSample {
    uint64_t address;
    ResourceDesc rd;
    bool dumped;
    bool resource; // a CreateShaderResourceView of a resource (else slot 70)
};
constexpr unsigned kTextureSamples = 48;
constinit TextureSample g_samples[kTextureSamples] = {};
constinit unsigned g_sample_count = 0;

bool sample_dump_enabled() {
    static constinit int on = -1;
    if (on < 0) {
        char v[4] = {};
        on = GetEnvironmentVariableA("D3D12XS_SRV_SAMPLE_DUMP", v, sizeof v) == 1 && v[0] == '1';
    }
    return on == 1;
}

void note_texture_sample(uint64_t address, const ResourceDesc& rd, bool resource) {
    if (!sample_dump_enabled() || rd.dimension < 2 || rd.dimension > 4)
        return;
    AcquireSRWLockExclusive(&g_census_lock);
    bool seen = false;
    for (unsigned i = 0; i < g_sample_count; ++i)
        seen |= g_samples[i].rd.format == rd.format && g_samples[i].rd.layout == rd.layout &&
                g_samples[i].resource == resource;
    if (!seen && g_sample_count < kTextureSamples)
        g_samples[g_sample_count++] = TextureSample{address, rd, false, resource};
    ReleaseSRWLockExclusive(&g_census_lock);
}

void put_dec(char*& o, uint64_t v) {
    char t[24];
    int n = 0;
    do {
        t[n++] = static_cast<char>('0' + v % 10);
        v /= 10;
    } while (v != 0);
    while (n > 0)
        *o++ = t[--n];
}

void dump_texture_samples() { // called with g_census_lock held
    bool pending = false;
    for (unsigned i = 0; i < g_sample_count; ++i)
        pending |= !g_samples[i].dumped;
    if (!pending)
        return;
    constexpr uint64_t kMax = 16ull << 20;
    void* buffer = HeapAlloc(GetProcessHeap(), 0, kMax);
    if (buffer == nullptr)
        return;
    for (unsigned i = 0; i < g_sample_count; ++i) {
        TextureSample& t = g_samples[i];
        if (t.dumped)
            continue;
        t.dumped = true;
        const rt::TextureShape shape{t.rd.dimension, t.rd.width, t.rd.height,
                                     t.rd.depth_or_array_size, t.rd.mip_levels, t.rd.format};
        uint64_t bytes = rt::layout_bytes(shape);
        if (bytes == 0)
            continue;
        if (bytes > kMax)
            bytes = kMax;
        // Shrink to what is readable (a resource near the end of a mapping).
        while (bytes >= 4096 && !read_guest_memory(t.address, buffer, bytes))
            bytes /= 2;
        if (bytes < 4096)
            continue;
        char kind[96];
        char* o = kind;
        for (const char* k = t.resource ? "txr-f" : "txv-f"; *k; ++k) *o++ = *k;
        put_dec(o, t.rd.format);
        for (const char* k = "-l"; *k; ++k) *o++ = *k;
        put_dec(o, t.rd.layout);
        *o++ = '-';
        put_dec(o, t.rd.width);
        *o++ = 'x';
        put_dec(o, t.rd.height);
        *o++ = 'x';
        put_dec(o, t.rd.depth_or_array_size);
        for (const char* k = "-m"; *k; ++k) *o++ = *k;
        put_dec(o, t.rd.mip_levels);
        for (const char* k = "-d"; *k; ++k) *o++ = *k;
        put_dec(o, t.rd.dimension);
        *o = 0;
        const uint64_t hash = dump_blob(kind, buffer, bytes);
        Line().str("d3d12_xs.dll: texture sample dumped ").str(kind).kv("address", t.address)
            .kv("bytes", bytes).kv("hash", hash).emit();
    }
    HeapFree(GetProcessHeap(), 0, buffer);
}

void srv_census_dump() {
    AcquireSRWLockExclusive(&g_census_lock);
    dump_texture_samples();
    for (const CensusEntry& e : g_census) {
        if (e.why == nullptr)
            break;
        Line()
            .str(e.why == kEncodedTiled ? "d3d12_xs.dll: srv census: T# (tiled)"
                 : e.why == kEncoded || e.why == kEncodedRebased || e.why == kUavEncoded
                     ? "d3d12_xs.dll: srv census: T# (linear)"
                     : "d3d12_xs.dll: srv census: no T#")
            .kv("format", e.format)
            .kv("dim", e.dim)
            .kv("layout", e.layout)
            .kv("count", e.count)
            .str(" (")
            .str(e.why)
            .str(")")
            .emit();
    }
    if (g_census_overflow != 0)
        Line().str("d3d12_xs.dll: srv census: other combinations").kv("count", g_census_overflow).emit();
    ReleaseSRWLockExclusive(&g_census_lock);
}

namespace {

// D3D12XS_TILED_TEXTURES=0: every texture SRV in the layer's linear layout, as before the console's
// tiled layouts were modelled (the negative control of RAI-26: streamed textures sample as stripes).
bool tiled_textures_enabled() {
    static constinit int on = -1;
    if (on < 0) {
        char v[4] = {};
        on = !(GetEnvironmentVariableA("D3D12XS_TILED_TEXTURES", v, sizeof v) == 1 && v[0] == '0');
    }
    return on == 1;
}

// The swizzle mode of a resource's memory on the console (rt::console_swizzle_mode), from its desc
// and the placement this layer grants it (rt::resource_alignment, as GetResourceAllocationInfo).
uint32_t resource_swizzle_mode(const ResourceDesc& rd) {
    const rt::ResourceShape shape{rd.dimension, rd.width, rd.height, rd.depth_or_array_size, rd.mip_levels,
                                  rd.format, rd.sample_count,
                                  rt::small_resource(rd.dimension, rd.alignment, rd.flags, rd.sample_count), rd.layout};
    return rt::console_swizzle_mode(rd.dimension, rd.layout, rt::resource_alignment(shape), rd.flags,
                                    rd.sample_count);
}

// The guest bytes of a texture SRV: the RDNA2 T# the console GPU would read (rt/rdna_descriptors.hpp)
// when the view is in the encoder's subset; otherwise they stay zero (a null T#), counted and
// logged with what was not encodable.
void encode_srv_bytes(const uint8_t* desc, uint64_t address, const ResourceDesc& rd, const HeapSlot& slot) {
    uint32_t w[10] = {};
    __builtin_memcpy(w, desc, sizeof w);
    const uint32_t format = w[0], dim = w[1], mapping = w[2];
    // Texture2D: MostDetailedMip, MipLevels, PlaneSlice @16; Texture2DArray: MostDetailedMip,
    // MipLevels, FirstArraySlice, ArraySize, PlaneSlice @16.
    const bool array = dim == 5;
    const uint32_t first_mip = w[4], mips = w[5], first_slice = array ? w[6] : 0,
                   slices = array ? w[7] : 1, plane = array ? w[8] : w[6];
    const uint32_t resource_mips = rd.mip_levels != 0 ? rd.mip_levels : 1;
    const uint32_t resource_slices = rd.depth_or_array_size != 0 ? rd.depth_or_array_size : 1;
    const uint32_t levels = mips == 0xffffffffu ? resource_mips - (first_mip < resource_mips ? first_mip : 0) : mips;
    const char* why =
        (dim != 4 && dim != 5) ? "view dimension (Texture2D / 2DArray only)"
        : rd.sample_count > 1  ? "multisampled resource"
        : plane != 0           ? "plane slice not 0"
        : first_mip >= resource_mips || levels == 0 || levels > resource_mips - first_mip
            ? "mip range"
        : first_slice >= resource_slices || slices == 0 || slices > resource_slices - first_slice
            ? "array range"
        : slot.increment < 32 ? "descriptor slot smaller than a T#"
                              : nullptr;
    // Resources in the console's tiled layout (rt/texture_swizzle.hpp: what the title's packs hold
    // and it reads unchanged into their memory): the T# carries the swizzle mode and the
    // resource's mip count. Such views start at mip 0 / slice 0: a later start needs BASE_LEVEL /
    // BASE_ARRAY, which the draw path does not take yet (counted).
    const uint32_t sw = why == nullptr && tiled_textures_enabled() ? resource_swizzle_mode(rd) : rt::kSwLinear;
    rt::TiledLayout tiled{};
    if (sw != rt::kSwLinear) {
        const rt::TextureShape shape{3, rd.width, rd.height, static_cast<uint16_t>(resource_slices), rd.mip_levels,
                                     rd.format};
        if (first_mip != 0 || first_slice != 0)
            why = "console tiled layout: most detailed mip / first slice not 0";
        else if (!rt::tiled_layout(shape, sw, &tiled) || tiled.mips < levels)
            why = "console tiled layout: shape or format not modelled";
    }
    // A view from a later mip / slice is the standalone texture at its first subresource
    // (rt::rebase_texture_view: exact in the linear layout, or refused).
    uint64_t base = address;
    uint32_t width = static_cast<uint32_t>(rd.width), height = rd.height;
    const bool rebased = why == nullptr && (first_mip != 0 || first_slice != 0);
    if (rebased) {
        const rt::TextureShape shape{3,
                                     rd.width,
                                     rd.height,
                                     static_cast<uint16_t>(resource_slices),
                                     static_cast<uint16_t>(resource_mips),
                                     rd.format};
        rt::RebasedView v{};
        // A render-target / depth resource's contents live in its image, which draws find by the
        // resource's base address only (resource_rendered_at): such views stay null.
        if ((rd.flags & 0x3) != 0)
            why = "most detailed mip / first slice not 0 of a render-target or depth resource";
        else if (rd.mip_levels == 0 || rd.dimension != 3 ||
                 !rt::rebase_texture_view(shape, first_mip, levels, first_slice, slices, &v))
            why = "most detailed mip / first slice not 0 (array view of part of the mip chain)";
        else
            base = address + v.offset, width = v.width, height = v.height;
    }
    uint32_t t[8] = {};
    if (why == nullptr) {
        const rt::TextureSrv s{base, format, width, height, levels, slices, array, mapping, sw,
                               sw != rt::kSwLinear ? tiled.mips : 0};
        if (!rt::encode_texture_srv(s, t))
            why = "format, address or size outside the T# encoder";
    }
    if (why != nullptr) {
        static constinit uint64_t refused = 0;
        stats::add(stats::kSrvNotEncoded);
        srv_census_note(why, format, dim, rd.layout);
        if (rt::should_log(rt::bump(&refused), 16))
            Line().str("d3d12_xs.dll: CreateShaderResourceView: T# NOT encoded (null descriptor left): ")
                .str(why).kv("format", format).kv("dim", dim).kv("width", rd.width).kv("height", rd.height)
                .kv("address", address).emit();
        return;
    }
    __builtin_memcpy(slot.guest, t, sizeof t);
    srv_census_note(sw != rt::kSwLinear ? kEncodedTiled : rebased ? kEncodedRebased : kEncoded, format, dim, rd.layout);
    stats::add(stats::kSrvEncoded);
}

// The guest bytes of a texture UAV: an RDNA2 storage T# of the view's mip (rt::encode_texture_uav),
// in the layer's linear layout, so a compute program's image_load / image_store (translated as
// linear addressing of the texel memory) reaches the texels. The title copies these bytes into its
// descriptor tables itself (not through CopyDescriptors: the tables' canonical entries stay empty):
// its dispatched compute programs read their UAV from such a table (Helios, RAI-14: 311b9e5f's u6,
// a 3D R32_UINT texture; 69d96b2f / 653c7925, 1D). Encoded: Texture1D / 2D / 2DArray / 3D views of
// one mip over all the resource's slices (2D array: from slice 0; at mip 0 only, other mips of an
// array are not contiguous) or depth (3D: all W slices of the mip), plane 0, one sample. Anything
// else stays zero (a null T#), counted in the view census with a "UAV:" reason.
void encode_uav_bytes(const uint8_t* desc, uint64_t address, const ResourceDesc& rd, const HeapSlot& slot) {
    uint32_t w[8] = {};
    __builtin_memcpy(w, desc, sizeof w);
    const uint32_t format = w[0] != 0 ? w[0] : rd.format, dim = w[1], mip = w[2];
    // Union at +8: Texture1D {MipSlice}; Texture2D {MipSlice, PlaneSlice}; Texture2DArray {MipSlice,
    // FirstArraySlice, ArraySize, PlaneSlice}; Texture3D {MipSlice, FirstWSlice, WSize}.
    const uint32_t first = dim == 5 || dim == 8 ? w[3] : 0, count = dim == 5 || dim == 8 ? w[4] : 1,
                   plane = dim == 4 ? w[3] : dim == 5 ? w[5] : 0;
    const uint32_t mips = rd.mip_levels != 0 ? rd.mip_levels : 1;
    const uint32_t slices = rd.depth_or_array_size != 0 ? rd.depth_or_array_size : 1;
    const uint32_t width = static_cast<uint32_t>(rd.width >> mip) != 0 ? static_cast<uint32_t>(rd.width >> mip) : 1;
    const uint32_t height = dim == 2 ? 1 : ((rd.height >> mip) != 0 ? rd.height >> mip : 1);
    const uint32_t depth = dim == 8 ? ((slices >> mip) != 0 ? slices >> mip : 1) : dim == 5 ? count : 1;
    const uint32_t type = dim == 2 ? 8 : dim == 4 ? 9 : dim == 5 ? 13 : dim == 8 ? 10 : 0;
    const char* why = type == 0 ? "UAV: view dimension (1D / 2D / 2D array / 3D only)"
                      : rd.sample_count > 1 ? "UAV: multisampled resource"
                      : plane != 0          ? "UAV: plane slice not 0"
                      : mip >= mips         ? "UAV: mip slice"
                      : first != 0 || (dim == 5 && (count == 0 || count > slices)) ||
                              (dim == 8 && count != 0xffffffffu && count != depth)
                          ? "UAV: first slice not 0 or not every depth slice"
                      : dim == 5 && mip != 0 ? "UAV: a later mip of an array (slices not contiguous)"
                      : slot.increment < 32 ? "UAV: descriptor slot smaller than a T#"
                                            : nullptr;
    uint64_t base = address;
    if (why == nullptr && mip != 0) {
        const rt::TextureShape shape{rd.dimension, rd.width, rd.height, static_cast<uint16_t>(slices),
                                     static_cast<uint16_t>(mips), rd.format};
        rt::SubresourceLayout at{};
        if (rd.mip_levels == 0 || !rt::subresource_layout(shape, mip, &at))
            why = "UAV: no layout for the mip";
        else
            base = address + at.offset;
    }
    uint32_t t[8] = {};
    if (why == nullptr && !rt::encode_texture_uav(rt::TextureUav{base, format, type, width, height, depth}, t))
        why = "UAV: format, address or size outside the T# encoder";
    if (why != nullptr) {
        static constinit uint64_t refused = 0;
        srv_census_note(why, format, dim, rd.layout);
        if (rt::should_log(rt::bump(&refused), 16))
            Line().str("d3d12_xs.dll: CreateUnorderedAccessView: storage T# NOT encoded (null descriptor left): ")
                .str(why).kv("format", format).kv("dim", dim).kv("width", rd.width).kv("height", rd.height)
                .kv("depth", rd.depth_or_array_size).kv("mip", mip).kv("address", address).emit();
        return;
    }
    __builtin_memcpy(slot.guest, t, sizeof t);
    srv_census_note(kUavEncoded, format, dim, rd.layout);
}

// A texture SRV of a 1D or 3D resource: no encoder, the bytes stay zero (a null T#).
void note_unencoded_texture(const uint8_t* desc, const ResourceDesc& rd) {
    uint32_t w[2] = {};
    __builtin_memcpy(w, desc, sizeof w);
    stats::add(stats::kSrvNotEncoded);
    srv_census_note("resource dimension (1D / 3D: no T# encoder)", w[0], w[1], rd.layout);
}

// The guest bytes of a buffer SRV / UAV: its RDNA2 V# (structured and raw views; typed ones stay
// zero, counted and logged). The title copies these into its tables too: the composite pass's VS
// (1493f104) reads a structured float4x4 buffer through table dword 0 (metadata record 0x300).
void encode_buffer_bytes(const ViewCall& v, const uint8_t* desc, uint64_t address, const HeapSlot& slot) {
    const BufferView b = buffer_view(v, desc);
    uint32_t format = 0;
    __builtin_memcpy(&format, desc, 4);
    uint32_t d[4] = {};
    const rt::BufferSrv s{address, b.first_element, b.num_elements, b.stride, format, (b.flags & 1) != 0};
    if (slot.increment < 16 || !rt::encode_buffer_view(s, d)) {
        static constinit uint64_t refused = 0;
        stats::add(stats::kVsharpNotEncoded);
        if (rt::should_log(rt::bump(&refused), 16))
            Line().str("d3d12_xs.dll: ").str(v.name).str(": V# NOT encoded (null descriptor left)")
                .kv("format", format).kv("first", b.first_element).kv("count", b.num_elements)
                .kv("stride", b.stride).kv("flags", b.flags).emit();
        return;
    }
    __builtin_memcpy(slot.guest, d, sizeof d);
    stats::add(stats::kVsharpEncoded);
}

// A view of one of our resources. The view dimension must suit the resource dimension (a
// mismatch is logged, as the D3D12 debug layer would report it, and recorded as passed). Raw
// and structured buffer views are range-checked against the resource width (typed views would
// need the format size: not checked).
void write_resource_view(const ViewCall& v, const void* resource, const void* desc,
                         uint64_t dest, const HeapSlot& slot, void* caller) {
    uint64_t address = 0;
    ResourceDesc rd{};
    if (!resource_info(resource, &address, &rd))
        unsupported(v, "resource is not one of this layer's resources", resource, desc, dest,
                    caller);
    const uint32_t view_dim = static_cast<const uint32_t*>(desc)[1];
    const uint32_t wants = resource_dimension_for(v, view_dim);
    if (wants == 0)
        unsupported(v, "unknown view dimension", resource, desc, dest, caller);
    if (wants != rd.dimension)
        Line().str("d3d12_xs.dll: ").str(v.name)
            .str(": view dimension does not suit the resource (D3D12 would reject it)")
            .kv("view_dim", view_dim)
            .kv("resource_dim", rd.dimension)
            .emit();
    if (wants == 1 && (v.type == ViewType::srv || v.type == ViewType::uav)) {
        const BufferView b = buffer_view(v, static_cast<const uint8_t*>(desc));
        const uint32_t element = (b.flags & 1) != 0 ? 4 : b.stride;
        if (element != 0 && (b.first_element + b.num_elements) * element > rd.width)
            Line().str("d3d12_xs.dll: ").str(v.name)
                .str(": buffer view past the end of its resource (D3D12 would reject it)")
                .kv("first", b.first_element)
                .kv("count", b.num_elements)
                .kv("element", element)
                .kv("width", rd.width)
                .emit();
    }
    for (uint32_t i = 0; i < slot.increment; ++i)
        slot.guest[i] = 0;
    if (v.type == ViewType::srv && wants >= 2 && wants <= 4)
        note_texture_sample(address, rd, true);
    if (v.type == ViewType::srv && wants == 3)
        encode_srv_bytes(static_cast<const uint8_t*>(desc), address, rd, slot);
    else if (v.type == ViewType::srv && wants != 1)
        note_unencoded_texture(static_cast<const uint8_t*>(desc), rd);
    if (wants == 1 && (v.type == ViewType::srv || v.type == ViewType::uav))
        encode_buffer_bytes(v, static_cast<const uint8_t*>(desc), address, slot);
    if (v.type == ViewType::uav && wants >= 2 && wants <= 4)
        encode_uav_bytes(static_cast<const uint8_t*>(desc), address, rd, slot);
    CanonicalDescriptor* c = slot.canonical;
    *c = CanonicalDescriptor{};
    c->kind = wants == 1 ? v.buffer_kind : v.texture_kind;
    c->resource = resource;
    c->address = address;
    __builtin_memcpy(c->view_desc, desc, v.desc_bytes);
    __builtin_memcpy(c->resource_desc, &rd, sizeof rd);
    stats::add(wants == 1 ? stats::kViewsBuffer : stats::kViewsTexture);
}

// Shared path of slots 18 and 19.
void create_view(const ViewCall& v, uint64_t* calls, const void* resource, const void* counter,
                 const void* desc, uint64_t dest, void* caller) {
    HeapSlot slot{};
    if (!heap_locate(dest, &slot)) {
        Line().str("d3d12_xs.dll: ").str(v.name).str(" destination is in no descriptor heap")
            .kv("dest", dest)
            .emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::Create*View(dest outside heaps)", caller,
                 reinterpret_cast<uint64_t>(resource), reinterpret_cast<uint64_t>(desc), dest, 0);
    }
    const uint64_t n = rt::bump(calls);
    if (rt::should_log(n, 16))
        log_view(v, n, resource, desc, dest, slot, caller);
    if (counter != nullptr)
        unsupported(v, "UAV counter resource", resource, desc, dest, caller);
    if (resource == nullptr) {
        if (desc == nullptr) {
            // D3D12 requires a desc for a null view (it names the view dimension).
            Line().str("d3d12_xs.dll: ").str(v.name).str("(null, null desc) is invalid, ignored")
                .kv("dest", dest)
                .emit();
            return;
        }
        write_null_view(v, desc, slot);
        return;
    }
    if (desc == nullptr)
        unsupported(v, "default view (null desc)", resource, desc, dest, caller);
    write_resource_view(v, resource, desc, dest, slot, caller);
}

void hex_bytes(Line& l, const char* key, const void* p, uint32_t n) {
    l.str(" ").str(key).str("=");
    const auto* b = static_cast<const uint8_t*>(p);
    for (uint32_t i = 0; i < n; ++i)
        l.hex_digits(b[i], 2);
}

} // namespace

// Console slot 61: (sampler desc, dest), then the title copies the sampler to its shader-visible
// sampler heap with CopyDescriptorsSimple (exe+0x1412b9800, exe+0x144ecc830 with edx = 1). The
// desc is built at exe+0x1412b9716 in a 0x70-byte frame area with fields up to +0x54 (a float4
// at +0x44, presumably the border colour): not the public 52-byte D3D12_SAMPLER_DESC. Its fields
// are not decoded yet: the first 96 bytes are kept raw in the canonical entry (view_desc and the
// following resource_desc bytes) and logged, and the 16 guest bytes are zeroed.
constexpr uint32_t kSamplerDescBytes = 96;

void create_sampler_x(const void* desc, uint64_t dest, void* caller) {
    HeapSlot slot{};
    if (desc == nullptr || !heap_locate(dest, &slot)) {
        Line().str("d3d12_xs.dll: slot 61 (sampler): no desc or destination outside heaps")
            .kv("dest", dest)
            .emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device(x)::slot 61 (sampler)", caller,
                 reinterpret_cast<uint64_t>(desc), dest, 0, 0);
    }
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 16)) {
        Line l;
        l.str("d3d12_xs.dll: sampler (slot 61) #")
            .dec(n)
            .kv("dest", dest)
            .kv("heap_type", slot.heap_type)
            .kv("index", slot.index)
            .kv("caller", reinterpret_cast<uint64_t>(caller));
        hex_bytes(l, "desc", desc, kSamplerDescBytes);
        l.emit();
    }
    for (uint32_t i = 0; i < slot.increment; ++i)
        slot.guest[i] = 0;
    CanonicalDescriptor* c = slot.canonical;
    *c = CanonicalDescriptor{};
    c->kind = DescriptorKind::sampler_x;
    static_assert(sizeof c->view_desc + sizeof c->resource_desc >= kSamplerDescBytes);
    __builtin_memcpy(c->view_desc, desc, sizeof c->view_desc);
    __builtin_memcpy(c->resource_desc, static_cast<const uint8_t*>(desc) + sizeof c->view_desc,
                     kSamplerDescBytes - sizeof c->view_desc);
    stats::add(stats::kSamplers);
}

// Copies guest bytes and canonical entries slot by slot (source and destination may be in
// different heaps; both must be heaps of `heap_type`). Overlapping ranges are not expected.
void copy_descriptors_simple(uint32_t count, uint64_t dest, uint64_t src, uint32_t heap_type,
                             void* caller) {
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    for (uint32_t i = 0; i < count; ++i) {
        HeapSlot d{}, s{};
        const bool found = heap_locate(dest, &d) && heap_locate(src, &s);
        if (!found || d.heap_type != heap_type || s.heap_type != heap_type ||
            d.increment != s.increment) {
            Line().str("d3d12_xs.dll: CopyDescriptorsSimple: bad range")
                .kv("dest", dest)
                .kv("src", src)
                .kv("type", heap_type)
                .kv("i", i)
                .emit();
            rt::stub("d3d12_xs.dll", "ID3D12Device::CopyDescriptorsSimple(bad range)", caller,
                     count, dest, src, heap_type);
        }
        __builtin_memmove(d.guest, s.guest, d.increment);
        *d.canonical = *s.canonical;
        dest += d.increment;
        src += s.increment;
    }
    stats::add(stats::kDescriptorCopies, count);
    if (rt::should_log(n, 16))
        Line().str("d3d12_xs.dll: CopyDescriptorsSimple #").dec(n)
            .kv("count", count)
            .kv("dest", dest)
            .kv("src", src)
            .kv("type", heap_type)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
}

// Console slots 70 (SRV) and 71 (UAV): a view of memory described by a resource desc, the view
// struct = the public view desc (0x28 bytes) followed by the GPU address at +0x28. Slot 71 (boot
// m1i, 376 s, 74 s after the legal terms; two threads at once): exe+0x14511f261 builds a BUFFER
// resource desc (width, 1, 1, 1) and a buffer UAV desc (NumElements +0x10, StructureByteStride
// +0x14, CounterOffsetInBytes 0, Flags +0x20) with the address at +0x28 and zeros at +0x30/+0x38.
void create_view_at_address(const ViewCall& call, uint32_t console_slot, const ResourceDesc* rd,
                            const void* view, uint64_t dest, void* caller) {
    HeapSlot slot{};
    if (!heap_locate(dest, &slot) || rd == nullptr || view == nullptr) {
        Line()
            .str("d3d12_xs.dll: slot ")
            .dec(console_slot)
            .str(" (view at address): bad destination or null struct")
            .kv("dest", dest)
            .kv("resource_desc", reinterpret_cast<uint64_t>(rd))
            .kv("view", reinterpret_cast<uint64_t>(view))
            .emit();
        rt::stub("d3d12_xs.dll", console_slot == 70 ? "ID3D12Device(x)::slot 70 (SRV at address)"
                                                   : "ID3D12Device(x)::slot 71 (UAV at address)",
                 caller, reinterpret_cast<uint64_t>(rd), reinterpret_cast<uint64_t>(view), dest, 0);
    }
    const auto* v = static_cast<const uint8_t*>(view);
    uint64_t address = 0;
    uint32_t extra = 0;
    __builtin_memcpy(&address, v + 0x28, 8);
    __builtin_memcpy(&extra, v + 0x3c, 4);
    static constinit uint64_t calls[2] = {};
    const bool uav = call.type == ViewType::uav;
    const uint64_t n = rt::bump(&calls[uav ? 1 : 0]);
    if (rt::should_log(n, 16)) {
        const auto* w = static_cast<const uint32_t*>(view);
        Line l;
        l.str(uav ? "d3d12_xs.dll: UAV at address (slot 71) #" : "d3d12_xs.dll: SRV at address (slot 70) #")
            .dec(n)
            .kv("dest", dest)
            .kv("index", slot.index)
            .kv("address", address)
            .kv("extra", extra)
            .kv("dim", rd->dimension)
            .kv("width", rd->width)
            .kv("height", rd->height)
            .kv("depth_or_array", rd->depth_or_array_size)
            .kv("mips", rd->mip_levels)
            .kv("format", rd->format)
            .kv("samples", rd->sample_count)
            .kv("flags", rd->flags)
            .kv("view_format", w[0])
            .kv("view_dim", w[1])
            .kv("mapping", w[2])
            .kv("caller", reinterpret_cast<uint64_t>(caller));
        hex_bytes(l, "view", view, 64);
        hex_bytes(l, "rdesc", rd, sizeof(ResourceDesc));
        l.emit();
    }
    for (uint32_t i = 0; i < slot.increment; ++i)
        slot.guest[i] = 0;
    // The view struct starts with the public view desc: the same encoders as the public view
    // calls, at the address the builder passes (buffers through slot 70 too, boot s15). Texture
    // UAVs at an address are not encoded yet (null descriptor, noted).
    if (rd->dimension == 1)
        encode_buffer_bytes(call, v, address, slot);
    else if (rd->dimension == 3 && !uav)
        encode_srv_bytes(v, address, *rd, slot);
    else
        note_unencoded_texture(v, *rd);
    CanonicalDescriptor* c = slot.canonical;
    *c = CanonicalDescriptor{};
    if (rd->dimension >= 2 && rd->dimension <= 4)
        note_texture_sample(address, *rd, false);
    c->kind = uav ? DescriptorKind::uav_at_address : DescriptorKind::srv_at_address;
    c->extra = extra;
    c->address = address;
    __builtin_memcpy(c->view_desc, view, kViewDescBytes);
    __builtin_memcpy(c->resource_desc, rd, sizeof(ResourceDesc));
    stats::add(stats::kViewsAtAddress);
}

void create_srv_at_address(const ResourceDesc* rd, const void* view, uint64_t dest, void* caller) {
    create_view_at_address(kSrv, 70, rd, view, dest, caller);
}

void create_uav_at_address(const ResourceDesc* rd, const void* view, uint64_t dest, void* caller) {
    create_view_at_address(kUav, 71, rd, view, dest, caller);
}

void create_shader_resource_view(const void* resource, const void* desc, uint64_t dest,
                                 void* caller) {
    static constinit uint64_t calls = 0;
    create_view(kSrv, &calls, resource, nullptr, desc, dest, caller);
}

void create_unordered_access_view(const void* resource, const void* counter, const void* desc,
                                  uint64_t dest, void* caller) {
    static constinit uint64_t calls = 0;
    create_view(kUav, &calls, resource, counter, desc, dest, caller);
}

void create_render_target_view(const void* resource, const void* desc, uint64_t dest,
                               void* caller) {
    static constinit uint64_t calls = 0;
    create_view(kRtv, &calls, resource, nullptr, desc, dest, caller);
}

void create_depth_stencil_view(const void* resource, const void* desc, uint64_t dest,
                               void* caller) {
    static constinit uint64_t calls = 0;
    create_view(kDsv, &calls, resource, nullptr, desc, dest, caller);
}

// D3D12_DEPTH_STENCIL_VIEW_DESC {Format, ViewDimension, Flags, union @12}: TEXTURE2D {MipSlice},
// TEXTURE2DARRAY {MipSlice, FirstArraySlice, ArraySize}, TEXTURE2DMS {unused},
// TEXTURE2DMSARRAY {FirstArraySlice, ArraySize}. The title's first DSV (#1, boot t15) is a
// TEXTURE2DMS view of a one-sample R32G8X24 resource; resource images are single-sampled (a
// multisampled resource has no image), so the MS dimensions select slices like the others.
// ArraySize UINT_MAX: every slice from the first.
const char* dsv_target(const CanonicalDescriptor& dsv, const ImageRef& image, DsvTarget* out) {
    uint32_t w[6];
    __builtin_memcpy(w, dsv.view_desc, sizeof w);
    const VkImageAspectFlags aspects = depth_stencil_aspects(image.format);
    if (aspects == 0)
        return "the view's resource image is not a depth-stencil format";
    const VkFormat view = w[0] == 20 ? VK_FORMAT_D32_SFLOAT_S8_UINT
                          : w[0] == 40 ? VK_FORMAT_D32_SFLOAT
                          : w[0] == 55 ? VK_FORMAT_D16_UNORM
                          : w[0] == 0  ? image.format
                                       : VK_FORMAT_UNDEFINED;
    if (view != image.format)
        return "DSV format is not the resource's depth format";
    uint32_t mip = 0, first = 0, count = 1;
    switch (w[1]) {
    case 3: mip = w[3]; break;
    case 4: mip = w[3]; first = w[4]; count = w[5]; break;
    case 5: break;
    case 6: first = w[3]; count = w[4]; break;
    default: return "DSV dimension not supported (1D or unknown)";
    }
    if (count == 0xffffffffu && first < image.layers)
        count = image.layers - first;
    if (mip >= image.mips || first >= image.layers || count == 0 || count > image.layers - first)
        return "DSV mip or slice range outside the resource";
    *out = DsvTarget{mip, first, count, aspects, w[2]};
    return nullptr;
}

} // namespace d3d
