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

#include "objects.hpp"
#include "stats.hpp"

extern "C" {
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
struct Xshader {
    uint32_t (*abi_version)();
    XshResult* (*translate)(const void*, uint64_t);
    void (*release)(XshResult*);
};

// Loaded once; null when xshader.dll is absent or of another ABI version.
const Xshader* xshader() {
    static constinit Xshader api{};
    static constinit int state = 0; // 0 unknown, 1 loaded, 2 absent
    if (state == 0) {
        void* dll = LoadLibraryA("xshader.dll");
        if (dll != nullptr) {
            api.abi_version = reinterpret_cast<uint32_t (*)()>(GetProcAddress(dll, "xsh_abi_version"));
            api.translate =
                reinterpret_cast<XshResult* (*)(const void*, uint64_t)>(GetProcAddress(dll, "xsh_translate"));
            api.release = reinterpret_cast<void (*)(XshResult*)>(GetProcAddress(dll, "xsh_result_free"));
        }
        const bool ok = api.abi_version && api.translate && api.release && api.abi_version() == 1;
        state = ok ? 1 : 2;
        Line()
            .str("d3d12_xs.dll: shader translator ")
            .str(ok ? "xshader.dll (ABI 1) loaded" : "unavailable (xshader.dll missing or other ABI): shaders not translated")
            .emit();
    }
    return state == 1 ? &api : nullptr;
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
};

Translation translate_shader(const uint8_t* code, uint64_t bytes, uint64_t hash) {
    Translation t{~0u, nullptr, 0};
    const Xshader* x = xshader();
    if (x == nullptr)
        return t;
    int64_t t0 = 0, t1 = 0, freq = 1;
    QueryPerformanceCounter(&t0);
    XshResult* r = x->translate(code, bytes);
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
uint32_t pipeline_release(Pipeline* p) {
    const uint32_t left = __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        if (p->spirv.words != nullptr)
            HeapFree(GetProcessHeap(), 0, p->spirv.words);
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
    const rt::DWORD n = GetEnvironmentVariableA("D3D12XS_SHADER_DUMP", dir, sizeof dir);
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
    if (g_vt_pipeline[0] == nullptr) {
        init_vtable(g_vt_pipeline);
        g_vt_pipeline[1] = reinterpret_cast<void*>(&pipeline_add_ref);
        g_vt_pipeline[2] = reinterpret_cast<void*>(&pipeline_release);
        g_vt_pipeline[6] = reinterpret_cast<void*>(&object_set_name);
        g_vt_pipeline[7] = reinterpret_cast<void*>(&pipeline_get_device);
    }
    *p = Pipeline{{g_vt_pipeline, "d3d12_xs.dll", "ID3D12PipelineState(compute)", &kPipelineIid},
                  1,
                  d,
                  hash,
                  reinterpret_cast<uint8_t*>(p + 1),
                  Translation{~0u, nullptr, 0}};
    __builtin_memcpy(p->bytecode, code, d.cs_bytes);
    p->desc.cs = p->bytecode;
    p->desc.cached = nullptr;
    p->desc.cached_bytes = 0;
    p->spirv = translate_shader(p->bytecode, d.cs_bytes, hash);
    *out = p;
    return kOk;
}

} // namespace d3d
