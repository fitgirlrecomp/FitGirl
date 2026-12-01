// Pipeline state objects: console device slot 62, a compute pipeline creation.
//
// Evidence (XboxBvhBuilder.dll from the package, call at rva 0xc4e1): the caller builds a
// D3D12_COMPUTE_PIPELINE_STATE_DESC in exactly 56 zeroed stack bytes (root signature,
// CS {bytecode, length}, NodeMask, CachedPSO {blob, size}, Flags) and calls
// slot 62(this, &desc, 0, 0, IID_ID3D12PipelineState, out) -> HRESULT. The two zero arguments
// have no known meaning yet (logged when not zero).
//
// Status: the pipeline object records the desc and keeps a copy of the shader bytecode. When
// xshader.dll (libs/shader built with MinGW-w64, ADR-0004) is beside this DLL, the bytecode is
// translated to SPIR-V at creation and the result kept; the translation uses the evaluation
// binding model, not yet a mapping of the root signature, so no VkPipeline is built and the
// pipeline still cannot run: whatever tries to execute it must stop with a diagnostic (no
// dispatch path uses it yet). Without xshader.dll, nothing is translated (logged once).
// Deferring the work to first use is what drivers do with pipeline compilation; it lets the
// boot continue and shows every shader the title creates.
//
// Shader dump (for the format study, G4): when D3D12XS_SHADER_DUMP names a directory, every
// distinct bytecode is written there once as cs-<fnv1a64>.bin. Those files are derived from the
// title and belong outside version control.
#include <rt/com.hpp>
#include <rt/diag.hpp>
#include <rt/guid.hpp>
#include <shader/rdna_compute_regs.hpp>

#include "objects.hpp"
#include "stats.hpp"
#include "vk_backend.hpp"

extern "C" {
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
__declspec(dllimport) rt::HANDLE CreateFileW(const wchar_t*, rt::DWORD, rt::DWORD, void*,
                                             rt::DWORD, rt::DWORD, rt::HANDLE);
__declspec(dllimport) rt::BOOL WriteFile(rt::HANDLE, const void*, rt::DWORD, rt::DWORD*, void*);
__declspec(dllimport) rt::BOOL CloseHandle(rt::HANDLE);
__declspec(dllimport) void* LoadLibraryA(const char*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) rt::BOOL QueryPerformanceCounter(int64_t*);
__declspec(dllimport) rt::BOOL QueryPerformanceFrequency(int64_t*);
}

namespace d3d {
namespace {

using namespace rt::com;
using rt::Line;

constexpr rt::Guid kPipelineIid = rt::guid("765a30f3-f624-4c6f-a828-ace948622445");

struct ComputeDesc { // D3D12_COMPUTE_PIPELINE_STATE_DESC
    void* root_signature;
    const void* cs;
    uint64_t cs_bytes;
    uint32_t node_mask;
    const void* cached;
    uint64_t cached_bytes;
    uint32_t flags;
};
static_assert(sizeof(ComputeDesc) == 56);

constinit void* g_vt_pipeline[kSlots] = {};

// C ABI of xshader.dll (libs/shader/include/shader/shader_c.h, ABI version 1).
struct XshResult {
    uint32_t status, format;
    const uint32_t* words;
    uint64_t word_count;
    const char* entry_point;
    const char* message;
};
// xsh_options / xsh_root_binding (ABI 2).
struct XshRootBinding {
    uint32_t kind, space, reg, index, words;
};
struct XshOptions {
    uint32_t size, va_table_spec_id, root_descriptor_count, root_constant_words;
    const XshRootBinding* bindings;
    uint32_t binding_count;
};
// xsh_rdna_options / xsh_rdna_result (ABI 5).
struct XshRdnaOptions {
    uint32_t size, stage, push_offset, user_sgprs, wave_size, bary_i, bary_j;
    int32_t tgid_sgpr[3];
    uint32_t local_size[3];
    uint32_t local_id_vgprs;
    uint32_t va_table_spec_id;
    uint32_t param_copies; // xshader ABI 12
    int32_t tg_size_sgpr;  // xshader ABI 13, compute: SGPR of the thread-group word (-1: none)
    uint32_t lds_bytes;    // xshader ABI 13, compute: LDS of a workgroup
};
static_assert(sizeof(XshRdnaOptions) == 72); // tests/contract/xsh_abi/xsh_abi.golden
// Options of this size (ABI 12) keep the result's textures in TextureRef's layout and refuse
// pairs sampled as 3D: the graphics stages pass it. The compute stage passes ABI 13 (LDS, TG word)
// and gets XshRdnaTexture13 entries.
constexpr uint32_t kXshRdnaOptionsSize12 = 64;
struct XshRdnaTexture13 {
    TextureRef ref;
    uint32_t dim; // MIMG dim: 1 2D, 2 3D, 5 2D array
};
static_assert(sizeof(TextureRef) == 52 && sizeof(XshRdnaTexture13) == 56);
struct XshRdnaResult {
    XshResult base;
    uint32_t stage, params, position, smooth, flat, colors, depth, kills, push_words,
        texture_count;
    const TextureRef* textures;
    uint32_t node_count;
    const ExprNode* nodes;
    uint32_t user_sgpr_reads; // xshader ABI 11
    uint32_t flat_copies;     // xshader ABI 12
};
struct Xshader {
    uint32_t (*evaluate)(const ExprNode*, uint32_t, const int32_t*, uint32_t, const uint32_t*,
                         uint32_t, ReadDwordFn, void*, uint32_t*);
    uint32_t (*describe_texture)(const uint32_t*, TextureView*, char*, size_t);
    uint32_t (*describe_texture_sized)(const uint32_t*, TextureView*, size_t, char*, size_t); // ABI 13
    uint32_t (*describe_sampler)(const uint32_t*, SamplerState*, char*, size_t);
    XshRdnaResult* (*translate_rdna)(const void*, uint64_t, const XshRdnaOptions*);
    void (*release_rdna)(XshRdnaResult*);
    uint32_t (*abi_version)();
    XshResult* (*translate)(const void*, uint64_t);
    void (*release)(XshResult*);
    XshResult* (*translate_with)(const void*, uint64_t, const XshOptions*);
};

// SpecId of the VA table address in translated shaders (dxil-spirv patch).
constexpr uint32_t kVaTableSpecId = 100;

// Loaded once; null when xshader.dll is absent or of another ABI version.
const Xshader* xshader() {
    static constinit Xshader api{};
    static constinit void* lock = nullptr;
    AcquireSRWLockExclusive(&lock);
    static constinit int state = 0; // 0 unknown, 1 loaded, 2 absent
    if (state == 0) {
        void* dll = LoadLibraryA("xshader.dll");
        if (dll != nullptr) {
            api.abi_version = reinterpret_cast<uint32_t (*)()>(GetProcAddress(dll, "xsh_abi_version"));
            api.translate =
                reinterpret_cast<XshResult* (*)(const void*, uint64_t)>(GetProcAddress(dll, "xsh_translate"));
            api.release = reinterpret_cast<void (*)(XshResult*)>(GetProcAddress(dll, "xsh_result_free"));
            api.translate_with =
                reinterpret_cast<XshResult* (*)(const void*, uint64_t, const XshOptions*)>(
                    GetProcAddress(dll, "xsh_translate_with"));
        }
        if (dll != nullptr) {
            api.evaluate =
                reinterpret_cast<decltype(api.evaluate)>(GetProcAddress(dll, "xsh_rdna_evaluate"));
            api.describe_texture = reinterpret_cast<decltype(api.describe_texture)>(
                GetProcAddress(dll, "xsh_describe_texture"));
            api.describe_texture_sized = reinterpret_cast<decltype(api.describe_texture_sized)>(
                GetProcAddress(dll, "xsh_describe_texture_sized"));
            api.describe_sampler = reinterpret_cast<decltype(api.describe_sampler)>(
                GetProcAddress(dll, "xsh_describe_sampler"));
            api.translate_rdna = reinterpret_cast<XshRdnaResult* (*)(
                const void*, uint64_t, const XshRdnaOptions*)>(
                GetProcAddress(dll, "xsh_translate_rdna"));
            api.release_rdna =
                reinterpret_cast<void (*)(XshRdnaResult*)>(GetProcAddress(dll, "xsh_rdna_result_free"));
        }
        const bool ok = api.abi_version && api.translate && api.release && api.translate_with &&
                        api.abi_version() >= 2;
        state = ok ? 1 : 2;
        Line()
            .str("d3d12_xs.dll: shader translator ")
            .str(ok ? (api.abi_version() >= 12 && api.translate_rdna != nullptr
                          ? "xshader.dll (ABI 9, RDNA2 stages available) loaded"
                          : "xshader.dll (ABI 2) loaded")
                    : "unavailable (xshader.dll missing or ABI < 2): shaders not translated")
            .emit();
    }
    const Xshader* loaded = state == 1 ? &api : nullptr;
    ReleaseSRWLockExclusive(&lock);
    return loaded;
}

struct Translation {
    uint32_t status; // xsh_status, or ~0u when not attempted
    uint32_t* words; // HeapAlloc'd copy, null unless status == 0
    uint64_t word_count;
};

constinit uint64_t g_translated = 0, g_failed = 0;
constinit int64_t g_translate_ticks = 0;

struct Pipeline {
    Object header;
    uint32_t refs;
    ComputeDesc desc; // desc.cs points at `bytecode`
    uint64_t hash;
    uint8_t* bytecode; // copy, after the struct
    Translation spirv;
    const RootLayout* root; // of desc.root_signature (the title keeps it alive)
    VkPipeline vk;          // null when the pipeline cannot run
};

Translation translate_shader(const uint8_t* code, uint64_t bytes, uint64_t hash,
                             const XshOptions* options = nullptr) {
    Translation t{~0u, nullptr, 0};
    const Xshader* x = xshader();
    if (x == nullptr)
        return t;
    if (options && x->abi_version() < 3) {
        for (uint32_t i = 0; i < options->binding_count; ++i)
            if (options->bindings[i].kind >= 5) {
                t.status = 3;
                Line().str("d3d12_xs.dll: buffer tables require xshader ABI 3").emit();
                return t;
            }
    }
    int64_t t0 = 0, t1 = 0, freq = 1;
    QueryPerformanceCounter(&t0);
    XshResult* r = x->translate_with(code, bytes, options);
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&freq);
    g_translate_ticks += t1 - t0;
    if (r == nullptr) {
        t.status = 4;
        return t;
    }
    t.status = r->status;
    if (r->status == 0) {
        t.words = static_cast<uint32_t*>(HeapAlloc(GetProcessHeap(), 0, r->word_count * 4));
        if (t.words != nullptr) {
            __builtin_memcpy(t.words, r->words, r->word_count * 4);
            t.word_count = r->word_count;
        }
        ++g_translated;
    } else {
        ++g_failed;
    }
    const uint64_t us = static_cast<uint64_t>((t1 - t0) * 1000000 / (freq != 0 ? freq : 1));
    stats::add(r->status == 0 ? stats::kShadersTranslated : stats::kShadersFailed);
    stats::add(stats::kShaderTranslateUs, us);
    if (r->status != 0 || rt::should_log(g_translated, 8))
        Line()
            .str("d3d12_xs.dll: shader ")
            .kv("hash", hash)
            .str(r->status == 0 ? " translated" : " NOT translated")
            .kv("status", r->status)
            .kv("spirv_words", r->word_count)
            .kv("us", us)
            .kv("translated", g_translated)
            .kv("failed", g_failed)
            .str(r->status == 0 ? "" : " message=")
            .str(r->status == 0 ? "" : r->message)
            .emit();
    x->release(r);
    return t;
}

uint32_t pipeline_add_ref(Pipeline* p) {
    return __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
}
// The compute VkPipeline of a translated shader, with the VA table address as its 64-bit
// specialization constant. Null on any failure (logged).
VkPipeline build_compute_pipeline(const Translation& spirv, const RootLayout* root, uint64_t hash) {
    if (spirv.status != 0 || spirv.words == nullptr || root == nullptr ||
        root->layout == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;
    const auto& b = vkb::get();
    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = spirv.word_count * 4;
    smci.pCode = spirv.words;
    VkShaderModule module = VK_NULL_HANDLE;
    VkResult vr = b.create_shader_module(b.device, &smci, nullptr, &module);
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vr == VK_SUCCESS) {
        const uint64_t table = va_table_device_address();
        const VkSpecializationMapEntry entry{kVaTableSpecId, 0, 8};
        VkSpecializationInfo spec{1, &entry, 8, &table};
        VkComputePipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName = "main";
        ci.stage.pSpecializationInfo = &spec;
        ci.layout = root->layout;
        vr = b.create_compute_pipelines(b.device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline);
        b.destroy_shader_module(b.device, module, nullptr);
    }
    static constinit uint64_t built = 0;
    if (vr != VK_SUCCESS || rt::should_log(rt::bump(&built), 16))
        Line()
            .str(vr == VK_SUCCESS ? "d3d12_xs.dll: compute VkPipeline built"
                                  : "d3d12_xs.dll: compute VkPipeline FAILED")
            .kv("hash", hash)
            .kv("VkResult", static_cast<uint32_t>(vr))
            .kv("push_bytes", root->push_bytes)
            .emit();
    if (vr == VK_SUCCESS)
        stats::add(stats::kComputePipelines);
    return vr == VK_SUCCESS ? pipeline : VK_NULL_HANDLE;
}

uint32_t pipeline_release(Pipeline* p) {
    const uint32_t left = __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        if (p->spirv.words != nullptr)
            HeapFree(GetProcessHeap(), 0, p->spirv.words);
        if (p->vk != VK_NULL_HANDLE) {
            const auto& b = vkb::get();
            b.destroy_pipeline(b.device, p->vk, nullptr);
        }
        if (p->root) {
            using Release = uint32_t (*)(void*);
            auto* root = static_cast<Object*>(p->desc.root_signature);
            reinterpret_cast<Release>(root->vtable[2])(root);
        }
        HeapFree(GetProcessHeap(), 0, p);
    }
    return left;
}
HRESULT pipeline_get_device(Pipeline*, const void* riid, void** out) {
    Object* d = device();
    using QueryInterface = HRESULT (*)(Object*, const void*, void**);
    return reinterpret_cast<QueryInterface>(d->vtable[0])(d, riid, out);
}

uint64_t fnv1a64(const uint8_t* p, uint64_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < n; ++i)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

// Writes the bytecode to $D3D12XS_SHADER_DUMP/cs-<hash>.bin unless it is there already.
void dump_shader(const char* kind, const uint8_t* code, uint64_t bytes, uint64_t hash) {
    char dir[260];
    // Image readbacks (frame / target PPMs) and traced draws' code also go to D3D12XS_IMAGE_DUMP, so they can be written
    // without dumping every shader (which slows the boot and changes what the title does).
    const bool image = (kind[0] == 'f' && kind[1] == 'r') ||
                       (kind[0] == 't' && (kind[1] == 'a' || kind[1] == 'r' || kind[1] == 'x'));
    rt::DWORD n = image ? GetEnvironmentVariableA("D3D12XS_IMAGE_DUMP", dir, sizeof dir) : 0;
    if (n == 0)
        n = GetEnvironmentVariableA("D3D12XS_SHADER_DUMP", dir, sizeof dir);
    if (n == 0 || n >= sizeof dir - 32 || bytes > 0xffffffffull)
        return;
    wchar_t path[300];
    uint32_t at = 0;
    for (uint32_t i = 0; i < n; ++i)
        path[at++] = static_cast<wchar_t>(dir[i]);
    path[at++] = L'\\';
    for (const char* k = kind; *k != 0; ++k)
        path[at++] = static_cast<wchar_t>(*k);
    path[at++] = L'-';
    for (int i = 15; i >= 0; --i)
        path[at++] = static_cast<wchar_t>("0123456789abcdef"[(hash >> (4 * i)) & 0xf]);
    for (const char* e = ".bin"; *e != 0; ++e)
        path[at++] = static_cast<wchar_t>(*e);
    path[at] = 0;
    rt::HANDLE f = CreateFileW(path, 0x40000000 /* GENERIC_WRITE */, 0, nullptr,
                               1 /* CREATE_NEW: an existing file has the same bytes */,
                               0x80 /* FILE_ATTRIBUTE_NORMAL */, nullptr);
    if (f == reinterpret_cast<rt::HANDLE>(-1))
        return;
    rt::DWORD written = 0;
    WriteFile(f, code, static_cast<rt::DWORD>(bytes), &written, nullptr);
    CloseHandle(f);
}

} // namespace

bool compute_pipeline_info(const void* pso, VkPipeline* pipeline, const RootLayout** root) {
    const auto* p = static_cast<const Pipeline*>(pso);
    if (p == nullptr || p->header.magic != rt::com::kObjectMagic ||
        p->header.vtable != g_vt_pipeline)
        return false;
    *pipeline = p->vk;
    *root = p->root;
    return true;
}

HRESULT create_compute_pipeline_x(const void* desc_in, uint64_t arg2, uint64_t arg3,
                                  const void* riid, void** out, void* caller) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kPipelineIid)) {
        Line().str("d3d12_xs.dll: compute pipeline riid=").guid(riid).str(" unknown").emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device(x)::slot 62 (unknown riid)", caller,
                 reinterpret_cast<uint64_t>(desc_in), arg2, arg3, 0);
    }
    if (desc_in == nullptr)
        return kInvalidArg;
    const auto& d = *static_cast<const ComputeDesc*>(desc_in);
    if (d.cs == nullptr || d.cs_bytes == 0 || d.cs_bytes > (256u << 20))
        return kInvalidArg;
    const auto* code = static_cast<const uint8_t*>(d.cs);
    const uint64_t hash = fnv1a64(code, d.cs_bytes);
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    if (rt::should_log(n, 64)) {
        Line l;
        l.str("d3d12_xs.dll: compute pipeline #")
            .dec(n)
            .kv("root_signature", reinterpret_cast<uint64_t>(d.root_signature))
            .kv("cs_bytes", d.cs_bytes)
            .kv("hash", hash)
            .kv("node_mask", d.node_mask)
            .kv("cached_bytes", d.cached_bytes)
            .kv("flags", d.flags)
            .kv("arg2", arg2)
            .kv("arg3", arg3)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .str(" head=");
        for (uint64_t i = 0; i < d.cs_bytes && i < 48; ++i)
            l.hex_digits(code[i], 2);
        l.emit();
    }
    dump_shader("cs", code, d.cs_bytes, hash);
    auto* p = static_cast<Pipeline*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Pipeline) + d.cs_bytes));
    if (p == nullptr)
        return kOutOfMemory;
    static constinit uint32_t once = 0;
    init_vtable_once(g_vt_pipeline, &once, [](void**) {
        g_vt_pipeline[1] = reinterpret_cast<void*>(&pipeline_add_ref);
        g_vt_pipeline[2] = reinterpret_cast<void*>(&pipeline_release);
        g_vt_pipeline[6] = reinterpret_cast<void*>(&object_set_name);
        g_vt_pipeline[7] = reinterpret_cast<void*>(&pipeline_get_device);
    });
    *p = Pipeline{{g_vt_pipeline, "d3d12_xs.dll", "ID3D12PipelineState(compute)", &kPipelineIid},
                  1,
                  d,
                  hash,
                  reinterpret_cast<uint8_t*>(p + 1),
                  Translation{~0u, nullptr, 0},
                  nullptr,
                  VK_NULL_HANDLE};
    __builtin_memcpy(p->bytecode, code, d.cs_bytes);
    p->desc.cs = p->bytecode;
    p->desc.cached = nullptr;
    p->desc.cached_bytes = 0;
    // With a supported root signature the shader is translated for its Vulkan layout (root
    // descriptors and constants in push constants, raw guest addresses through the VA table) and
    // a compute VkPipeline is built; otherwise it is only translated with the evaluation model.
    p->root = root_signature_layout(d.root_signature);
    p->vk = VK_NULL_HANDLE;
    if (p->root) {
        using AddRef = uint32_t (*)(void*);
        auto* root = static_cast<Object*>(d.root_signature);
        reinterpret_cast<AddRef>(root->vtable[1])(root);
    }
    if (p->root != nullptr && p->root->supported) {
        XshRootBinding bindings[kMaxRootParams];
        for (uint32_t i = 0; i < p->root->param_count; ++i) {
            const RootParam& rp = p->root->params[i];
            bindings[i] = XshRootBinding{rp.type == 0 ? rp.table_kind : rp.type, rp.space, rp.reg, rp.index, rp.words};
        }
        const XshOptions options{sizeof(XshOptions),      kVaTableSpecId, p->root->descriptors,
                                 p->root->constant_words, bindings,       p->root->param_count};
        p->spirv = translate_shader(p->bytecode, d.cs_bytes, hash, &options);
        p->vk = build_compute_pipeline(p->spirv, p->root, hash);
    } else {
        p->spirv = translate_shader(p->bytecode, d.cs_bytes, hash);
        Line()
            .str("d3d12_xs.dll: compute pipeline without a Vulkan root layout: cannot run")
            .kv("hash", hash)
            .str(p->root == nullptr ? " (root signature not ours)" : " ")
            .str(p->root == nullptr ? "" : p->root->why)
            .emit();
    }
    *out = p;
    return kOk;
}

// ---- Pipeline state streams (console slot 86) ---------------------------------------------
//
// The title calls slot 86(&{SizeInBytes, pPipelineStateSubobjectStream}, IID_ID3D12PipelineState,
// out) (exe+0x142479a87; stream built by exe+0x14086f090): the shape of the public
// ID3D12Device2::CreatePipelineState. The stream is a sequence of subobjects, each a 32-bit type
// followed by its data at the data's natural alignment, the whole padded to pointer size. Known
// public types are parsed with their public sizes; an unknown type stops with a diagnostic (its
// size cannot be guessed). Every shader in the stream is dumped (D3D12XS_SHADER_DUMP) and
// translated by xshader.dll; no VkPipeline is built yet (graphics state translation is next).
namespace {

struct SubobjectInfo {
    const char* name;
    uint32_t size;  // data bytes
    uint32_t align; // data alignment
    const char* stage; // shader stage prefix for dumps, or null
};
// D3D12_PIPELINE_STATE_SUBOBJECT_TYPE 0..27 (d3d12.h).
constexpr SubobjectInfo kSubobjects[] = {
    {"ROOT_SIGNATURE", 8, 8, nullptr},     {"VS", 16, 8, "vs"},
    {"PS", 16, 8, "ps"},                   {"DS", 16, 8, "ds"},
    {"HS", 16, 8, "hs"},                   {"GS", 16, 8, "gs"},
    {"CS", 16, 8, "cs"},                   {"STREAM_OUTPUT", 32, 8, nullptr},
    {"BLEND", 328, 4, nullptr},            {"SAMPLE_MASK", 4, 4, nullptr},
    {"RASTERIZER", 44, 4, nullptr},        {"DEPTH_STENCIL", 52, 4, nullptr},
    {"INPUT_LAYOUT", 16, 8, nullptr},      {"IB_STRIP_CUT_VALUE", 4, 4, nullptr},
    {"PRIMITIVE_TOPOLOGY", 4, 4, nullptr}, {"RENDER_TARGET_FORMATS", 36, 4, nullptr},
    {"DEPTH_STENCIL_FORMAT", 4, 4, nullptr}, {"SAMPLE_DESC", 8, 4, nullptr},
    {"NODE_MASK", 4, 4, nullptr},          {"CACHED_PSO", 16, 8, nullptr},
    {"FLAGS", 4, 4, nullptr},              {"DEPTH_STENCIL1", 56, 4, nullptr},
    {"VIEW_INSTANCING", 24, 8, nullptr},   {nullptr, 0, 0, nullptr},
    {"AS", 16, 8, "as"},                   {"MS", 16, 8, "ms"},
    {"DEPTH_STENCIL2", 60, 4, nullptr},    {"RASTERIZER1", 44, 4, nullptr},
};
constexpr uint32_t kSubobjectTypes = sizeof kSubobjects / sizeof kSubobjects[0];

constexpr uint64_t align_up(uint64_t v, uint64_t a) {
    return (v + a - 1) & ~(a - 1);
}

constinit void* g_vt_stream_pipeline[kSlots] = {};

constexpr uint32_t kMaxStages = 8;
struct StreamPipeline {
    Object header;
    uint32_t refs;
    void* root_signature;
    uint32_t stage_count;
    struct Stage {
        uint32_t type;
        uint64_t hash;
        uint8_t* bytecode; // HeapAlloc'd copy
        uint64_t bytes;
        Translation spirv;
    } stages[kMaxStages];
    uint8_t* stream; // copy of the stream (state subobjects for the Vulkan pipeline later)
    uint64_t stream_bytes;
};

uint32_t stream_pipeline_add_ref(StreamPipeline* p) {
    return __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
}
uint32_t stream_pipeline_release(StreamPipeline* p) {
    const uint32_t left = __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        for (uint32_t i = 0; i < p->stage_count; ++i) {
            HeapFree(GetProcessHeap(), 0, p->stages[i].bytecode);
            if (p->stages[i].spirv.words != nullptr)
                HeapFree(GetProcessHeap(), 0, p->stages[i].spirv.words);
        }
        if (p->root_signature) {
            auto* root = static_cast<Object*>(p->root_signature);
            using Release = uint32_t (*)(Object*);
            reinterpret_cast<Release>(root->vtable[2])(root);
        }
        HeapFree(GetProcessHeap(), 0, p);
    }
    return left;
}

} // namespace

// ---- Console slots 67 and 57: compute and graphics pipelines from precompiled RDNA2 code ------
//
// Slot 57 (exe+0x142477578): same layout with one {code, meta} pair per stage after a and b;
// observed: a 0x184 bytes, b 0xbc, then two stages whose code (streamed from shaders.rpf through
// DirectStorage into GPU memory) disassembles as an RDNA2 pixel shader (v_interp, exp mrt0) and
// then a vertex shader (exp pos0/param0/param1); the qwords after the last pair are zero. The
// graphics state (blend, raster, formats) is not found yet: maybe in a (ASSUMED, not decoded).
//
//
// Evidence (boots boot2-20261128T0212*-p67*, probe since removed): the title (exe+0x1424800d5,
// several threads at once) passes &node->+0x18 of its own hash-table node and
// IID_ID3D12PipelineState. Desc, as observed (0x60 bytes between consecutive nodes):
//   +0x00 root signature (one of ours)
//   +0x08 {pointer, 0x1c}   same 28 bytes in every pipeline seen
//   +0x18 {pointer, 0x14}   20 bytes, per pipeline
//   +0x28 {GPU memory pointer, 0x180..0x2c0}   code, in 0x200-aligned slots of title memory
//   +0x38 {pointer, 0x118..0x1d8}   per pipeline (metadata: not decoded)
//   +0x48, +0x50 pointers, +0x58 a 64-bit value (hash?): not interpreted
// The code disassembles as valid gfx1030 (RDNA2) compute kernels (llvm-mc: s_load from user
// SGPRs, image_sample_l / image_store on 2D arrays, s_endpgm, s_code_end padding; 6-7 invalid
// encodings only in the first ~0x30 bytes; a random control blob of the same size gives 36).
// Field names other than the root signature are ASSUMED from those observations.
//
// Status: there is no RDNA2 -> SPIR-V frontend, so the pipeline records copies of the four blobs
// and cannot run: it is not a compute pipeline for compute_pipeline_info(), and every Dispatch
// with it is refused (commandlist.cpp, logged). Blobs are dumped (D3D12XS_SHADER_DUMP) as
// isa-a/-b/-code/-meta-<hash>.bin.
namespace {
constinit void* g_vt_isa_pipeline[kSlots] = {};
constexpr uint32_t kIsaMaxStages = 5;
// The result of translating one stage of an ISA pipeline (kept: the SPIR-V and the interface).
struct RdnaStage {
    uint8_t state; // 0 not tried, 1 translated, 2 failed
    uint32_t* words;
    uint64_t word_count;
    uint32_t stage, params, position, smooth, flat, colors, depth, kills, push_words;
    uint32_t user_sgpr_reads, flat_copies;
    uint32_t texture_count;
    TextureRef textures[kMaxTextures];
    uint32_t texture_dims[kMaxTextures]; // MIMG dim per pair: 1 2D, 2 3D, 5 2D array
    ExprNode* nodes; // HeapAlloc'd
    uint32_t node_count;
};
constexpr uint32_t kIsaBlobs = 2 + 2 * kIsaMaxStages; // a, b, then {code, meta} per stage
struct IsaPipeline {
    Object header;
    uint32_t refs;
    bool graphics;
    uint32_t stages;
    void* root_signature;
    uint64_t code_hash[kIsaMaxStages];
    uint8_t* blob[kIsaBlobs]; // HeapAlloc'd copies
    uint64_t bytes[kIsaBlobs];
    // RDNA2 stage translation, on demand (rdna_stage): 0 not tried, 1 translated, 2 failed.
    RdnaStage stage[kIsaMaxStages];
    void* gpu_cache[2]; // executable VkPipelines when the title binds this pipeline directly
    // Compute (D3D12XS_RDNA_COMPUTE=1): the VkPipeline of the translated stage, built at the
    // first Dispatch (isa_compute_prepare). State 0 not tried, 1 built, 2 refused (`refusal`).
    uint8_t compute_state;
    VkPipeline compute_vk;
    const char* compute_refusal;
};
uint32_t isa_pipeline_add_ref(IsaPipeline* p) {
    return __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
}
uint32_t isa_pipeline_release(IsaPipeline* p) {
    const uint32_t left = __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        for (uint32_t i = 0; i < kIsaBlobs; ++i)
            if (p->blob[i] != nullptr)
                HeapFree(GetProcessHeap(), 0, p->blob[i]);
        for (auto& s : p->stage) {
            if (s.words != nullptr)
                HeapFree(GetProcessHeap(), 0, s.words);
            if (s.nodes != nullptr)
                HeapFree(GetProcessHeap(), 0, s.nodes);
        }
        graphics_release_pipeline(p->gpu_cache[0]);
        graphics_release_pipeline(p->gpu_cache[1]);
        if (p->compute_vk != VK_NULL_HANDLE) {
            const auto& b = vkb::get();
            b.destroy_pipeline(b.device, p->compute_vk, nullptr);
        }
        if (p->root_signature) {
            auto* root = static_cast<Object*>(p->root_signature);
            using Release = uint32_t (*)(Object*);
            reinterpret_cast<Release>(root->vtable[2])(root);
        }
        HeapFree(GetProcessHeap(), 0, p);
    }
    return left;
}
} // namespace

void copy_message(char* message, uint32_t message_bytes, const char* text) {
    if (message_bytes == 0)
        return;
    uint32_t i = 0;
    for (; text != nullptr && text[i] != 0 && i + 1 < message_bytes; ++i)
        message[i] = text[i];
    message[i] = 0;
}

// The options of the stage of an ISA compute pipeline (slot 67), from the dispatch registers in
// its blob a (shader/rdna_compute_regs.hpp): NUM_THREAD -> workgroup size, w4 bit 20 (the
// DISPATCH_INITIATOR CS_W32_EN bit, inferred from the title's code) -> wave32, RSRC2 -> user
// SGPRs, workgroup-id and thread-group-word SGPRs, local-id VGPRs, LDS bytes. The user SGPRs come
// from push word 0 (ASSUMED, as for the graphics stages: the compute root layout's push block is
// not decoded yet). Needs xshader ABI 13 (tg_size_sgpr, lds_bytes).
bool rdna_compute_options(const IsaPipeline* p, XshRdnaOptions* o, xsh_rdna_compute_regs* regs,
                          const char** refusal) {
    if (!xsh_rdna_decode_compute_regs(p->blob[0], p->bytes[0], regs)) {
        *refusal = "compute register blob a is not of the observed layout (28 bytes, header "
                   "0x4005cf00 0x6c090102)";
        return false;
    }
    if (regs->scratch != 0) {
        *refusal = "compute program uses scratch (RSRC2.SCRATCH_EN): no scratch buffer";
        return false;
    }
    o->size = sizeof *o;
    o->stage = 1; // XSH_RDNA_COMPUTE
    o->push_offset = 0;
    o->user_sgprs = regs->user_sgprs;
    o->wave_size = regs->wave_size;
    for (int i = 0; i < 3; ++i) {
        o->tgid_sgpr[i] = regs->tgid_sgpr[i];
        o->local_size[i] = regs->threads[i];
    }
    o->local_id_vgprs = regs->local_id_vgprs;
    o->tg_size_sgpr = regs->tg_size_sgpr;
    o->lds_bytes = regs->lds_bytes;
    return true;
}

// Translates stage `k` of an ISA pipeline (once; the result stays in the pipeline).
// Graphics: stage 0 is the pixel shader and stage 1 the vertex shader in every pipeline observed
// (2 stages). The push block layout is the title's ABI as the VS/PS GPU test decodes it from its
// code: VS user SGPRs s0..s9 at push word 0, PS s0..s12 at word 16; the user SGPR count of a given
// pipeline is not read from its metadata yet (13 covers both), and wave64 is assumed (observed for
// every PS; the VS size is undetermined). Compute: the one stage, with rdna_compute_options; its
// texture pairs sampled as 3D are refused (TextureRef has no dim yet). `message` receives the
// translator's text (or the refusal) on failure.
bool rdna_translate_stage(IsaPipeline* p, uint32_t k, char* message, uint32_t message_bytes) {
    RdnaStage& s = p->stage[k];
    if (s.state != 0) {
        if (message_bytes != 0)
            message[0] = 0;
        return s.state == 1;
    }
    const Xshader* x = xshader();
    if (x == nullptr || x->translate_rdna == nullptr || x->abi_version() < 12 || k >= p->stages) {
        s.state = 2;
        return false;
    }
    XshRdnaOptions o{};
    o.va_table_spec_id = kVaTableSpecId; // guest addresses go through the VA table (SpecId 100)
    if (!p->graphics) {
        xsh_rdna_compute_regs regs{};
        const char* refusal = nullptr;
        if (x->abi_version() < 13)
            refusal = "compute stages need xshader ABI 13 (LDS, thread-group word)";
        if (refusal != nullptr || !rdna_compute_options(p, &o, &regs, &refusal)) {
            copy_message(message, message_bytes, refusal);
            s.state = 2;
            return false;
        }
    } else {
        // ABI 13 (when available): texture pairs carry their MIMG dim, so a stage sampling a 3D
        // texture translates (PS a2f907d8, the title's grading pass) and the draw path is told
        // the dim (FinalStages::ps_texture_dims). ABI 12: 3D pairs refuse the stage, as before.
        o.size = x->abi_version() >= 13 ? sizeof o : kXshRdnaOptionsSize12;
        o.tg_size_sgpr = -1;
        o.lds_bytes = 0;
        o.stage = k == 0 ? 3 : 2; // fragment, vertex
        o.wave_size = 64;
        o.bary_i = 0; // pixel shaders: center barycentrics I, J in v0, v1
        o.bary_j = 1;
        o.user_sgprs = 13;
        o.push_offset = k == 0 ? 16 : 0;
        o.tgid_sgpr[0] = o.tgid_sgpr[1] = o.tgid_sgpr[2] = -1;
        o.local_size[0] = 32;
        o.local_size[1] = o.local_size[2] = 1;
        o.local_id_vgprs = 1;
        // The vertex stage writes the flat copies its pixel stage reads (attributes read both flat
        // and interpolated): the pixel stage (0) is translated first.
        if (k == 1 && p->stages > 0) {
            char ignored[8] = {};
            if (rdna_translate_stage(p, 0, ignored, sizeof ignored))
                o.param_copies = p->stage[0].flat_copies;
        }
    }
    XshRdnaResult* r = x->translate_rdna(p->blob[2 + 2 * k], p->bytes[2 + 2 * k], &o);
    if (r == nullptr) {
        s.state = 2;
        return false;
    }
    const bool ok = r->base.status == 0;
    if (ok) {
        s.words = static_cast<uint32_t*>(HeapAlloc(GetProcessHeap(), 0, r->base.word_count * 4));
        if (s.words == nullptr) {
            x->release_rdna(r);
            s.state = 2;
            return false;
        }
        __builtin_memcpy(s.words, r->base.words, r->base.word_count * 4);
        s.word_count = r->base.word_count;
        s.stage = r->stage;
        s.params = r->params;
        s.position = r->position;
        s.smooth = r->smooth;
        s.flat = r->flat;
        s.colors = r->colors;
        s.depth = r->depth;
        s.kills = r->kills;
        s.push_words = r->push_words;
        s.user_sgpr_reads = r->user_sgpr_reads;
        s.flat_copies = r->flat_copies;
        s.texture_count = r->texture_count;
        if (r->texture_count > kMaxTextures || r->node_count > 4096) {
            s.texture_count = kMaxTextures + 1; // refused at draw time
        } else if (r->texture_count != 0) {
            if (o.size == kXshRdnaOptionsSize12) {
                __builtin_memcpy(s.textures, r->textures, r->texture_count * sizeof(TextureRef));
                for (uint32_t i = 0; i < r->texture_count; ++i)
                    s.texture_dims[i] = s.textures[i].arrayed != 0 ? 5 : 1;
            } else {
                const auto* t13 = reinterpret_cast<const XshRdnaTexture13*>(r->textures);
                for (uint32_t i = 0; i < r->texture_count; ++i) {
                    s.textures[i] = t13[i].ref;
                    s.texture_dims[i] = t13[i].dim;
                }
            }
            s.nodes = static_cast<ExprNode*>(
                HeapAlloc(GetProcessHeap(), 0, r->node_count * sizeof(ExprNode)));
            if (s.nodes != nullptr) {
                __builtin_memcpy(s.nodes, r->nodes, r->node_count * sizeof(ExprNode));
                s.node_count = r->node_count;
            }
        }
    }
    copy_message(message, message_bytes, r->base.message);
    x->release_rdna(r);
    s.state = ok ? 1 : 2;
    return ok;
}

// Diagnostic (D3D12XS_RDNA_PROBE=1, off by default): translate every distinct stage code of the
// ISA pipelines as they are registered, to measure how many of the title's stages the RDNA2
// frontend accepts. Translation is otherwise on demand. Counts are per distinct code hash (for
// compute, per code and register blob: the same code may run as wave32 and wave64).
void rdna_probe(IsaPipeline* p) {
    static constinit int enabled = 0; // 0 unknown, 1 off, 2 on
    if (enabled == 0) {
        char v[4] = {};
        enabled = GetEnvironmentVariableA("D3D12XS_RDNA_PROBE", v, sizeof v) == 1 && v[0] == '1' ? 2 : 1;
    }
    if (enabled != 2)
        return;
    static constinit uint64_t seen[1 << 15] = {};
    static constinit uint32_t failed_logged = 0;
    static constinit uint32_t compute_ok = 0, compute_failed = 0;
    for (uint32_t k = 0; k < p->stages && k < 2; ++k) {
        uint64_t h = p->code_hash[k] | 1;
        if (!p->graphics)
            h = (h ^ fnv1a64(p->blob[0], p->bytes[0]) * 0x9e3779b97f4a7c15ull) | 1;
        uint32_t i = static_cast<uint32_t>(h >> 7) & ((1u << 15) - 1);
        bool known = false;
        while (seen[i] != 0) {
            if (seen[i] == h) {
                known = true;
                break;
            }
            i = (i + 1) & ((1u << 15) - 1);
        }
        if (known)
            continue;
        seen[i] = h;
        char msg[200];
        const bool ok = rdna_translate_stage(p, k, msg, sizeof msg);
        if (!p->graphics) {
            const uint32_t n = ok ? ++compute_ok : ++compute_failed;
            xsh_rdna_compute_regs regs{};
            const bool decoded = xsh_rdna_decode_compute_regs(p->blob[0], p->bytes[0], &regs) != 0;
            if ((!ok && failed_logged++ < 20000) || (ok && rt::should_log(n, 32))) {
                Line l;
                l.str(ok ? "d3d12_xs.dll: rdna compute stage translated"
                         : "d3d12_xs.dll: rdna compute stage NOT translated")
                    .kv("code_hash", p->code_hash[0])
                    .kv("code_bytes", p->bytes[2]);
                if (decoded)
                    l.kv("wave", regs.wave_size)
                        .kv("threads_x", regs.threads[0])
                        .kv("threads_y", regs.threads[1])
                        .kv("threads_z", regs.threads[2])
                        .kv("lds_bytes", regs.lds_bytes)
                        .kv("tg_size_sgpr", static_cast<uint32_t>(regs.tg_size_sgpr));
                l.kv("translated", compute_ok).kv("failed", compute_failed);
                if (!ok)
                    l.str(" message=").str(msg);
                l.emit();
            }
            continue;
        }
        stats::add(ok ? (k == 0 ? stats::kRdnaPsOk : stats::kRdnaVsOk)
                      : (k == 0 ? stats::kRdnaPsFailed : stats::kRdnaVsFailed));
        if (!ok && failed_logged++ < 20000)
            Line()
                .str("d3d12_xs.dll: rdna stage NOT translated: ")
                .str(k == 0 ? "pixel" : "vertex")
                .kv("code_hash", p->code_hash[k])
                .kv("code_bytes", p->bytes[2 + 2 * k])
                .str(" message=")
                .str(msg)
                .emit();
    }
}

HRESULT create_isa_pipeline(const void* desc_in, const void* riid, void** out, void* caller,
                            bool graphics) {
    const char* slot = graphics ? "slot 57" : "slot 67";
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kPipelineIid)) {
        Line().str("d3d12_xs.dll: ").str(slot).str(" riid=").guid(riid).str(" unknown").emit();
        rt::stub("d3d12_xs.dll",
                 graphics ? "ID3D12Device(x)::slot 57 (unknown riid)"
                          : "ID3D12Device(x)::slot 67 (unknown riid)",
                 caller, reinterpret_cast<uint64_t>(desc_in), 0, 0, 0);
    }
    if (desc_in == nullptr)
        return kInvalidArg;
    const auto* q = static_cast<const uint64_t*>(desc_in);
    // Compute: exactly one stage (what follows is not a pair). Graphics: stages until a null
    // code pointer (observed: 2, pixel then vertex shader).
    uint32_t stages = 1;
    if (graphics)
        for (stages = 0; stages < kIsaMaxStages && q[5 + 4 * stages] != 0; ++stages) {
        }
    if (stages == 0) {
        Line().str("d3d12_xs.dll: ").str(slot).str(" desc without a shader stage").emit();
        return kInvalidArg;
    }
    auto* p =
        static_cast<IsaPipeline*>(HeapAlloc(GetProcessHeap(), 0x8 /* zero */, sizeof(IsaPipeline)));
    if (p == nullptr)
        return kOutOfMemory;
    p->refs = 1; // Failure cleanup also owns a reference, before any blobs are copied.
    p->graphics = graphics;
    p->stages = stages;
    void* root = reinterpret_cast<void*>(q[0]);
    if (root && !root_signature_layout(root)) {
        isa_pipeline_release(p);
        return kInvalidArg;
    }
    p->root_signature = root;
    if (root) {
        using AddRef = uint32_t (*)(Object*);
        auto* owner = static_cast<Object*>(root);
        reinterpret_cast<AddRef>(owner->vtable[1])(owner);
    }
    const uint32_t blobs = 2 + 2 * stages;
    uint64_t hashes[kIsaBlobs] = {};
    for (uint32_t i = 0; i < blobs; ++i) {
        const auto* at = reinterpret_cast<const uint8_t*>(q[1 + 2 * i]);
        const uint64_t bytes = q[2 + 2 * i];
        if (at == nullptr || bytes == 0 || bytes > (1u << 20)) {
            Line()
                .str("d3d12_xs.dll: ")
                .str(slot)
                .str(" desc blob ")
                .dec(i)
                .str(" missing or too large")
                .kv("at", q[1 + 2 * i])
                .kv("bytes", bytes)
                .emit();
            isa_pipeline_release(p);
            return kInvalidArg;
        }
        p->blob[i] = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), 0, bytes));
        if (p->blob[i] == nullptr) {
            isa_pipeline_release(p);
            return kOutOfMemory;
        }
        __builtin_memcpy(p->blob[i], at, bytes);
        p->bytes[i] = bytes;
        const uint64_t hash = fnv1a64(at, bytes);
        hashes[i] = hash;
        const bool code = i >= 2 && (i % 2) == 0;
        dump_shader(i == 0   ? "isa-a"
                    : i == 1 ? "isa-b"
                    : code   ? "isa-code"
                             : "isa-meta",
                    at, bytes, hash);
        if (code)
            p->code_hash[(i - 2) / 2] = hash;
    }
    // With D3D12XS_SHADER_DUMP: one manifest line per pipeline pairing its dumped blobs (code and
    // metadata of each stage, a, b), for the metadata study (not rate-limited).
    {
        char dir[8];
        if (GetEnvironmentVariableA("D3D12XS_SHADER_DUMP", dir, sizeof dir) != 0) {
            Line l;
            l.str("isa-manifest ").str(graphics ? "gfx" : "cs").kv("a", hashes[0]).kv("b", hashes[1]);
            for (uint32_t k = 0; k < stages; ++k)
                l.kv("code", hashes[2 + 2 * k]).kv("meta", hashes[3 + 2 * k]);
            l.emit();
        }
    }
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    stats::add(graphics ? stats::kIsaGraphicsPipelines : stats::kIsaPipelines);
    if (rt::should_log(n, 32)) {
        Line l;
        l.str("d3d12_xs.dll: ISA ")
            .str(graphics ? "graphics" : "compute")
            .str(" pipeline #")
            .dec(n)
            .kv("root_signature", q[0])
            .kv("stages", stages)
            .kv("a_bytes", p->bytes[0])
            .kv("b_bytes", p->bytes[1]);
        for (uint32_t k = 0; k < stages; ++k)
            l.kv("code_bytes", p->bytes[2 + 2 * k]).kv("code_hash", p->code_hash[k]);
        l.kv("caller", reinterpret_cast<uint64_t>(caller))
            .str(" (RDNA2 code, no translator: cannot run)")
            .emit();
    }
    static constinit uint32_t once = 0;
    init_vtable_once(g_vt_isa_pipeline, &once, [](void**) {
        g_vt_isa_pipeline[1] = reinterpret_cast<void*>(&isa_pipeline_add_ref);
        g_vt_isa_pipeline[2] = reinterpret_cast<void*>(&isa_pipeline_release);
        g_vt_isa_pipeline[6] = reinterpret_cast<void*>(&object_set_name);
        g_vt_isa_pipeline[7] = reinterpret_cast<void*>(&pipeline_get_device);
    });
    p->header =
        Object{g_vt_isa_pipeline, "d3d12_xs.dll",
               graphics ? "ID3D12PipelineState(ISA graphics)" : "ID3D12PipelineState(ISA compute)",
               &kPipelineIid};
    p->refs = 1;
    rdna_probe(p);
    *out = p;
    return kOk;
}

// ---- Console slot 55: the final graphics pipeline ----------------------------------------------
//
// Slot 55 (a, count, state, riid, out): `a` is an ISA graphics pipeline from slot 57 (checked:
// it must be one of ours), `count` was 1, `state` points at a block the title builds on its
// stack (0x140 bytes read here: the call site fills 8 entries of 0x28 bytes, the first with
// {2, 0, 0, 1, 0, 5, 6, 1, ...} and the rest with a repeating 10-dword group ending in the
// mask 0xf, the shape of a per-render-target blend description; that reading is a HYPOTHESIS)
// and riid is a console interface {765a30f3-f624-4c6f-a828-ace948622445}. The object records
// all of it and keeps its base pipeline alive. It is NOT executable: no VkPipeline is built.
constexpr rt::Guid kFinalPipelineIid = rt::guid("765a30f3-f624-4c6f-a828-ace948622445");
// The state is `count` blocks at a fixed stride of 83 dwords (0x14c bytes): a tag dword and a
// union as large as its largest member, D3D12_BLEND_DESC (2 + 8 * 10 dwords). Boot g8: the
// title's two-block pipelines put a depth-stencil block (tag 0) at dword 0 and a blend block
// (tag 2) at dword 0x53; the rest of block 0 after its 14 used dwords is stale stack. Up to four
// blocks are kept (one per known tag).
constexpr uint32_t kFinalStateBlockDwords = 83, kFinalStateBlocks = 4;
constexpr uint32_t kFinalStateBytes = kFinalStateBlockDwords * 4 * kFinalStateBlocks;
struct FinalPipeline {
    Object header;
    uint32_t refs;
    uint32_t count;
    IsaPipeline* base;
    uint8_t state[kFinalStateBytes];
    void* gpu_cache[2]; // executable VkPipelines of the graphics bridge (non-rect, rect list)
    DepthState depth;   // set only through XRuntimeSetPipelineDepthState
};
constinit void* g_vt_final_pipeline[rt::com::kSlots] = {};
uint32_t final_pipeline_add_ref(FinalPipeline* p) {
    return __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
}
uint32_t final_pipeline_release(FinalPipeline* p) {
    const uint32_t left = __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        graphics_release_pipeline(p->gpu_cache[0]);
        graphics_release_pipeline(p->gpu_cache[1]);
        isa_pipeline_release(p->base);
        HeapFree(GetProcessHeap(), 0, p);
    }
    return left;
}

HRESULT create_final_pipeline(const void* base, uint64_t count, const void* state,
                              const void* riid, void** out, void* caller) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    const auto* b = static_cast<const IsaPipeline*>(base);
    if (b == nullptr || b->header.magic != rt::com::kObjectMagic ||
        b->header.vtable != g_vt_isa_pipeline || !b->graphics || riid == nullptr ||
        !rt::same(riid, kFinalPipelineIid) || state == nullptr)
        rt::stub("d3d12_xs.dll", "ID3D12Device(x)::slot 55 (unexpected arguments)", caller,
                 reinterpret_cast<uint64_t>(base), count, reinterpret_cast<uint64_t>(state),
                 riid != nullptr && rt::same(riid, kFinalPipelineIid));
    auto* p = static_cast<FinalPipeline*>(
        HeapAlloc(GetProcessHeap(), 0x8 /* zero */, sizeof(FinalPipeline)));
    if (p == nullptr)
        return kOutOfMemory;
    static constinit uint32_t once = 0;
    init_vtable_once(g_vt_final_pipeline, &once, [](void**) {
        g_vt_final_pipeline[1] = reinterpret_cast<void*>(&final_pipeline_add_ref);
        g_vt_final_pipeline[2] = reinterpret_cast<void*>(&final_pipeline_release);
        g_vt_final_pipeline[6] = reinterpret_cast<void*>(&object_set_name);
        g_vt_final_pipeline[7] = reinterpret_cast<void*>(&pipeline_get_device);
    });
    p->header = Object{g_vt_final_pipeline, "d3d12_xs.dll",
                       "ID3D12PipelineState(final graphics, not executable)", &kFinalPipelineIid};
    p->refs = 1;
    p->count = static_cast<uint32_t>(count);
    p->base = const_cast<IsaPipeline*>(b);
    isa_pipeline_add_ref(p->base);
    // Only the title's `count` blocks are read (the rest of the copy stays zero).
    __builtin_memcpy(p->state, state, kFinalStateBlockDwords * 4 * (count < kFinalStateBlocks ? count : kFinalStateBlocks));
    // With D3D12XS_SHADER_DUMP: the state block (layout a hypothesis) once per distinct content,
    // and a manifest line pairing it with the base pipeline's stages, for offline study.
    {
        char dir[8];
        if (GetEnvironmentVariableA("D3D12XS_SHADER_DUMP", dir, sizeof dir) != 0) {
            const uint64_t h = dump_blob("final-state", p->state, kFinalStateBytes);
            Line()
                .str("final-manifest")
                .kv("state", h)
                .kv("ps", b->stages > 0 ? b->code_hash[0] : 0)
                .kv("vs", b->stages > 1 ? b->code_hash[1] : 0)
                .kv("count", count)
                .emit();
        }
    }
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    stats::add(stats::kFinalPipelines);
    if (rt::should_log(n, 32))
        Line()
            .str("d3d12_xs.dll: final graphics pipeline #")
            .dec(n)
            .kv("pso", reinterpret_cast<uint64_t>(p))
            .kv("base", reinterpret_cast<uint64_t>(base))
            .kv("count", count)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .str(" (recorded, no VkPipeline)")
            .emit();
    *out = p;
    return kOk;
}

// Called when a list binds a pipeline (SetPipelineState): a final graphics pipeline gets its
// stages translated now (the first use), and the outcome is logged and counted. Binding does
// not create a VkPipeline: that is not implemented, so nothing here makes a pipeline executable.
void graphics_pipeline_bound(const void* pso, void* caller) {
    auto* f = const_cast<FinalPipeline*>(static_cast<const FinalPipeline*>(pso));
    if (!is_final_graphics_pipeline(pso))
        return;
    stats::add(stats::kGraphicsBound);
    // A final pipeline (slot 55) over its ISA pipeline, or an ISA graphics pipeline bound directly.
    const bool final = f->header.vtable == g_vt_final_pipeline;
    IsaPipeline* b = final ? f->base : static_cast<IsaPipeline*>(const_cast<void*>(pso));
    char msg[2][200] = {};
    bool ok[2] = {};
    bool fresh = false;
    for (uint32_t k = 0; k < b->stages && k < 2; ++k) {
        fresh |= b->stage[k].state == 0;
        ok[k] = rdna_translate_stage(b, k, msg[k], sizeof msg[k]);
    }
    const bool both = b->stages >= 2 && ok[0] && ok[1];
    if (both)
        stats::add(stats::kGraphicsTranslatable);
    if (fresh) {
        Line l;
        l.str(final ? "d3d12_xs.dll: graphics pipeline bound" : "d3d12_xs.dll: ISA graphics pipeline bound")
            .kv(final ? "final" : "isa", reinterpret_cast<uint64_t>(f))
            .kv("stages", b->stages)
            .kv("ps_code", b->code_hash[0])
            .str(ok[0] ? " ps=translated" : " ps=NOT translated: ")
            .str(ok[0] ? "" : msg[0])
            .kv("vs_code", b->stages > 1 ? b->code_hash[1] : 0)
            .str(ok[1] ? " vs=translated" : " vs=NOT translated: ")
            .str(ok[1] ? "" : msg[1]);
        if (ok[0])
            l.kv("ps_colors", b->stage[0].colors)
                .kv("ps_smooth", b->stage[0].smooth)
                .kv("ps_flat", b->stage[0].flat)
                .kv("ps_textures", b->stage[0].texture_count);
        if (ok[1])
            l.kv("vs_params", b->stage[1].params);
        l.kv("caller", reinterpret_cast<uint64_t>(caller)).emit();
    }
}

bool evaluate_descriptor(const ExprNode* nodes, uint32_t node_count, const int32_t* roots,
                         uint32_t root_count, const uint32_t* user, uint32_t user_count,
                         ReadDwordFn read, void* context, uint32_t* out) {
    const Xshader* x = xshader();
    return x != nullptr && x->evaluate != nullptr && nodes != nullptr &&
           x->evaluate(nodes, node_count, roots, root_count, user, user_count, read, context, out) == 0;
}
bool describe_texture(const uint32_t* t_sharp, TextureView* out, char* message, uint32_t bytes) {
    const Xshader* x = xshader();
    return x != nullptr && x->describe_texture != nullptr &&
           x->describe_texture(t_sharp, out, message, bytes) == 0;
}
bool describe_texture_view(const uint32_t* t_sharp, TextureView* out, char* message, uint32_t bytes) {
    static_assert(sizeof(TextureView) == 64); // xsh_texture_view, ABI 13 (tests/contract/xsh_abi)
    const Xshader* x = xshader();
    return x != nullptr && x->describe_texture_sized != nullptr && x->abi_version() >= 13 &&
           x->describe_texture_sized(t_sharp, out, sizeof *out, message, bytes) == 0;
}
bool describe_sampler(const uint32_t* s_sharp, SamplerState* out, char* message, uint32_t bytes) {
    const Xshader* x = xshader();
    return x != nullptr && x->describe_sampler != nullptr &&
           x->describe_sampler(s_sharp, out, message, bytes) == 0;
}

bool set_pipeline_depth(void* pipeline, const DepthState& depth) {
    auto* f = static_cast<FinalPipeline*>(pipeline);
    if (f == nullptr || f->header.magic != rt::com::kObjectMagic || f->header.vtable != g_vt_final_pipeline)
        return false;
    f->depth = depth;
    for (auto& cached : f->gpu_cache) { // rebuilt with the new state at the next draw
        graphics_release_pipeline(cached);
        cached = nullptr;
    }
    return true;
}
bool blend_from_d3d12(const uint32_t* d, BlendState* out) {
    // D3D12_BLEND_DESC: AlphaToCoverageEnable, IndependentBlendEnable, then per render target
    // {BlendEnable, LogicOpEnable, SrcBlend, DestBlend, BlendOp, SrcBlendAlpha, DestBlendAlpha,
    // BlendOpAlpha, LogicOp, UINT8 RenderTargetWriteMask}. One render target is supported.
    const uint32_t* t = d + 2;
    if (d[0] != 0 || t[1] != 0) // alpha to coverage, logic op
        return false;
    // D3D12_BLEND 1..15 -> VkBlendFactor; ~0: dual-source or unassigned.
    constexpr uint32_t kFactor[16] = {~0u, 0, 1, 2, 3, 6, 7, 8, 9, 4, 5, 14, ~0u, ~0u, 10, 11};
    auto factor = [&](uint32_t v) {
        return v < 16 ? kFactor[v] : ~0u;
    };
    BlendState s{};
    s.write_mask = t[9] & 0xf; // D3D and Vulkan use R=1 G=2 B=4 A=8
    s.enable = t[0] != 0 ? 1 : 0;
    if (s.enable) {
        s.src = factor(t[2]);
        s.dst = factor(t[3]);
        s.src_alpha = factor(t[5]);
        s.dst_alpha = factor(t[6]);
        if (s.src == ~0u || s.dst == ~0u || s.src_alpha == ~0u || s.dst_alpha == ~0u || t[4] < 1 ||
            t[4] > 5 || t[7] < 1 || t[7] > 5)
            return false;
        s.op = t[4] - 1; // D3D12_BLEND_OP ADD..MAX -> VkBlendOp
        s.alpha_op = t[7] - 1;
    }
    *out = s;
    return true;
}

namespace {
const char* pipeline_state_apply(const uint32_t* w, PipelineState& s) {
    switch (w[0]) {
    case 2: // D3D12_BLEND_DESC
        if (!blend_from_d3d12(w + 1, &s.blend))
            return "blend state not supported";
        break;
    case 1: { // D3D12_RASTERIZER_DESC: FillMode, CullMode, FrontCounterClockwise, DepthBias,
              // DepthBiasClamp, SlopeScaledDepthBias, DepthClipEnable, MultisampleEnable,
              // AntialiasedLineEnable, ForcedSampleCount, ConservativeRaster
        if (w[1] != 3)
            return "rasterizer fill mode other than solid";
        if (w[2] < 1 || w[2] > 3)
            return "rasterizer cull mode out of range";
        if (w[4] != 0 || w[5] != 0 || w[6] != 0)
            return "rasterizer depth bias not supported";
        if (w[7] != 1)
            return "rasterizer depth clip disabled (depth clamp) not supported";
        if (w[10] != 0 || w[11] != 0)
            return "rasterizer forced sample count / conservative rasterization not supported";
        // D3D12_CULL_MODE NONE 1, FRONT 2, BACK 3 -> VK_CULL_MODE_NONE 0, FRONT 1, BACK 2. The
        // viewport is y-flipped (negative height), so the D3D winding maps directly.
        s.cull_mode = w[2] - 1;
        s.front_face = w[3] != 0 ? 0 /* VK_FRONT_FACE_COUNTER_CLOCKWISE */ : 1 /* CLOCKWISE */;
        break;
    }
    case 0: // D3D12_DEPTH_STENCIL_DESC: DepthEnable, DepthWriteMask, DepthFunc, StencilEnable, ...
        if (w[1] > 1 || w[2] > 1 || w[3] < 1 || w[3] > 8)
            return "depth-stencil state out of range";
        if (w[4] != 0)
            return "stencil test not supported";
        s.depth = DepthState{1, w[1], w[2], w[3] - 1};
        break;
    default:
        return "unknown pipeline state block tag";
    }
    return nullptr;
}
} // namespace

const char* pipeline_state_from_blocks(const uint32_t* w, uint32_t count, PipelineState* out) {
    PipelineState s{};
    s.blend.write_mask = 0xf; // D3D12 defaults for what no block describes: no blending, all
    s.cull_mode = 0;          // channels written (culling: none, as before the rasterizer state
    s.front_face = 0;         // was read), no depth test
    if (count == 0 || count > kFinalStateBlocks)
        return "pipeline state block count out of range";
    for (uint32_t k = 0; k < count; ++k)
        if (const char* why = pipeline_state_apply(w + k * kFinalStateBlockDwords, s))
            return why;
    *out = s;
    return nullptr;
}

const char* pipeline_state_from_block(const uint32_t* w, PipelineState* out) {
    return pipeline_state_from_blocks(w, 1, out);
}

// The 0x41 records of a graphics stage's metadata blob ("isa-meta", the blob after the stage's
// code). Layout observed on the title's graphics pipelines (shader dump corpus): dword 0 = 2,
// dword 1 = the blob size - 12, dwords 2-3 unknown, then records of 8 dwords from dword 4 up to
// the 0x43 record; tag 0x41 is {0x41, kind, dword offset in the table, register, space,
// param << 16 | sgpr << 8 | dwords, ~0, 0} as in compute blobs. Checked against draws: the
// pipelines whose constant buffer V# was verified as the table's first four dwords carry
// {0x302, offset 0, param 0, sgpr 8}; the UI's textured color-transform pipelines put a T#
// first ({0x300, offset 0, 8 dwords} in the PS) and their VS's CBV record says offset 8. Kind 0x2
// {param 1, sgpr 9} is that PS's sampler index (a root constant: param 1 holds root constants
// in those draws). Records of other kinds are skipped (not used here); any record out of the
// observed ranges makes the blob unusable. Evidence: derived findings, not this repository.
static bool parse_graphics_records(const uint8_t* blob, uint64_t bytes, GfxRecord* out, uint32_t* count) {
    *count = 0;
    if (blob == nullptr || bytes < 16 || (bytes & 3) != 0)
        return false;
    const auto* w = reinterpret_cast<const uint32_t*>(blob);
    const uint64_t n = bytes / 4;
    if (w[0] != 2 || uint64_t{w[1]} + 12 != bytes)
        return false;
    for (uint64_t i = 4; i + 8 <= n; i += 8) {
        if (w[i] == 0x43)
            return true;
        if (w[i] != 0x41)
            continue;
        const uint32_t kind = w[i + 1], dwords = w[i + 5] & 0xff, sgpr = (w[i + 5] >> 8) & 0xff,
                       param = (w[i + 5] >> 16) & 0xff;
        if (kind != 0x2 && kind != 0x300 && kind != 0x302 && kind != 0x303)
            continue;
        if ((w[i + 5] >> 24) != 0 || sgpr >= 16 || param >= 16 || w[i + 2] > 0x10000 ||
            (kind != 0x2 && dwords != 4 && dwords != 8) || *count == kGfxMaxRecords)
            return false;
        out[(*count)++] = GfxRecord{kind, w[i + 2], param, sgpr, dwords};
    }
    return false; // no 0x43 end record
}

bool final_pipeline_stages(const void* pso, FinalStages* out) {
    if (!is_final_graphics_pipeline(pso))
        return false;
    IsaPipeline* b;
    void** cache;
    const auto* any = static_cast<const FinalPipeline*>(pso);
    if (any->header.vtable == g_vt_final_pipeline) { // the title's final pipeline: its base + state
        b = const_cast<FinalPipeline*>(any)->base;
        cache = const_cast<FinalPipeline*>(any)->gpu_cache;
    } else { // an ISA graphics pipeline bound directly (no state block)
        b = const_cast<IsaPipeline*>(static_cast<const IsaPipeline*>(pso));
        cache = b->gpu_cache;
    }
    char msg[2][160] = {};
    if (b->stages < 2 || !rdna_translate_stage(b, 0, msg[0], sizeof msg[0]) ||
        !rdna_translate_stage(b, 1, msg[1], sizeof msg[1])) {
        static constinit uint64_t refused = 0;
        if (rt::should_log(rt::bump(&refused), 8))
            // The translator's text is only returned by the first attempt of a stage (often made
            // elsewhere): the code hashes find it in the D3D12XS_RDNA_PROBE=1 log.
            Line()
                .str("d3d12_xs.dll: final pipeline not executable: a stage did not translate")
                .kv("ps_code", b->code_hash[0])
                .kv("ps_state", b->stage[0].state)
                .kv("vs_code", b->stages > 1 ? b->code_hash[1] : 0)
                .kv("vs_state", b->stages > 1 ? b->stage[1].state : 0)
                .str(" ps: ").str(msg[0]).str(" vs: ").str(msg[1])
                .emit();
        return false;
    }
    out->ps = b->stage[0].words;
    out->ps_bytes = b->stage[0].word_count * 4;
    out->ps_textures = b->stage[0].texture_count;
    out->ps_texture_refs = b->stage[0].textures;
    out->ps_texture_dims = b->stage[0].texture_dims;
    out->ps_nodes = b->stage[0].nodes;
    out->ps_node_count = b->stage[0].node_count;
    out->ps_smooth = b->stage[0].smooth;
    out->ps_flat = b->stage[0].flat;
    out->ps_user_reads = b->stage[0].user_sgpr_reads;
    out->vs_user_reads = b->stage[1].user_sgpr_reads;
    out->vs = b->stage[1].words;
    out->vs_bytes = b->stage[1].word_count * 4;
    out->vs_params = b->stage[1].params;
    out->cache = cache;
    // Metadata of stage k: the blob after its code (a, b, then {code, meta} per stage).
    out->records_ok = true;
    for (uint32_t k = 0; k < 2; ++k)
        out->records_ok &= parse_graphics_records(b->blob[3 + 2 * k], b->bytes[3 + 2 * k],
                                                  out->records[k], &out->record_count[k]);
    // A final pipeline's state block is one dword followed by a D3D12_BLEND_DESC (see the slot 55
    // comment); an ISA pipeline bound directly has no state: no blending, all channels written.
    out->depth = DepthState{};
    out->cull_mode = 0;
    out->front_face = 0;
    out->state_refusal = nullptr;
    if (any->header.vtable == g_vt_final_pipeline) {
        PipelineState ps{};
        const auto* w = reinterpret_cast<const uint32_t*>(any->state);
        out->state_refusal = pipeline_state_from_blocks(w, any->count, &ps);
        out->blend_ok = out->state_refusal == nullptr;
        out->blend = ps.blend;
        out->cull_mode = ps.cull_mode;
        out->front_face = ps.front_face;
        // XRuntimeSetPipelineDepthState (tests) takes precedence over the block.
        out->depth = any->depth.set ? any->depth : ps.depth;
        static constinit uint64_t shown = 0;
        if (!out->blend_ok && rt::should_log(rt::bump(&shown), 8)) {
            Line ln;
            ln.str("d3d12_xs.dll: pipeline state refused (").str(out->state_refusal).str("), dwords 0..15:");
            for (unsigned i = 0; i < 16; ++i)
                ln.str(" ").hex_digits(w[i], 8);
            ln.emit();
        }
    } else {
        out->blend = BlendState{};
        out->blend.write_mask = 0xf;
        out->blend_ok = true;
    }
    return true;
}

// True for the title's final graphics pipeline (slot 55) and for an ISA graphics pipeline (slot
// 57) bound directly; both carry translatable RDNA2 stages.
bool is_final_graphics_pipeline(const void* pso) {
    const auto* f = static_cast<const FinalPipeline*>(pso);
    if (f == nullptr || f->header.magic != rt::com::kObjectMagic)
        return false;
    if (f->header.vtable == g_vt_final_pipeline)
        return true;
    const auto* i = static_cast<const IsaPipeline*>(pso);
    return i->header.vtable == g_vt_isa_pipeline && i->graphics;
}

uint64_t dump_blob(const char* kind, const void* data, uint64_t bytes) {
    const auto* p = static_cast<const uint8_t*>(data);
    const uint64_t hash = fnv1a64(p, bytes);
    dump_shader(kind, p, bytes, hash);
    return hash;
}

HRESULT create_pipeline_from_stream(const void* desc_in, const void* riid, void** out, void* caller) {
    const HRESULT graphics=create_graphics_stream(desc_in,riid,out);
    if(graphics!=static_cast<HRESULT>(0x80004001)) return graphics;
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (riid == nullptr || !rt::same(riid, kPipelineIid)) {
        Line().str("d3d12_xs.dll: pipeline stream riid=").guid(riid).str(" unknown").emit();
        rt::stub("d3d12_xs.dll", "ID3D12Device(x)::slot 86 (unknown riid)", caller,
                 reinterpret_cast<uint64_t>(desc_in), 0, 0, 0);
    }
    struct StreamDesc {
        uint64_t bytes;
        const uint8_t* stream;
    };
    if (desc_in == nullptr)
        return kInvalidArg;
    const auto& d = *static_cast<const StreamDesc*>(desc_in);
    if (d.stream == nullptr || d.bytes == 0 || d.bytes > (1u << 20))
        return kInvalidArg;
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    const bool log = rt::should_log(n, 32);
    auto* p = static_cast<StreamPipeline*>(
        HeapAlloc(GetProcessHeap(), 0x8 /* zero */, sizeof(StreamPipeline) + d.bytes));
    if (p == nullptr)
        return kOutOfMemory;
    p->refs = 1;
    p->stream = reinterpret_cast<uint8_t*>(p + 1);
    p->stream_bytes = d.bytes;
    __builtin_memcpy(p->stream, d.stream, d.bytes);
    Line l;
    if (log)
        l.str("d3d12_xs.dll: pipeline stream #")
            .dec(n)
            .kv("bytes", d.bytes)
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .str(" subobjects=");
    for (uint64_t at = 0; at < d.bytes;) {
        uint32_t type = 0;
        __builtin_memcpy(&type, d.stream + at, 4);
        const SubobjectInfo* info = type < kSubobjectTypes ? &kSubobjects[type] : nullptr;
        if (info == nullptr || info->name == nullptr) {
            if (log)
                l.emit();
            Line()
                .str("d3d12_xs.dll: pipeline stream: unknown subobject type")
                .kv("type", type)
                .kv("offset", at)
                .kv("bytes", d.bytes)
                .emit();
            stream_pipeline_release(p);
            rt::stub("d3d12_xs.dll", "ID3D12Device(x)::slot 86 (subobject type)", caller, type, at,
                     d.bytes, 0);
        }
        const uint64_t data = align_up(at + 4, info->align);
        if (data + info->size > d.bytes) {
            if (log)
                l.emit();
            Line()
                .str("d3d12_xs.dll: pipeline stream: subobject past the end")
                .kv("type", type)
                .kv("offset", at)
                .emit();
            stream_pipeline_release(p);
            return kInvalidArg;
        }
        if (log)
            l.str(at == 0 ? "" : ",").str(info->name);
        if (type == 0) {
            void* root = nullptr;
            __builtin_memcpy(&root, d.stream + data, 8);
            if (root && !root_signature_layout(root)) {
                stream_pipeline_release(p);
                return kInvalidArg;
            }
            p->root_signature = root;
            if (root) {
                using AddRef = uint32_t (*)(Object*);
                auto* owner = static_cast<Object*>(root);
                reinterpret_cast<AddRef>(owner->vtable[1])(owner);
            }
        }
        if (info->stage != nullptr) {
            const uint8_t* code = nullptr;
            uint64_t bytes = 0;
            __builtin_memcpy(&code, d.stream + data, 8);
            __builtin_memcpy(&bytes, d.stream + data + 8, 8);
            if (code != nullptr && bytes != 0 && bytes <= (256u << 20) &&
                p->stage_count < kMaxStages) {
                auto& st = p->stages[p->stage_count++];
                st.type = type;
                st.bytes = bytes;
                st.hash = fnv1a64(code, bytes);
                st.bytecode = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), 0, bytes));
                if (!st.bytecode) {
                    stream_pipeline_release(p);
                    return kOutOfMemory;
                }
                __builtin_memcpy(st.bytecode, code, bytes);
                dump_shader(info->stage, code, bytes, st.hash);
                st.spirv = translate_shader(code, bytes, st.hash);
            }
        }
        at = align_up(data + info->size, 8);
    }
    if (log)
        l.kv("shaders", p->stage_count).emit();
    static constinit uint32_t once = 0;
    init_vtable_once(g_vt_stream_pipeline, &once, [](void**) {
        g_vt_stream_pipeline[1] = reinterpret_cast<void*>(&stream_pipeline_add_ref);
        g_vt_stream_pipeline[2] = reinterpret_cast<void*>(&stream_pipeline_release);
        g_vt_stream_pipeline[6] = reinterpret_cast<void*>(&object_set_name);
        g_vt_stream_pipeline[7] = reinterpret_cast<void*>(&pipeline_get_device);
    });
    p->header = Object{g_vt_stream_pipeline, "d3d12_xs.dll", "ID3D12PipelineState(stream)", &kPipelineIid};
    p->refs = 1;
    *out = p;
    return kOk;
}

// Diagnostics: the code hash of stage k when `pso` is an ISA pipeline (0 otherwise).
uint64_t isa_pipeline_code_hash(const void* pso, uint32_t k) {
    const auto* p = static_cast<const IsaPipeline*>(pso);
    if (p == nullptr || p->header.magic != rt::com::kObjectMagic || p->header.vtable != g_vt_isa_pipeline ||
        k >= p->stages)
        return 0;
    return p->code_hash[k];
}

namespace {
// The device runs the translator's model: one 32-wide subgroup per wave (translate.hpp), with
// ballot and shuffle in compute. Queried once through vkGetPhysicalDeviceProperties2.
bool subgroups_fit() {
    static constinit int state = 0; // 0 unknown, 1 yes, 2 no
    if (state != 0)
        return state == 1;
    const auto& b = vkb::get();
    auto props2 = b.get_instance_proc != nullptr
                      ? reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                            b.get_instance_proc(b.instance, "vkGetPhysicalDeviceProperties2"))
                      : nullptr;
    VkPhysicalDeviceSubgroupProperties sub{};
    sub.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p{};
    p.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p.pNext = &sub;
    if (props2 != nullptr && b.physical != VK_NULL_HANDLE)
        props2(b.physical, &p);
    const VkSubgroupFeatureFlags need = VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
    const bool ok = sub.subgroupSize == 32 && (sub.supportedOperations & need) == need &&
                    (sub.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0;
    Line().str("d3d12_xs.dll: RDNA compute: device subgroups").kv("size", sub.subgroupSize)
        .kv("operations", sub.supportedOperations).str(ok ? " (usable)" : " (NOT usable: compute ISA dispatch refused)").emit();
    state = ok ? 1 : 2;
    return ok;
}

// One pipeline layout for every ISA compute stage: the user SGPRs s0..s31 as push words 0..31
// (translate.hpp: s[0 .. user_sgprs) from push constants at push_offset 0); no descriptor sets
// (image_sample is not bound on this path yet).
VkPipelineLayout isa_compute_layout() {
    static constinit VkPipelineLayout layout = VK_NULL_HANDLE;
    if (layout != VK_NULL_HANDLE)
        return layout;
    const auto& b = vkb::get();
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, kIsaComputePushBytes};
    VkPipelineLayoutCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    ci.pushConstantRangeCount = 1;
    ci.pPushConstantRanges = &push;
    if (b.max_push_constants < kIsaComputePushBytes ||
        b.create_pipeline_layout(b.device, &ci, nullptr, &layout) != VK_SUCCESS)
        layout = VK_NULL_HANDLE;
    return layout;
}

// The descriptor-table records of a compute stage's metadata blob ("isa-meta", the second blob
// of the stage). Layout, observed on the title's compute pipelines (boot s15-cs: the dispatched
// programs 311b9e5f, 69d96b2f, 653c7925 and the RAI-14 census of all 2680): dword 0 0x403,
// dword 1 the blob size - 0x14, then from dword 6 records of 8 dwords; tag 0x41 is
// {0x41, kind, dword offset in the table, register, space, param << 16 | sgpr << 8 | dwords,
// ~0, 0} with kind 0x300 SRV, 0x302 CBV, 0x303 UAV (311b9e5f: four records with param 1, sgpr 5:
// its table pointer is s5, and its s_load offsets are these offsets * 4, sizes 8 for T#s, 4 for
// V#s). Over the corpus, the table records carry (param, sgpr) = (0, 4), (1, 5) or (2, 6):
// sgpr = 4 + param, read here as "root parameter `param` lands in user SGPR 4 + param"
// (HYPOTHESIS: consistent with every record seen, and with 311b9e5f's dispatches setting root
// parameters 0 and 1 as tables). Other kinds (0x401, 0x2, 0x100: samplers / constants, not
// decoded) or another relation make the blob unusable here; tags 0x42 / 0x43 are not used.
uint32_t parse_table_records(const uint8_t* blob, uint64_t bytes, IsaTableRecord* out, uint32_t max,
                             bool* ok) {
    *ok = false;
    if (blob == nullptr || bytes < 24 || (bytes & 3) != 0)
        return 0;
    const auto* w = reinterpret_cast<const uint32_t*>(blob);
    const uint64_t n = bytes / 4;
    if (w[0] != 0x403 || uint64_t{w[1]} + 0x14 != bytes)
        return 0;
    uint32_t count = 0;
    for (uint64_t i = 6; i + 8 <= n; i += 8) {
        if (w[i] == 0x43)
            break;
        if (w[i] != 0x41)
            continue;
        const uint32_t kind = w[i + 1], size = w[i + 5] & 0xff, sgpr = (w[i + 5] >> 8) & 0xff,
                       param = (w[i + 5] >> 16) & 0xff;
        if ((kind != 0x300 && kind != 0x302 && kind != 0x303) || (w[i + 5] >> 24) != 0 ||
            sgpr != 4 + param || sgpr >= 32 || (size != 4 && size != 8) || count == max)
            return 0;
        out[count++] = IsaTableRecord{kind, w[i + 2], size, param, sgpr};
    }
    *ok = true;
    return count;
}
} // namespace

bool isa_compute_prepare(const void* pso, IsaCompute* out, const char** refusal, char* message,
                         uint32_t message_bytes) {
    auto* p = const_cast<IsaPipeline*>(static_cast<const IsaPipeline*>(pso));
    if (p == nullptr || p->header.magic != rt::com::kObjectMagic || p->header.vtable != g_vt_isa_pipeline ||
        p->graphics || p->stages != 1) {
        *refusal = "not an ISA compute pipeline";
        return false;
    }
    static constinit void* lock = nullptr;
    AcquireSRWLockExclusive(&lock);
    copy_message(message, message_bytes, "");
    if (p->compute_state == 0) {
        const char* why = nullptr;
        char msg[160] = {};
        xsh_rdna_compute_regs regs{};
        const bool decoded = xsh_rdna_decode_compute_regs(p->blob[0], p->bytes[0], &regs) != 0;
        bool records_ok = false;
        IsaTableRecord records[kIsaMaxTableRecords];
        p->compute_state = 2;
        if (!rdna_translate_stage(p, 0, msg, sizeof msg))
            why = "compute stage did not translate";
        else if (!decoded)
            why = "compute register blob a is not of the observed layout";
        else if (p->stage[0].texture_count != 0)
            why = "compute stage samples textures (image_sample): not bound on this path yet";
        else if (parse_table_records(p->blob[3], p->bytes[3], records, kIsaMaxTableRecords, &records_ok),
                 !records_ok)
            why = "compute metadata blob is not of the observed layout";
        else if (!subgroups_fit())
            why = "device subgroups are not 32 wide with ballot and shuffle";
        else if (regs.lds_bytes > vkb::get().limits.maxComputeSharedMemorySize)
            why = "workgroup LDS exceeds the device's shared memory";
        else if ((regs.threads[0] * regs.threads[1] * regs.threads[2] + regs.wave_size - 1) / regs.wave_size * 32 >
                 vkb::get().limits.maxComputeWorkGroupInvocations)
            why = "workgroup exceeds the device's invocations";
        else if (isa_compute_layout() == VK_NULL_HANDLE)
            why = "compute pipeline layout could not be created";
        if (why == nullptr) {
            const auto& b = vkb::get();
            VkShaderModuleCreateInfo smci{};
            smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            smci.codeSize = p->stage[0].word_count * 4;
            smci.pCode = p->stage[0].words;
            VkShaderModule module = VK_NULL_HANDLE;
            // Guest addresses are only meaningful through the VA table (SpecId 100; its default 0
            // would take them as device addresses).
            const uint64_t table = va_table_device_address();
            VkResult vr = table != 0 ? b.create_shader_module(b.device, &smci, nullptr, &module)
                                     : VK_ERROR_FEATURE_NOT_PRESENT;
            if (vr == VK_SUCCESS) {
                const VkSpecializationMapEntry entry{kVaTableSpecId, 0, 8};
                VkSpecializationInfo spec{1, &entry, 8, &table};
                VkComputePipelineCreateInfo ci{};
                ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
                ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                ci.stage.module = module;
                ci.stage.pName = "main";
                ci.stage.pSpecializationInfo = &spec;
                ci.layout = isa_compute_layout();
                vr = b.create_compute_pipelines(b.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p->compute_vk);
                b.destroy_shader_module(b.device, module, nullptr);
            }
            if (vr != VK_SUCCESS) {
                p->compute_vk = VK_NULL_HANDLE;
                why = table == 0 ? "no VA table (guest addresses cannot be translated)"
                                 : "compute VkPipeline creation failed";
            }
            Line().str(vr == VK_SUCCESS ? "d3d12_xs.dll: RDNA compute VkPipeline built"
                                        : "d3d12_xs.dll: RDNA compute VkPipeline FAILED")
                .kv("code_hash", p->code_hash[0]).kv("VkResult", static_cast<uint32_t>(vr))
                .kv("wave", regs.wave_size).kv("threads_x", regs.threads[0]).kv("threads_y", regs.threads[1])
                .kv("threads_z", regs.threads[2]).kv("lds_bytes", regs.lds_bytes)
                .kv("user_sgprs", regs.user_sgprs).kv("user_reads", p->stage[0].user_sgpr_reads).emit();
        } else {
            Line().str("d3d12_xs.dll: RDNA compute stage refused: ").str(why)
                .kv("code_hash", p->code_hash[0]).str(msg[0] != 0 ? " message=" : "").str(msg).emit();
        }
        copy_message(message, message_bytes, msg);
        if (why == nullptr) {
            p->compute_state = 1;
            stats::add(stats::kComputePipelines);
        }
        p->compute_refusal = why;
    }
    const bool ok = p->compute_state == 1;
    if (ok) {
        xsh_rdna_compute_regs regs{};
        xsh_rdna_decode_compute_regs(p->blob[0], p->bytes[0], &regs);
        bool records_ok = false;
        out->pipeline = p->compute_vk;
        out->layout = isa_compute_layout();
        out->user_sgprs = regs.user_sgprs;
        out->user_sgpr_reads = p->stage[0].user_sgpr_reads;
        out->code_hash = p->code_hash[0];
        out->record_count =
            parse_table_records(p->blob[3], p->bytes[3], out->records, kIsaMaxTableRecords, &records_ok);
    } else {
        *refusal = p->compute_refusal;
    }
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

// Diagnostics: the RDNA2 code of stage k (0 pixel, 1 vertex) of a final graphics pipeline.
bool final_pipeline_isa(const void* pso, uint32_t k, const uint8_t** code, uint64_t* bytes, uint64_t* hash) {
    if (!is_final_graphics_pipeline(pso))
        return false;
    const auto* any = static_cast<const FinalPipeline*>(pso);
    const IsaPipeline* b = any->header.vtable == g_vt_final_pipeline ? any->base
                                                                     : static_cast<const IsaPipeline*>(pso);
    if (b == nullptr || k >= b->stages)
        return false;
    *code = b->blob[2 + 2 * k];
    *bytes = b->bytes[2 + 2 * k];
    *hash = b->code_hash[k];
    return true;
}

} // namespace d3d

// Layer-owned bridge: attaches a public D3D12_DEPTH_STENCIL_DESC to a final graphics pipeline. The
// console's own depth state is not located in the title's pipeline data, so title pipelines have
// none and their depth-stencil views are ignored (counted). Stencil is not supported.
extern "C" int32_t XRuntimeSetPipelineDepthState(void* pipeline, const uint32_t* desc) {
    // {DepthEnable, DepthWriteMask (0 zero, 1 all), DepthFunc (D3D12_COMPARISON_FUNC 1..8),
    //  StencilEnable, ...}
    if (desc == nullptr || desc[0] > 1 || desc[1] > 1 || desc[2] < 1 || desc[2] > 8 || desc[3] != 0)
        return static_cast<int32_t>(0x80070057);
    return d3d::set_pipeline_depth(pipeline, d3d::DepthState{1, desc[0], desc[1], desc[2] - 1}) ? 0
               : static_cast<int32_t>(0x80070057);
}
