// Root signatures: D3D12SerializeVersionedRootSignature (export), ID3DBlob, and
// ID3D12Device::CreateRootSignature (device slot 16) with ID3D12RootSignature.
//
// Serialized form: the public one, a DXBC container with one RTS0 part, so that blobs this
// layer writes and blobs a title or library ships precompiled are read by the same code. The
// RTS0 layout (all little-endian uint32, offsets from the start of the part):
//   header      Version (1 = 1.0, 2 = 1.1, 3 = 1.2), NumParameters, ParametersOffset,
//               NumStaticSamplers, StaticSamplersOffset, Flags
//   parameter   ParameterType, ShaderVisibility, PayloadOffset (12 bytes each)
//   payloads    table: NumRanges, RangesOffset; then ranges (1.0: Type, Count, BaseRegister,
//               Space, OffsetInTable = 20 bytes; 1.1+: Type, Count, BaseRegister, Space, Flags,
//               OffsetInTable = 24 bytes);
//               constants: Register, Space, Num32BitValues;
//               descriptor: Register, Space (+ Flags from 1.1)
//   samplers    D3D12_STATIC_SAMPLER_DESC verbatim (52 bytes; 1.2: + Flags = 56)
// The container digest (the DXBC checksum) is left zero: nothing in this layer checks it, and
// the real runtime's validation of blobs it did not write is not emulated.
//
// The input desc is the public D3D12_VERSIONED_ROOT_SIGNATURE_DESC (ASSUMED for the console:
// the first caller is Microsoft's XboxBvhBuilder.dll from the package; the fields are logged).
// CreateRootSignature validates the blob, keeps a copy of the RTS0 part and logs a summary;
// translating it to a VkPipelineLayout is left to pipeline creation.
#include <rt/com.hpp>
#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "objects.hpp"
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

constexpr rt::Guid kBlobIid = rt::guid("8ba5fb08-5195-40e2-ac58-0d989c3a0102");
constexpr rt::Guid kRootSignatureIid = rt::guid("c54a6b66-72df-4ee8-8be5-a946a1429214");

// Public input structs (d3d12.h), x64 layout.
struct RootSignatureDescIn { // D3D12_ROOT_SIGNATURE_DESC / DESC1 / DESC2
    uint32_t num_parameters;
    const void* parameters;
    uint32_t num_static_samplers;
    const void* static_samplers;
    uint32_t flags;
};
static_assert(sizeof(RootSignatureDescIn) == 40);
struct VersionedDescIn {
    uint32_t version;
    RootSignatureDescIn desc;
};
static_assert(sizeof(VersionedDescIn) == 48);
struct RootParameterIn { // D3D12_ROOT_PARAMETER / PARAMETER1
    uint32_t type;
    struct Table {
        uint32_t num_ranges;
        const uint32_t* ranges;
    };
    union {
        Table table;
        uint32_t words[4]; // constants: register, space, count; descriptor: register, space(, flags)
    };
    uint32_t visibility;
};
static_assert(sizeof(RootParameterIn) == 32);

constexpr uint32_t kTable = 0, kConstants = 1; // 2-4: CBV, SRV, UAV root descriptors

uint32_t range_bytes(uint32_t version) {
    return version == 1 ? 20 : 24;
}
uint32_t sampler_bytes(uint32_t version) {
    return version >= 3 ? 56 : 52;
}
uint32_t payload_bytes(uint32_t version, const RootParameterIn& p) {
    if (p.type == kTable)
        return 8 + p.table.num_ranges * range_bytes(version);
    if (p.type == kConstants)
        return 12;
    return version == 1 ? 8 : 12;
}

void put32(uint8_t* at, uint32_t v) {
    __builtin_memcpy(at, &v, 4);
}
bool fourcc(const uint8_t* at, const char* tag) { // no memcmp without a CRT
    return at[0] == tag[0] && at[1] == tag[1] && at[2] == tag[2] && at[3] == tag[3];
}
uint32_t get32(const uint8_t* at) {
    uint32_t v;
    __builtin_memcpy(&v, at, 4);
    return v;
}

// ---- ID3DBlob

constinit void* g_vt_blob[kSlots] = {};

struct Blob {
    Object header;
    uint32_t refs;
    uint64_t size;
    uint8_t* data; // follows the struct in the same allocation
};

HRESULT blob_query(Blob* b, const void* riid, void** out) {
    if (out == nullptr)
        return kPointer;
    if (riid != nullptr && (rt::same(riid, kBlobIid) || rt::same(riid, rt::kIUnknown))) {
        __atomic_add_fetch(&b->refs, 1, __ATOMIC_RELAXED);
        *out = b;
        return kOk;
    }
    *out = nullptr;
    return kNoInterface;
}
uint32_t blob_add_ref(Blob* b) {
    return __atomic_add_fetch(&b->refs, 1, __ATOMIC_RELAXED);
}
uint32_t blob_release(Blob* b) {
    const uint32_t left = __atomic_sub_fetch(&b->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0)
        HeapFree(GetProcessHeap(), 0, b);
    return left;
}
void* blob_pointer(Blob* b) {
    return b->data;
}
uint64_t blob_size(Blob* b) {
    return b->size;
}

Blob* make_blob(uint64_t size) {
    auto* b = static_cast<Blob*>(HeapAlloc(GetProcessHeap(), 0x8 /* zero */, sizeof(Blob) + size));
    if (b == nullptr)
        return nullptr;
    static constinit uint32_t once = 0;
    init_vtable_once(g_vt_blob, &once, [](void**) {
        g_vt_blob[0] = reinterpret_cast<void*>(&blob_query);
        g_vt_blob[1] = reinterpret_cast<void*>(&blob_add_ref);
        g_vt_blob[2] = reinterpret_cast<void*>(&blob_release);
        g_vt_blob[3] = reinterpret_cast<void*>(&blob_pointer);
        g_vt_blob[4] = reinterpret_cast<void*>(&blob_size);
    });
    b->header = Object{g_vt_blob, "d3d12_xs.dll", "ID3DBlob", &kBlobIid};
    b->refs = 1;
    b->size = size;
    b->data = reinterpret_cast<uint8_t*>(b + 1);
    return b;
}

// ---- serialization

// Checks the desc and returns the RTS0 size, or 0 when the desc is invalid.
uint32_t rts0_size(uint32_t version, const RootSignatureDescIn& d) {
    if (version < 1 || version > 3)
        return 0;
    if ((d.num_parameters != 0 && d.parameters == nullptr) ||
        (d.num_static_samplers != 0 && d.static_samplers == nullptr) || d.num_parameters > 64 ||
        d.num_static_samplers > 2032)
        return 0;
    const auto* params = static_cast<const RootParameterIn*>(d.parameters);
    uint64_t size = 24 + 12ull * d.num_parameters;
    for (uint32_t i = 0; i < d.num_parameters; ++i) {
        const RootParameterIn& p = params[i];
        if (p.type > 4)
            return 0;
        if (p.type == kTable && p.table.num_ranges != 0 && p.table.ranges == nullptr)
            return 0;
        size += payload_bytes(version, p);
    }
    size += static_cast<uint64_t>(sampler_bytes(version)) * d.num_static_samplers;
    return size > 0x10000000 ? 0 : static_cast<uint32_t>(size);
}

void write_rts0(uint8_t* out, uint32_t version, const RootSignatureDescIn& d) {
    const auto* params = static_cast<const RootParameterIn*>(d.parameters);
    const uint32_t params_at = 24;
    uint32_t at = params_at + 12 * d.num_parameters; // payloads follow the parameter headers
    for (uint32_t i = 0; i < d.num_parameters; ++i) {
        const RootParameterIn& p = params[i];
        uint8_t* h = out + params_at + 12 * i;
        put32(h, p.type);
        put32(h + 4, p.visibility);
        put32(h + 8, at);
        if (p.type == kTable) {
            const uint32_t rb = range_bytes(version);
            put32(out + at, p.table.num_ranges);
            put32(out + at + 4, at + 8);
            __builtin_memcpy(out + at + 8, p.table.ranges, static_cast<size_t>(rb) * p.table.num_ranges);
        } else {
            __builtin_memcpy(out + at, p.words, payload_bytes(version, p));
        }
        at += payload_bytes(version, p);
    }
    put32(out, version);
    put32(out + 4, d.num_parameters);
    put32(out + 8, params_at);
    put32(out + 12, d.num_static_samplers);
    put32(out + 16, d.num_static_samplers != 0 ? at : 0);
    put32(out + 20, d.flags);
    if (d.num_static_samplers != 0)
        __builtin_memcpy(out + at, d.static_samplers,
                         static_cast<size_t>(sampler_bytes(version)) * d.num_static_samplers);
}

constexpr uint32_t kDxbcHeader = 32, kPartHeader = 8;

// ---- parsing

// The RTS0 part of a DXBC container, bounds-checked; null when there is none.
const uint8_t* find_rts0(const uint8_t* blob, uint64_t size, uint32_t* part_size) {
    if (blob == nullptr || size < kDxbcHeader || !fourcc(blob, "DXBC"))
        return nullptr;
    const uint32_t total = get32(blob + 24), parts = get32(blob + 28);
    if (total > size || parts > 64 || kDxbcHeader + 4ull * parts > total)
        return nullptr;
    for (uint32_t i = 0; i < parts; ++i) {
        const uint32_t at = get32(blob + kDxbcHeader + 4 * i);
        if (at + 8ull > total)
            return nullptr;
        const uint32_t len = get32(blob + at + 4);
        if (at + 8ull + len > total)
            return nullptr;
        if (fourcc(blob + at, "RTS0")) {
            *part_size = len;
            return blob + at + 8;
        }
    }
    return nullptr;
}

struct Summary {
    uint32_t version, params, samplers, flags;
    uint32_t tables, ranges, constants, root_descriptors;
};

// Checks every offset and count of an RTS0 part.
bool check_rts0(const uint8_t* p, uint32_t size, Summary* s) {
    if (size < 24)
        return false;
    *s = Summary{get32(p), get32(p + 4), get32(p + 12), get32(p + 20), 0, 0, 0, 0};
    if (s->version < 1 || s->version > 3)
        return false;
    const uint32_t params_at = get32(p + 8), samplers_at = get32(p + 16);
    if (params_at + 12ull * s->params > size ||
        (s->samplers != 0 && samplers_at + uint64_t{sampler_bytes(s->version)} * s->samplers > size))
        return false;
    for (uint32_t i = 0; i < s->params; ++i) {
        const uint8_t* h = p + params_at + 12 * i;
        const uint32_t type = get32(h), at = get32(h + 8);
        if (type > 4)
            return false;
        if (type == kTable) {
            if (at + 8ull > size)
                return false;
            const uint32_t n = get32(p + at), ranges_at = get32(p + at + 4);
            if (ranges_at + uint64_t{range_bytes(s->version)} * n > size)
                return false;
            ++s->tables;
            s->ranges += n;
        } else {
            if (at + (type == kConstants || s->version > 1 ? 12ull : 8ull) > size)
                return false;
            ++(type == kConstants ? s->constants : s->root_descriptors);
        }
    }
    return true;
}

// Fills `out` from a checked RTS0 part (check_rts0) and creates the VkPipelineLayout.
void build_layout(const uint8_t* p, const Summary& s, RootLayout* out) {
    *out = RootLayout{};
    out->supported = true;
    out->why = "";
    const uint32_t params_at = get32(p + 8);
    if (s.params > kMaxRootParams) {
        out->supported = false;
        out->why = "more than 64 root parameters";
        return;
    }
    uint32_t descriptors = 0, words = 0, tables = 0;
    for (uint32_t i = 0; i < s.params; ++i) {
        const uint8_t* h = p + params_at + 12 * i;
        const uint32_t type = get32(h), at = get32(h + 8);
        RootParam& rp = out->params[i];
        rp.type = type;
        if (type == kTable) {
            const uint32_t count = get32(p + at), ranges_at = get32(p + at + 4);
            const uint8_t* range = p + ranges_at;
            if (count != 1 || get32(range + 4) != 1 || get32(range) > 1) {
                out->supported = false;
                out->why = "only one SRV/UAV buffer descriptor per table is supported";
                continue;
            }
            if (s.version == 1 || (get32(range + 16) & 1)) {
                out->supported = false;
                out->why = "volatile descriptor tables need execution-time updates";
                continue;
            }
            rp.table_kind = get32(range) == 0 ? 5 : 6;
            rp.reg = get32(range + 8);
            rp.space = get32(range + 12);
            rp.table_offset = get32(range + (s.version == 1 ? 16 : 20));
            if (rp.table_offset == 0xffffffff)
                rp.table_offset = 0;
            rp.index = tables++;
            continue;
        }
        rp.reg = get32(p + at);
        rp.space = get32(p + at + 4);
        if (type == kConstants) {
            rp.words = get32(p + at + 8);
            rp.index = words;
            words += rp.words;
        } else {
            rp.index = descriptors++;
        }
    }
    out->param_count = s.params;
    out->descriptors = descriptors;
    out->table_count = tables;
    out->constant_words = words;
    out->push_bytes = descriptors * 8 + words * 4;
    for (uint32_t i = 0; i < s.params; ++i) {
        RootParam& rp = out->params[i];
        rp.push_offset = rp.type == kConstants ? descriptors * 8 + rp.index * 4 : rp.index * 8;
    }
    const auto& b = vkb::get();
    if (out->push_bytes > b.max_push_constants) {
        out->supported = false;
        out->why = "root parameters exceed maxPushConstantsSize";
    }
    if (!out->supported || b.device == VK_NULL_HANDLE)
        return;
    if (tables) {
        if (!b.robust_buffers || !b.storage_buffer_bounds_alignment) {
            out->supported = false;
            out->why = "bounded descriptor access requires robustBufferAccess2";
            return;
        }
        VkDescriptorSetLayoutBinding bindings[kMaxRootParams]{};
        for (uint32_t i = 0; i < tables; ++i)
            bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr};
        VkDescriptorSetLayoutCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ci.bindingCount = tables;
        ci.pBindings = bindings;
        if (b.create_descriptor_set_layout(b.device, &ci, nullptr, &out->table_layout) != VK_SUCCESS) {
            out->supported = false;
            out->why = "vkCreateDescriptorSetLayout failed";
            return;
        }
    }
    VkPushConstantRange range{VK_SHADER_STAGE_ALL, 0, out->push_bytes};
    VkPipelineLayoutCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    ci.setLayoutCount = tables ? 1 : 0;
    ci.pSetLayouts = tables ? &out->table_layout : nullptr;
    ci.pushConstantRangeCount = out->push_bytes != 0 ? 1 : 0;
    ci.pPushConstantRanges = &range;
    if (b.create_pipeline_layout(b.device, &ci, nullptr, &out->layout) != VK_SUCCESS) {
        out->supported = false;
        out->why = "vkCreatePipelineLayout failed";
    }
}

// ---- ID3D12RootSignature

constinit void* g_vt_rootsig[kSlots] = {};

struct RootSignature {
    Object header;
    uint32_t refs;
    Summary summary;
    RootLayout vk;
    uint32_t size;
    uint8_t* rts0; // copy of the RTS0 part, after the struct
};

uint32_t rootsig_add_ref(RootSignature* r) {
    return __atomic_add_fetch(&r->refs, 1, __ATOMIC_RELAXED);
}
uint32_t rootsig_release(RootSignature* r) {
    const uint32_t left = __atomic_sub_fetch(&r->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        if (r->vk.layout != VK_NULL_HANDLE) {
            const auto& b = vkb::get();
            b.destroy_pipeline_layout(b.device, r->vk.layout, nullptr);
        }
        if (r->vk.table_layout)
            vkb::get().destroy_descriptor_set_layout(vkb::get().device, r->vk.table_layout, nullptr);
        HeapFree(GetProcessHeap(), 0, r);
    }
    return left;
}
HRESULT rootsig_get_device(RootSignature*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

void log_blob_head(const char* what, const void* blob, uint64_t size) {
    Line l;
    l.str("d3d12_xs.dll: ").str(what).kv("size", size).str(" head=");
    const auto* b = static_cast<const uint8_t*>(blob);
    for (uint64_t i = 0; b != nullptr && i < size && i < 64; ++i)
        l.hex_digits(b[i], 2);
    l.emit();
}

} // namespace

bool graphics_root_contract(const void* ptr) {
    const auto* r=static_cast<const RootSignature*>(ptr);
    if(!r || r->header.vtable!=g_vt_rootsig || r->summary.version!=2) return false;
    const auto* p=r->rts0;
    if(get32(p+4)!=3 || get32(p+12)!=0 || (get32(p+20)&~1u)) return false;
    const uint32_t at=get32(p+8); uint32_t kinds=0;
    for(uint32_t i=0;i<3;++i) {
        const uint8_t* h=p+at+12*i; const uint32_t type=get32(h),visibility=get32(h+4),data=get32(h+8);
        if(type==1) {
            if(visibility || get32(p+data) || get32(p+data+4) || get32(p+data+8)!=5 || (kinds&1)) return false;
            kinds|=1;
        } else if(type==0) {
            if(visibility!=0 && visibility!=5) return false;
            if(get32(p+data)!=1) return false;
            const auto* range=p+get32(p+data+4); const uint32_t kind=get32(range);
            if((kind!=0 && kind!=3) || get32(range+4)!=1 || get32(range+8) || get32(range+12) ||
               (get32(range+16)&1) || (get32(range+20)!=0 && get32(range+20)!=0xffffffff)) return false;
            const uint32_t bit=kind==0?2:4; if(kinds&bit) return false; kinds|=bit;
        } else return false;
    }
    return kinds==7;
}

const RootLayout* root_signature_layout(const void* root_signature) {
    const auto* r = static_cast<const RootSignature*>(root_signature);
    if (r == nullptr || r->header.magic != rt::com::kObjectMagic ||
        r->header.vtable != g_vt_rootsig)
        return nullptr;
    return &r->vk;
}

HRESULT serialize_versioned_root_signature(const void* desc_in, void** blob_out, void** error_out,
                                           void* caller) {
    if (error_out != nullptr)
        *error_out = nullptr;
    if (blob_out == nullptr || desc_in == nullptr)
        return kPointer;
    *blob_out = nullptr;
    const auto* v = static_cast<const VersionedDescIn*>(desc_in);
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    const uint32_t rts0 = rts0_size(v->version, v->desc);
    if (rt::should_log(n, 32) || rts0 == 0)
        Line()
            .str("d3d12_xs.dll: D3D12SerializeVersionedRootSignature #")
            .dec(n)
            .kv("version", v->version)
            .kv("params", v->desc.num_parameters)
            .kv("samplers", v->desc.num_static_samplers)
            .kv("flags", v->desc.flags)
            .kv("rts0_bytes", rts0)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
    if (rts0 == 0)
        return kInvalidArg;
    const uint32_t total = kDxbcHeader + 4 + kPartHeader + rts0;
    Blob* b = make_blob(total);
    if (b == nullptr)
        return kOutOfMemory;
    uint8_t* o = b->data;
    __builtin_memcpy(o, "DXBC", 4); // digest at 4..19 stays zero (see the file comment)
    o[20] = 1;                      // version 1.0 (uint16 major, minor)
    put32(o + 24, total);
    put32(o + 28, 1);
    put32(o + 32, kDxbcHeader + 4);
    __builtin_memcpy(o + 36, "RTS0", 4);
    put32(o + 40, rts0);
    write_rts0(o + 44, v->version, v->desc);
    *blob_out = b;
    return kOk;
}

HRESULT create_root_signature(uint32_t node_mask, const void* blob, uint64_t size,
                              const void* riid, void** out, void* caller) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kRootSignatureIid)) {
        Line().str("d3d12_xs.dll: CreateRootSignature riid=").guid(riid).str(" unknown").emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateRootSignature(unknown riid)", caller,
                 node_mask, reinterpret_cast<uint64_t>(blob), size, 0);
    }
    uint32_t part = 0;
    const uint8_t* rts0 = find_rts0(static_cast<const uint8_t*>(blob), size, &part);
    Summary s{};
    if (rts0 == nullptr || !check_rts0(rts0, part, &s)) {
        // Not a public root-signature blob (or a damaged one): a console-specific format would
        // show up here, so stop with its first bytes rather than guess.
        log_blob_head("CreateRootSignature: blob is not a valid DXBC/RTS0 root signature", blob,
                      size);
        rt::stub("d3d12_xs.dll", "ID3D12Device::CreateRootSignature(unknown blob)", caller,
                 node_mask, reinterpret_cast<uint64_t>(blob), size, 0);
    }
    auto* r = static_cast<RootSignature*>(
        HeapAlloc(GetProcessHeap(), 0, sizeof(RootSignature) + part));
    if (r == nullptr)
        return kOutOfMemory;
    static constinit uint32_t once = 0;
    init_vtable_once(g_vt_rootsig, &once, [](void**) {
        g_vt_rootsig[1] = reinterpret_cast<void*>(&rootsig_add_ref);
        g_vt_rootsig[2] = reinterpret_cast<void*>(&rootsig_release);
        g_vt_rootsig[6] = reinterpret_cast<void*>(&object_set_name);
        g_vt_rootsig[7] = reinterpret_cast<void*>(&rootsig_get_device);
    });
    *r = RootSignature{{g_vt_rootsig, "d3d12_xs.dll", "ID3D12RootSignature", &kRootSignatureIid},
                       1,
                       s,
                       RootLayout{},
                       part,
                       reinterpret_cast<uint8_t*>(r + 1)};
    __builtin_memcpy(r->rts0, rts0, part);
    build_layout(r->rts0, s, &r->vk);
    static constinit uint64_t calls = 0;
    if (rt::should_log(rt::bump(&calls), 32))
        Line()
            .str("d3d12_xs.dll: root signature")
            .kv("at", reinterpret_cast<uint64_t>(r))
            .kv("version", s.version)
            .kv("params", s.params)
            .kv("tables", s.tables)
            .kv("ranges", s.ranges)
            .kv("constants", s.constants)
            .kv("root_descriptors", s.root_descriptors)
            .kv("samplers", s.samplers)
            .kv("flags", s.flags)
            .kv("push_bytes", r->vk.push_bytes)
            .str(r->vk.supported ? " (Vulkan layout)" : " NO Vulkan layout: ")
            .str(r->vk.why)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
    *out = r;
    return kOk;
}

} // namespace d3d
