// Public pipeline-state stream subset at console device slot 86. No opaque slot-57 ISA
// metadata is guessed. DXIL stage/resource semantics are checked by xshader ABI 4.
#include <rt/diag.hpp>
#include <rt/guid.hpp>
#include <rt/spirv_stage.hpp>

#include "../../../shader/include/shader/shader_c.h"
#include "../include/xruntime_graphics.h"
#include "objects.hpp"
extern "C" {
__declspec(dllimport) void* LoadLibraryA(const char*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
}
namespace d3d {
namespace {
using namespace rt::com;
constexpr HRESULT unsupported = static_cast<HRESULT>(0x80004005);
constexpr HRESULT not_graphics = static_cast<HRESULT>(0x80004001);
HRESULT refuse(const char* why) {
    rt::Line().str("d3d12_xs.dll: graphics stream refused: ").str(why).emit();
    return unsupported;
}
struct Translator {
    uint32_t (*abi)();
    xsh_result* (*translate)(const void*, size_t, const xsh_options*, uint32_t);
    void (*release)(xsh_result*);
    uint32_t (*stage)(const xsh_result*);
};
const Translator* translator() {
    static constinit Translator t{};
    static constinit void* lock = nullptr;
    static constinit uint32_t state = 0;
    AcquireSRWLockExclusive(&lock);
    if (!state) {
        void* lib = LoadLibraryA("xshader.dll");
        if (lib) {
            t.abi = reinterpret_cast<decltype(t.abi)>(GetProcAddress(lib, "xsh_abi_version"));
            t.translate = reinterpret_cast<decltype(t.translate)>(
                GetProcAddress(lib, "xsh_translate_graphics"));
            t.release =
                reinterpret_cast<decltype(t.release)>(GetProcAddress(lib, "xsh_result_free"));
            t.stage = reinterpret_cast<decltype(t.stage)>(GetProcAddress(lib, "xsh_result_stage"));
        }
        state = t.abi && t.abi() >= 4 && t.translate && t.release && t.stage ? 1 : 2;
    }
    const auto* result = state == 1 ? &t : nullptr;
    ReleaseSRWLockExclusive(&lock);
    return result;
}
struct Result {
    const Translator* api;
    xsh_result* p;
    ~Result() {
        if (p)
            api->release(p);
    }
};
uint32_t u32(const void* p, uint32_t byte) {
    uint32_t v;
    __builtin_memcpy(&v, static_cast<const uint8_t*>(p) + byte, 4);
    return v;
}
uint32_t blend_factor(uint32_t f) {
    constexpr uint32_t map[] = {~0u, 0, 1, 2, 3, 6, 7, 8, 9, 4, 5};
    return f < 11 ? map[f] : ~0u;
}
bool same(const char* a, const char* b) {
    if (!a || !b)
        return false;
    while (*a && *b) {
        char x = *a++, y = *b++;
        if (x >= 'a' && x <= 'z')
            x -= 32;
        if (y >= 'a' && y <= 'z')
            y -= 32;
        if (x != y)
            return false;
    }
    return *a == *b;
}
} // namespace
HRESULT create_graphics_stream(const void* input, const void* iid, void** out) {
    if (!out)
        return kPointer;
    *out = nullptr;
    if (!input || !iid || !rt::same(iid, rt::guid("765a30f3-f624-4c6f-a828-ace948622445")))
        return kInvalidArg;
    struct Desc {
        uint64_t size;
        const uint8_t* data;
    };
    const auto& stream = *static_cast<const Desc*>(input);
    if (!stream.data || (reinterpret_cast<uint64_t>(stream.data) & 7) || !stream.size ||
        stream.size > (1u << 20))
        return kInvalidArg;
    constexpr uint32_t sizes[] = {8, 16, 16, 16, 16, 16, 16, 32, 328, 4, 44, 52, 16, 4,
                                  4, 36, 4,  8,  4,  16, 4,  56, 24,  0, 16, 16, 60, 44};
    const uint8_t* sub[28]{};
    uint32_t seen = 0;
    for (uint64_t at = 0; at < stream.size;) {
        if (stream.size - at < 4)
            return kInvalidArg;
        const uint32_t type = u32(stream.data, at);
        if (type >= 28 || !sizes[type] || (seen & (1u << type)))
            return refuse("unknown or duplicate stream subobject");
        seen |= 1u << type;
        const uint32_t alignment =
            (type <= 7 || type == 12 || type == 19 || type == 22 || type == 24 || type == 25) ? 8
                                                                                              : 4;
        const uint64_t data = (at + 4 + alignment - 1) & ~uint64_t(alignment - 1);
        if (data > stream.size || sizes[type] > stream.size - data)
            return kInvalidArg;
        sub[type] = stream.data + data;
        at = (data + sizes[type] + 7) & ~uint64_t(7);
        if (at > stream.size)
            return kInvalidArg;
    }
    if (!sub[1] && !sub[2] && sub[6])
        return not_graphics;
    const uint32_t allowed = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 8) | (1 << 9) | (1 << 10) |
                             (1 << 11) | (1 << 12) | (1 << 13) | (1 << 14) | (1 << 15) | (1 << 16) |
                             (1 << 17) | (1 << 18) | (1 << 20);
    if (seen & ~allowed)
        return refuse("unsupported graphics state");
    constexpr uint32_t required = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 8) | (1 << 10) |
                                  (1 << 11) | (1 << 12) | (1 << 14) | (1 << 15) | (1 << 16) |
                                  (1 << 17);
    if ((seen & required) != required)
        return refuse("explicit graphics state required");
    void* root = nullptr;
    __builtin_memcpy(&root, sub[0], 8);
    if (!graphics_root_contract(root))
        return refuse("root contract: b0 five words, static t0/s0 tables required");
    if ((sub[9] && u32(sub[9], 0) != ~0u) || (sub[13] && u32(sub[13], 0)) ||
        (sub[18] && u32(sub[18], 0)) || (sub[20] && u32(sub[20], 0)) || u32(sub[14], 0) != 3 ||
        u32(sub[17], 0) != 1 || u32(sub[17], 4))
        return refuse("topology/sample/node/flags");
    const auto* raster = sub[10];
    if (u32(raster, 0) != 3 || u32(raster, 4) != 1 || u32(raster, 8) > 1 || u32(raster, 24) != 1)
        return refuse("rasterizer subset");
    constexpr uint32_t raster_zero[] = {12, 16, 20, 28, 32, 36, 40};
    for (uint32_t off : raster_zero)
        if (u32(raster, off))
            return refuse("rasterizer options");
    if (u32(sub[15], 32) != 1 || u32(sub[15], 0) != 28 || u32(sub[16], 0) != 40)
        return refuse("RGBA8/D32 single target required");
    for (uint32_t i = 1; i < 8; ++i)
        if (u32(sub[15], 4 * i))
            return refuse("unused render target format");
    XrgPipelineDesc d{};
    d.size = sizeof d;
    d.version = XRG_VERSION;
    d.stride = 16;
    d.attribute_count = 2;
    d.attributes[0] = {0, 103, 0};
    d.attributes[1] = {1, 103, 8};
    d.topology = 3;
    d.color_format = 37;
    d.depth_format = 126;
    d.push_bytes = 20;
    d.textured = 1;
    const auto* depth = sub[11];
    if (u32(depth, 0) > 1 || u32(depth, 4) > 1 || !u32(depth, 8) || u32(depth, 8) > 8 ||
        u32(depth, 12))
        return refuse("depth/stencil state");
    d.depth_test = u32(depth, 0);
    d.depth_write = u32(depth, 4);
    d.depth_compare = u32(depth, 8) - 1;
    const auto* blend = sub[8];
    if (u32(blend, 0) || u32(blend, 4) || u32(blend, 8) > 1 || u32(blend, 12) || blend[44] != 15)
        return refuse("blend state");
    d.blend_enable = u32(blend, 8);
    d.src_blend = blend_factor(u32(blend, 16));
    d.dst_blend = blend_factor(u32(blend, 20));
    d.blend_op = u32(blend, 24) - 1;
    d.src_alpha = blend_factor(u32(blend, 28));
    d.dst_alpha = blend_factor(u32(blend, 32));
    d.alpha_op = u32(blend, 36) - 1;
    struct Element {
        const char* name;
        uint32_t index, format, slot, offset, classification, step;
    };
    struct Input {
        const Element* elements;
        uint32_t count;
    };
    Input layout{};
    __builtin_memcpy(&layout, sub[12], sizeof layout);
    if (layout.count != 2 || !layout.elements)
        return refuse("two packed float2 vertex elements required");
    uint32_t attributes = 0;
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& e = layout.elements[i];
        const uint32_t location = same(e.name, "POSITION") ? 0 : same(e.name, "TEXCOORD") ? 1 : 2;
        if (location > 1 || e.index || e.format != 16 || e.slot || e.offset != location * 8 ||
            e.classification || e.step || (attributes & (1 << location)))
            return refuse("vertex semantic/format/offset contract");
        attributes |= 1 << location;
    }
    const auto* api = translator();
    if (!api)
        return refuse("xshader ABI 4 unavailable");
    const xsh_root_binding bindings[] = {
        {XSH_ROOT_CONSTANTS, 0, 0, 0, 5}, {XSH_TEXTURE_2D, 0, 0, 0, 0}, {XSH_SAMPLER, 0, 0, 1, 0}};
    const xsh_options options{sizeof options, 100, 0, 5, bindings, 3};
    struct Bytecode {
        const void* data;
        uint64_t bytes;
    } code[2]{};
    __builtin_memcpy(&code[0], sub[1], 16);
    __builtin_memcpy(&code[1], sub[2], 16);
    for (const auto& c : code)
        if (!c.data || !c.bytes || c.bytes > (4u << 20))
            return kInvalidArg;
    Result vs{api, api->translate(code[0].data, code[0].bytes, &options, 1)};
    Result ps{api, api->translate(code[1].data, code[1].bytes, &options, 16)};
    if (!vs.p || !ps.p)
        return refuse("translation allocation");
    if (vs.p->status || ps.p->status) {
        rt::Line()
            .str("d3d12_xs.dll: graphics translation: ")
            .str(vs.p->message)
            .str(" / ")
            .str(ps.p->message)
            .emit();
        return refuse("shader stage/semantic/resource translation");
    }
    if (api->stage(vs.p) != 1 || api->stage(ps.p) != 16)
        return refuse("translated stage metadata");
    d.vertex = {vs.p->words, vs.p->word_count * 4, vs.p->entry_point};
    d.fragment = {ps.p->words, ps.p->word_count * 4, ps.p->entry_point};
    rt::Line()
        .str("d3d12_xs.dll: translated graphics contract")
        .str(" vs=")
        .str(d.vertex.entry)
        .str(" ps=")
        .str(d.fragment.entry)
        .kv("vstage", rt::spirv_entry_stage(d.vertex.words, d.vertex.bytes, d.vertex.entry, 1))
        .kv("pstage",
            rt::spirv_entry_stage(d.fragment.words, d.fragment.bytes, d.fragment.entry, 16))
        .emit();
    HRESULT result = XRuntimeCreateGraphicsPipeline(&d, out);
    if (result == kOk && !graphics_pipeline_attach_root(*out, root)) {
        auto* p = static_cast<Object*>(*out);
        using Release = uint32_t (*)(Object*);
        reinterpret_cast<Release>(p->vtable[2])(p);
        *out = nullptr;
        return refuse("root retention");
    }
    return result;
}
} // namespace d3d
