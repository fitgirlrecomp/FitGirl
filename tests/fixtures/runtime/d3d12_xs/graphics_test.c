/* Synthetic graphics, exact CPU pixel oracle, no title input. Freestanding PE caller. */
#include <stdint.h>

#include "../tls/common.h"
__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
typedef struct object {
    void** vtable;
} object;
typedef int (*create_fn)(void*, const void*, const void*, void**);
typedef unsigned (*refcount_fn)(object*);
typedef struct {
    unsigned type;
    int priority;
    unsigned flags, node_mask;
} queue_desc;
typedef int (*queue_fn)(object*, const queue_desc*, const void*, void**);
typedef int (*fence_create_fn)(object*, unsigned long long, unsigned, const void*, void**);
typedef int (*signal_fn)(object*, unsigned long long);
typedef int (*on_completion_fn)(object*, unsigned long long, HANDLE);
typedef int (*alloc_create_fn)(object*, unsigned, const void*, void**);
typedef int (*reset_fn)(object*);
typedef int (*list_create_fn)(object*, const void*, object*, void*, const void*, void**);
typedef int (*list_reset_fn)(object*, object*, void*);
typedef int (*qsignal_fn)(object*, object*, unsigned long long);
typedef int (*map_fn)(object*, unsigned, const void*, void**);
typedef void (*exec_fn)(object*, unsigned, object**);
typedef void (*copy_fn)(object*, object*, unsigned long long, object*, unsigned long long,
                        unsigned long long);
typedef struct {
    unsigned dim;
    unsigned long long align, width;
    unsigned height;
    unsigned short depth, mips;
    unsigned format, count, quality, layout, flags;
} res_desc;
static const unsigned char resource_iid[16] = {0xbe, 0x42, 0x64, 0x69, 0x2e, 0xa7, 0x59, 0x40,
                                               0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad};
static const unsigned char list_iid[16] = {0x90, 0x78, 0x82, 0xc3, 0x24, 0x40, 0x4c, 0x47,
                                           0x98, 0xcf, 0x64, 0x5b, 0x51, 0xdc, 0x48, 0x74};
static const unsigned char allocator_iid[16] = {0xe4, 0xde, 0x02, 0x61, 0x59, 0xaf, 0x09, 0x4b,
                                                0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24};
static const unsigned char fence_iid[16] = {0xcf, 0x3d, 0x75, 0x0a, 0xd8, 0xc4, 0x91, 0x4b,
                                            0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76};
static const unsigned char device_iid[16] = {0x44, 0xc3, 0x05, 0x54, 0x57, 0xd4, 0x4e, 0x44,
                                             0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39};
static const unsigned char queue_iid[16] = {0xa6, 0x70, 0xc8, 0x0e, 0x7e, 0x5d, 0x22, 0x4c,
                                            0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed};
static int ok(const char* label, int condition) {
    return check(label, condition != 0, 1);
}
__declspec(dllimport) unsigned long long VirtualQuery(const void*, void*, unsigned long long);
__declspec(dllimport) void Sleep(DWORD);
__declspec(dllimport) BOOL QueryPerformanceCounter(long long*);
__declspec(dllimport) BOOL QueryPerformanceFrequency(long long*);
__declspec(dllimport) BOOL SetEnvironmentVariableA(const char*, const char*);
typedef int (*committed_fn)(object*, const unsigned*, unsigned, const res_desc*, unsigned,
                            const void*, const void*, unsigned, const void*, const void*, void**);

static int memory_state(void* address) {
    struct {
        void* base;
        void* allocation;
        unsigned protect;
        unsigned short partition;
        unsigned long long size;
        unsigned state, access, type;
    } info = {0};
    return VirtualQuery(address, &info, sizeof info) ? (int)info.state : 0;
}
__declspec(dllimport) void* VirtualAlloc(void*, unsigned long long, DWORD, DWORD);
__declspec(dllimport) BOOL VirtualFree(void*, unsigned long long, DWORD);
typedef int (*placed_fn)(object*, unsigned long long, const res_desc*, unsigned, const void*,
                         const void*, void**);
typedef void (*write_fn)(object*, unsigned long long, unsigned, unsigned long long,
                         unsigned long long);
#include "geometry_frag.h"
#include "geometry_vert.h"
#include "xruntime_graphics.h"
int _fltused;
void* memcpy(void* dst, const void* src, unsigned long long n) {
    unsigned char* d = dst;
    const unsigned char* s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}
static void drop(void* p) {
    if (p)
        ((refcount_fn)((object*)p)->vtable[2])(p);
}
static void require(int hr) {
    if (hr)
        finish(0, 0);
}
#define LOAD(fn)                                                                                   \
    __typeof__(&fn) p_##fn = (__typeof__(&fn))GetProcAddress(dll, #fn);                            \
    if (!p_##fn)                                                                                   \
    finish(0, 0)
#define C(fn) p_##fn
static unsigned expected(unsigned x, unsigned y) {
    if (x < 2 || x >= 24 || y < 5 || y >= 27)
        return 0xff302010;
    if (y < 15)
        return x < 14 ? 0xff000050 : 0xff006000;
    return x < 14 ? 0xff700000 : 0xff404040;
}
#ifdef GRAPHICS_STREAM
#include "stream_fixture.h"
#endif
void start(void) {
    void* dll = LoadLibraryW(L"d3d12_xs.dll");
    create_fn create = dll ? (create_fn)GetProcAddress(dll, "D3D12XboxCreateDevice") : 0;
    if (!create)
        finish(0, 0);
    LOAD(XRuntimeCreateGraphicsPipeline);
    LOAD(XRuntimeCreateImage);
    LOAD(XRuntimeCreateSampler);
    LOAD(XRuntimeTransitionImage);
    LOAD(XRuntimeUploadImage);
    LOAD(XRuntimeReadImage);
    LOAD(XRuntimeSetGraphicsPipeline);
    LOAD(XRuntimeSetTexture);
    LOAD(XRuntimeSetVertexBuffer);
    LOAD(XRuntimeSetIndexBuffer);
    LOAD(XRuntimeSetGraphicsConstants);
    LOAD(XRuntimeBeginRendering);
    LOAD(XRuntimeEndRendering);
    LOAD(XRuntimeSetViewport);
    LOAD(XRuntimeSetScissor);
    unsigned params[24] = {0x20004, 0, 0x100000}, props[5] = {1, 0, 0, 1, 1}, ld[4] = {0, 2, 1, 0};
    object *dev = 0, *q = 0, *gate = 0, *done = 0, *al = 0, *list = 0, *data = 0, *read = 0;
    queue_desc qd = {0, 0, 0, 1};
    res_desc bd = {1, 0, 65536, 1, 1, 1, 0, 1, 0, 1, 0};
    require(create(0, params, device_iid, (void**)&dev));
    require(((queue_fn)dev->vtable[8])(dev, &qd, queue_iid, (void**)&q));
    require(((fence_create_fn)dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&gate));
    require(((fence_create_fn)dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&done));
    require(((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&al));
    require(((list_create_fn)dev->vtable[73])(dev, ld, al, 0, list_iid, (void**)&list));
    committed_fn committed = (committed_fn)dev->vtable[127];
    require(committed(dev, props, 0, &bd, 0, 0, 0, 0, 0, resource_iid, (void**)&data));
    require(committed(dev, props, 0, &bd, 0, 0, 0, 0, 0, resource_iid, (void**)&read));
    unsigned char* bytes = 0;
    unsigned* pixels = 0;
    require(((map_fn)data->vtable[8])(data, 0, 0, (void**)&bytes));
    require(((map_fn)read->vtable[8])(read, 0, 0, (void**)&pixels));
    for (unsigned i = 0; i < 65536 / 4; i++)
        pixels[i] = 0xa5a5a5a5;
    const float vertices[7][4] = {{9, 9, 9, 9},        {-1, -1, -.5f, -.5f}, {1, -1, 1.5f, -.5f},
                                  {-1, 1, -.5f, 1.5f}, {-1, 1, -.5f, 1.5f},  {1, -1, 1.5f, -.5f},
                                  {1, 1, 1.5f, 1.5f}};
    memcpy(bytes + 64, vertices, sizeof vertices);
    const unsigned short indices[] = {65535, 0, 1, 2, 3, 4, 5};
    memcpy(bytes + 1024, indices, sizeof indices);
    unsigned* tex = (unsigned*)(bytes + 2048);
    tex[0] = 0xff0000a0;
    tex[1] = 0xff00c000;
    tex[2] = 0xffe00000;
    tex[3] = 0xff808080;
    for (unsigned i = 0; i < 4; i++)
        tex[4 + i] = tex[3 - i];
    object *color = 0, *depth = 0, *texture = 0, *decoy = 0, *sampler = 0, *base_pso = 0,
           *blend_pso = 0;
    XrgImageDesc color_desc = {sizeof(XrgImageDesc), 32, 32, 37,
                               0x11}; /* RGBA8, COLOR_ATTACHMENT|TRANSFER_SRC */
    XrgImageDesc depth_desc = {sizeof(XrgImageDesc), 32, 32, 126, 0x20};
    XrgImageDesc texture_desc = {sizeof(XrgImageDesc), 2, 2, 37, 0x6}; /* SAMPLED|TRANSFER_DST */
    require(C(XRuntimeCreateImage)(&color_desc, (void**)&color));
    require(C(XRuntimeCreateImage)(&depth_desc, (void**)&depth));
    require(C(XRuntimeCreateImage)(&texture_desc, (void**)&texture));
    require(C(XRuntimeCreateImage)(&texture_desc, (void**)&decoy));
    XrgSamplerDesc sd = {sizeof(XrgSamplerDesc), 0, 2}; /* NEAREST, CLAMP_TO_EDGE */
#ifdef GRAPHICS_CONTROL_SAMPLER
    sd.filter = 1;
#endif
    require(C(XRuntimeCreateSampler)(&sd, (void**)&sampler));
    XrgPipelineDesc pd = {0};
    pd.size = sizeof pd;
    pd.version = XRG_VERSION;
    pd.vertex = (XrgShader){geometry_vert, sizeof geometry_vert, "main"};
    pd.fragment = (XrgShader){geometry_frag, sizeof geometry_frag, "main"};
    pd.stride = 16;
    pd.attribute_count = 2;
    pd.attributes[0] = (XrgAttribute){0, 103, 0};
    pd.attributes[1] = (XrgAttribute){1, 103, 8};
    pd.topology = 3;
    pd.color_format = 37;
    pd.depth_format = 126;
    pd.depth_test = 1;
    pd.depth_write = 1;
    pd.depth_compare = 1;
    pd.push_bytes = 20;
    pd.textured = 1;
#ifdef GRAPHICS_STREAM
    object* stream_root = 0;
    require(((int (*)(object*, unsigned, const void*, unsigned long long, const void*,
                      void**))dev->vtable[16])(dev, 0, dxil_vs, sizeof dxil_vs, stream_root_iid,
                                               (void**)&stream_root));
    require(make_stream(dev, stream_root, &pd, (void**)&base_pso, 0));
#else
    require(C(XRuntimeCreateGraphicsPipeline)(&pd, (void**)&base_pso));
#endif
    pd.depth_write = 0;
    pd.depth_compare = 2;
    pd.blend_enable = 1;
    pd.src_blend = 6;
    pd.dst_blend = 7;
    pd.src_alpha = 0;
    pd.dst_alpha = 1;
#ifdef GRAPHICS_STREAM
    require(make_stream(dev, stream_root, &pd, (void**)&blend_pso, 0));
    void* invalid_stream = (void*)1;
    int stream_pass =
        ok("stream rejects swapped shader stages",
           make_stream(dev, stream_root, &pd, &invalid_stream, 1) < 0 && !invalid_stream);
    invalid_stream = (void*)1;
    stream_pass &=
        ok("stream rejects truncated public state",
           make_stream(dev, stream_root, &pd, &invalid_stream, 2) < 0 && !invalid_stream);
    invalid_stream = (void*)1;
    stream_pass &=
        ok("stream rejects mismatched vertex semantics",
           make_stream(dev, stream_root, &pd, &invalid_stream, 3) < 0 && !invalid_stream);
    invalid_stream = (void*)1;
    stream_pass &=
        ok("stream rejects vertex texture visibility mismatch",
           make_stream(dev, stream_root, &pd, &invalid_stream, 4) < 0 && !invalid_stream);
    /* Ownership regression only: these opaque synthetic blobs are never executed as ISA. */
    unsigned before = ((refcount_fn)stream_root->vtable[1])(stream_root);
    drop(stream_root);
    unsigned opaque = 0x12345678;
    unsigned long long isa_desc[13] = {(unsigned long long)stream_root,
                                       (unsigned long long)&opaque,
                                       4,
                                       (unsigned long long)&opaque,
                                       4,
                                       (unsigned long long)&opaque,
                                       4,
                                       (unsigned long long)&opaque,
                                       4};
    object* isa = 0;
    require(((int (*)(object*, const void*, const void*, void**))dev->vtable[67])(
        dev, isa_desc, stream_pso_iid, (void**)&isa));
    unsigned during = ((refcount_fn)stream_root->vtable[1])(stream_root);
    drop(stream_root);
    drop(isa);
    unsigned after = ((refcount_fn)stream_root->vtable[1])(stream_root);
    drop(stream_root);
    stream_pass &=
        ok("opaque pipeline owns root metadata", during == before + 1 && after == before);
    isa_desc[8] = 0;
    isa = (object*)1;
    int failed = ((int (*)(object*, const void*, const void*, void**))dev->vtable[67])(
        dev, isa_desc, stream_pso_iid, (void**)&isa);
    after = ((refcount_fn)stream_root->vtable[1])(stream_root);
    drop(stream_root);
    stream_pass &=
        ok("failed opaque pipeline releases root metadata", failed < 0 && !isa && after == before);
    drop(stream_root); /* Both pipelines must retain it through recording/submission. */
    /* Exercise initial PSO at both CreateCommandList and Reset through existing vtables. */
    require(((reset_fn)list->vtable[9])(list));
    drop(list);
    require(((list_create_fn)dev->vtable[73])(dev, ld, al, base_pso, list_iid, (void**)&list));
    require(((reset_fn)list->vtable[9])(list));
    require(((list_reset_fn)list->vtable[10])(list, al, base_pso));
#else
    require(C(XRuntimeCreateGraphicsPipeline)(&pd, (void**)&blend_pso));
#endif
    unsigned invalid_words[5] = {0};
    XrgShader saved = pd.vertex;
    pd.vertex = (XrgShader){invalid_words, sizeof invalid_words, "main"};
    void* invalid = (void*)1;
    int pass = ok("graphics rejects invalid shader input",
                  C(XRuntimeCreateGraphicsPipeline)(&pd, &invalid) < 0 && !invalid);
    pd.vertex = pd.fragment;
    invalid = (void*)1;
    pass &= ok("graphics rejects mismatched SPIRV stage",
               C(XRuntimeCreateGraphicsPipeline)(&pd, &invalid) < 0 && !invalid);
    pd.vertex = saved;
#ifdef GRAPHICS_STREAM
    pass &= stream_pass;
#endif
    XrgVertexView vb = {(unsigned long long)(bytes + 64), sizeof vertices, 16};
    XrgIndexView ib = {(unsigned long long)(bytes + 1024), sizeof indices, 57};
    XrgViewport vp = {2, 3, 24, 24, 0, 1};
    XrgScissor sc = {0, 5, 24, 30};
    const float clear[] = {16.f / 255, 32.f / 255, 48.f / 255, 1};
    float push[] = {1, 1, 1, 1, .25f};
    typedef void (*draw_fn)(object*, unsigned, unsigned, unsigned, unsigned);
    typedef void (*indexed_fn)(object*, unsigned, unsigned, unsigned, int, unsigned);
    draw_fn draw = (draw_fn)list->vtable[12];
    indexed_fn indexed = (indexed_fn)list->vtable[13];
    /* Independent invalid recording: startIndex + count exceeds a bounded index view. */
    object *bad_al = 0, *bad_list = 0;
    require(((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&bad_al));
    require(((list_create_fn)dev->vtable[73])(dev, ld, bad_al, 0, list_iid, (void**)&bad_list));
    require(C(XRuntimeSetGraphicsPipeline)(bad_list, base_pso));
    require(C(XRuntimeSetTexture)(bad_list, texture, sampler));
    require(C(XRuntimeSetVertexBuffer)(bad_list, &vb));
    require(C(XRuntimeSetIndexBuffer)(bad_list, &ib));
    require(C(XRuntimeSetGraphicsConstants)(bad_list, push, sizeof push));
    require(C(XRuntimeBeginRendering)(bad_list, color, depth, clear, 1));
    require(C(XRuntimeSetViewport)(bad_list, &vp));
    require(C(XRuntimeSetScissor)(bad_list, &sc));
    indexed(bad_list, 7, 1, 1, 1, 0); /* 8 indices would be consumed from a 7-index view */
    require(C(XRuntimeEndRendering)(bad_list));
    /* A draw refused for incomplete state (no viewport / scissor yet) is skipped; it no longer
     * invalidates the list (boot s14: such draws dropped whole lists, frames included). */
    object *skip_al = 0, *skip_list = 0;
    require(((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&skip_al));
    require(((list_create_fn)dev->vtable[73])(dev, ld, skip_al, 0, list_iid, (void**)&skip_list));
    require(C(XRuntimeSetGraphicsPipeline)(skip_list, base_pso));
    require(C(XRuntimeSetTexture)(skip_list, texture, sampler));
    require(C(XRuntimeSetVertexBuffer)(skip_list, &vb));
    require(C(XRuntimeSetIndexBuffer)(skip_list, &ib));
    require(C(XRuntimeSetGraphicsConstants)(skip_list, push, sizeof push));
    require(C(XRuntimeBeginRendering)(skip_list, color, depth, clear, 1));
    draw(skip_list, 3, 1, 0, 0); /* no viewport or scissor: skipped */
    require(C(XRuntimeSetViewport)(skip_list, &vp));
    require(C(XRuntimeSetScissor)(skip_list, &sc));
    draw(skip_list, 3, 1, 0, 0);
    require(C(XRuntimeEndRendering)(skip_list));
    pass &= ok("a draw with incomplete state is skipped; the list still closes",
               ((reset_fn)skip_list->vtable[9])(skip_list) == 0);
    drop(skip_list);
    drop(skip_al);
    pass &= ok("DrawIndexed bounds violation fails Close",
               ((reset_fn)bad_list->vtable[9])(bad_list) < 0);
    drop(bad_list);
    drop(bad_al);
    /* A separate bad address test cannot succeed by failing on unrelated graphics state. */
    require(((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&bad_al));
    require(((list_create_fn)dev->vtable[73])(dev, ld, bad_al, 0, list_iid, (void**)&bad_list));
    XrgVertexView bad_vb = {~0ull - 3, 112, 16};
    pass &= ok("vertex address overflow poisons recording",
               C(XRuntimeSetVertexBuffer)(bad_list, &bad_vb) < 0 &&
                   ((reset_fn)bad_list->vtable[9])(bad_list) < 0);
    drop(bad_list);
    drop(bad_al);
    require(C(XRuntimeTransitionImage)(list, texture, 0, 7));
    require(C(XRuntimeUploadImage)(list, texture, (unsigned long long)tex, 16));
    require(C(XRuntimeTransitionImage)(list, texture, 7, 5));
    require(C(XRuntimeTransitionImage)(list, decoy, 0, 7));
    require(C(XRuntimeUploadImage)(list, decoy, (unsigned long long)(tex + 4), 16));
    require(C(XRuntimeTransitionImage)(list, decoy, 7, 5));
    require(C(XRuntimeTransitionImage)(list, color, 0, 2));
    require(C(XRuntimeTransitionImage)(list, depth, 0, 3));
#ifdef GRAPHICS_STREAM
    ((void (*)(object*, void*))list->vtable[25])(list, base_pso);
    ((void (*)(object*, unsigned))list->vtable[20])(list, 4);
#else
    require(C(XRuntimeSetGraphicsPipeline)(list, base_pso));
#endif
#ifdef GRAPHICS_CONTROL_TEXTURE
    require(C(XRuntimeSetTexture)(list, decoy, sampler));
#else
    require(C(XRuntimeSetTexture)(list, texture, sampler));
#endif
    require(C(XRuntimeSetVertexBuffer)(list, &vb));
    require(C(XRuntimeSetIndexBuffer)(list, &ib));
    require(C(XRuntimeSetGraphicsConstants)(list, push, sizeof push));
    require(C(XRuntimeBeginRendering)(list, color, depth, clear, 1));
#ifdef GRAPHICS_STREAM
    ((void (*)(object*, unsigned, const void*))list->vtable[21])(list, 1, &vp);
    ((void (*)(object*, unsigned, const void*))list->vtable[22])(list, 1, &sc);
#else
    require(C(XRuntimeSetViewport)(list, &vp));
    require(C(XRuntimeSetScissor)(list, &sc));
#endif
#ifndef GRAPHICS_CONTROL_DRAW
    draw(list, 6, 1, 1, 0);
#endif
    push[0] = push[1] = push[2] = 0;
    push[4] = .75f;
    require(C(XRuntimeSetGraphicsConstants)(list, push, sizeof push));
    indexed(list, 6, 1, 1, 1, 0);
#ifdef GRAPHICS_STREAM
    push[3] = .5f;
    push[4] = .25f;
    require(C(XRuntimeSetGraphicsConstants)(list, push, sizeof push));
    ((void (*)(object*, void*))list->vtable[25])(list, blend_pso);
#else
    require(C(XRuntimeSetGraphicsPipeline)(list, blend_pso));
#endif
#ifndef GRAPHICS_STREAM
    push[3] = .5f;
    push[4] = .25f;
    require(C(XRuntimeSetGraphicsConstants)(list, push, sizeof push));
#endif
#ifndef GRAPHICS_CONTROL_INDEXED
    indexed(list, 6, 1, 1, 1, 0);
#endif
    require(C(XRuntimeEndRendering)(list));
    require(C(XRuntimeTransitionImage)(list, color, 2, 6));
    require(C(XRuntimeReadImage)(list, color, (unsigned long long)(pixels + 16), 32 * 32 * 4));
    pass &= ok("graphics recording closes", ((reset_fn)list->vtable[9])(list) == 0);
    require(((qsignal_fn)q->vtable[15])(q, gate, 1));
    ((exec_fn)q->vtable[10])(q, 1, &list);
    drop(color);
    drop(depth);
    drop(texture);
    drop(decoy);
    drop(sampler);
    drop(base_pso);
    drop(blend_pso);
    drop(data);
    drop(list);
    drop(al);
    pass &= ok("pending graphics retains owned vertex index and upload allocation",
               memory_state(bytes) == 0x1000);
    require(((qsignal_fn)q->vtable[14])(q, done, 1));
    require(((signal_fn)gate->vtable[10])(gate, 1));
    HANDLE ev = event();
    require(((on_completion_fn)done->vtable[9])(done, 1, ev));
    if (WaitForSingleObject(ev, TIMEOUT_MS))
        finish(0, 0);
    int rendered = 1, background = 1, guards = 1;
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++) {
            const unsigned got = pixels[16 + y * 32 + x], want = expected(x, y);
            if (x >= 2 && x < 24 && y >= 5 && y < 27)
                rendered &= got == want;
            else
                background &= got == want;
        }
    for (unsigned i = 0; i < 65536 / 4; i++)
        if (i < 16 || i >= 16 + 32 * 32)
            guards &= pixels[i] == 0xa5a5a5a5;
    pass &= ok("textured Draw and DrawIndexed depth and blending match pixel oracle", rendered);
    pass &= ok("viewport and scissor preserve exact clear region", background);
    pass &= ok("graphics readback preserves buffer canaries", guards);
    pass &= ok("graphics retirement reclaims vertex index and upload allocation",
               memory_state(bytes) == 0x10000);
    void* user = LoadLibraryW(L"user32.dll");
    typedef void* (*window_fn)(unsigned, const unsigned short*, const unsigned short*, unsigned,
                               int, int, int, int, void*, void*, void*, void*);
    typedef BOOL (*destroy_fn)(void*);
    typedef int (*present_fn)(void*, unsigned long long, unsigned, unsigned, unsigned*);
    window_fn window = user ? (window_fn)GetProcAddress(user, "CreateWindowExW") : 0;
    destroy_fn destroy = user ? (destroy_fn)GetProcAddress(user, "DestroyWindow") : 0;
    present_fn present = (present_fn)GetProcAddress(dll, "XRuntimePresentBuffer");
    if (!window || !destroy || !present)
        finish(0, 0);
    void* hwnd = window(0, L"STATIC", L"Synthetic textured geometry", 0x10cf0000, 80, 80, 320, 240,
                        0, 0, 0, 0);
    if (!hwnd)
        finish(0, 0);
    unsigned center = 0;
    int shown = present(hwnd, (unsigned long long)(pixels + 16), 32, 32, &center);
    pass &= ok("rendered geometry presents with verified swapchain pixel",
               shown == 0 && center == expected(16, 16));

    /* Persistent presenter (presentation.cpp): many presents into one window reuse one
     * swapchain and every frame shows its own contents; a resize and a new window each rebuild
     * it once. out = {presents, swapchains created, sample frame, sample}. */
    typedef void (*info_fn)(unsigned long long*);
    typedef BOOL (*pos_fn)(void*, void*, int, int, int, int, unsigned);
    info_fn info = (info_fn)GetProcAddress(dll, "XRuntimePresentInfo");
    pos_fn set_pos = user ? (pos_fn)GetProcAddress(user, "SetWindowPos") : 0;
    if (!info || !set_pos)
        finish(0, 0);
    unsigned long long before[4] = {0}, after[4] = {0};
    info(before);
    int frames_ok = 1;
    for (unsigned f = 0; f < 60; ++f) {
        const unsigned color = 0xff000000u | (f * 0x040301u + 0x102030u);
        for (unsigned i = 0; i < 32 * 32; ++i)
            pixels[16 + i] = color;
        center = 0;
        frames_ok &= present(hwnd, (unsigned long long)(pixels + 16), 32, 32, &center) == 0 &&
                     center == color;
    }
    info(after);
    pass &= ok("60 presents each show their own frame", frames_ok);
    pass &= ok("60 presents into one window reuse its swapchain",
               after[0] == before[0] + 60 && after[1] == before[1]);
    set_pos(hwnd, 0, 80, 80, 200, 150, 0x0004 /* SWP_NOZORDER */);
    for (unsigned i = 0; i < 32 * 32; ++i)
        pixels[16 + i] = 0xff4080c0u;
    center = 0;
    shown = present(hwnd, (unsigned long long)(pixels + 16), 32, 32, &center);
    info(after);
    pass &= ok("resized window presents the frame", shown == 0 && center == 0xff4080c0u);
    pass &= ok("resized window rebuilds the swapchain once", after[1] == before[1] + 1);
    /* Presentation stability (presentation.cpp). Minimized, Wine reports a 0x0 surface: presents
     * fail fast (no acquire wait) and keep the swapchain; restored, the same one is reused (seen
     * 2026-11-30: 0.1-1 ms per refused present, no rebuild). A drag resize rebuilds once per new
     * extent and never at a constant one. A surface that keeps reporting SUBOPTIMAL or OUT_OF_DATE
     * (injected: D3D12XS_PRESENT_INJECT) is bounded by the storm guard; its negative control
     * (D3D12XS_PRESENT_NO_STORM_GUARD=1) shows the injection rebuilds on every present without it. */
    {
        typedef BOOL (*show_fn)(void*, int);
        typedef BOOL (*peek_fn)(void*, void*, unsigned, unsigned, unsigned);
        typedef long long (*dispatch_fn)(const void*);
        show_fn show = (show_fn)GetProcAddress(user, "ShowWindow");
        peek_fn peek = (peek_fn)GetProcAddress(user, "PeekMessageW");
        dispatch_fn dispatch = (dispatch_fn)GetProcAddress(user, "DispatchMessageW");
        if (!show || !peek || !dispatch)
            finish(0, 0);
        long long freq = 0, t0 = 0, t1 = 0, slowest = 0;
        QueryPerformanceFrequency(&freq);
        unsigned char msg[64];
        const unsigned color = 0xff4080c0u;
#define PUMP()                                                                                     \
    for (int k_ = 0; k_ < 20; ++k_) {                                                              \
        while (peek(msg, 0, 0, 0, 1 /* PM_REMOVE */))                                              \
            dispatch(msg);                                                                         \
        Sleep(10);                                                                                 \
    }
#define SHOW() (center = 0, present(hwnd, (unsigned long long)(pixels + 16), 32, 32, &center))
        show(hwnd, 6 /* SW_MINIMIZE */);
        PUMP();
        info(before);
        int refused = 1;
        for (unsigned f = 0; f < 10; ++f) {
            QueryPerformanceCounter(&t0);
            refused &= SHOW() != 0;
            QueryPerformanceCounter(&t1);
            if (t1 - t0 > slowest)
                slowest = t1 - t0;
        }
        info(after);
        pass &= ok("minimized window: presents are refused without waiting (<250 ms each)",
                   refused && slowest * 4 < freq);
        pass &= ok("minimized window keeps its swapchain", after[1] == before[1]);
        show(hwnd, 9 /* SW_RESTORE */);
        PUMP();
        shown = SHOW();
        info(after);
        pass &= ok("restored window presents the frame with at most one rebuild",
                   shown == 0 && center == color && after[1] <= before[1] + 1);

        info(before);
        int resized = 1;
        for (unsigned f = 0; f < 8; ++f) {
            set_pos(hwnd, 0, 80, 80, 180 + 12 * f, 130 + 8 * f, 0x0004 /* SWP_NOZORDER */);
            resized &= SHOW() == 0 && center == color;
        }
        info(after);
        const unsigned long long drag = after[1] - before[1];
        for (unsigned f = 0; f < 30; ++f)
            resized &= SHOW() == 0 && center == color;
        info(before);
        pass &= ok("drag resize: each new extent presents and rebuilds once, none at a constant one",
                   resized && drag == 8 && before[1] == after[1]);

        SetEnvironmentVariableA("D3D12XS_PRESENT_INJECT", "s");
        SetEnvironmentVariableA("D3D12XS_PRESENT_NO_STORM_GUARD", "1");
        info(before);
        int storm = 1;
        for (unsigned f = 0; f < 10; ++f)
            storm &= SHOW() == 0 && center == color;
        info(after);
        pass &= ok("control: injected SUBOPTIMAL without the guard rebuilds on every present",
                   storm && after[1] - before[1] >= 9);
        SetEnvironmentVariableA("D3D12XS_PRESENT_NO_STORM_GUARD", 0);
        SetEnvironmentVariableA("D3D12XS_PRESENT_INJECT", 0);
        SHOW(); /* a plain present resets the guard */
        SetEnvironmentVariableA("D3D12XS_PRESENT_INJECT", "s");
        info(before);
        int kept = 1;
        for (unsigned f = 0; f < 20; ++f)
            kept &= SHOW() == 0 && center == color;
        info(after);
        pass &= ok("persistent SUBOPTIMAL: every frame shown, at most 2 rebuilds in 20 presents",
                   kept && after[1] - before[1] <= 2);

        SetEnvironmentVariableA("D3D12XS_PRESENT_INJECT", "o");
        SetEnvironmentVariableA("D3D12XS_PRESENT_NO_STORM_GUARD", "1");
        info(before);
        for (unsigned f = 0; f < 10; ++f)
            SHOW();
        info(after);
        pass &= ok("control: injected OUT_OF_DATE without the guard rebuilds on every present",
                   after[1] - before[1] >= 10);
        SetEnvironmentVariableA("D3D12XS_PRESENT_NO_STORM_GUARD", 0);
        SetEnvironmentVariableA("D3D12XS_PRESENT_INJECT", 0);
        shown = SHOW();
        pass &= ok("OUT_OF_DATE cleared: the next present shows the frame", shown == 0 && center == color);
        SetEnvironmentVariableA("D3D12XS_PRESENT_INJECT", "o");
        info(before);
        int failed = 1;
        for (unsigned f = 0; f < 40; ++f)
            failed &= SHOW() != 0;
        info(after);
        pass &= ok("persistent OUT_OF_DATE: presents refused, at most 8 rebuilds in 40 presents",
                   failed && after[1] - before[1] <= 8);
        SetEnvironmentVariableA("D3D12XS_PRESENT_INJECT", 0);
        unsigned waited = 0;
        while (waited < 70 && SHOW() != 0)
            ++waited;
        pass &= ok("after the guard's backoff (at most 64 presents) the frame is shown again",
                   waited < 70 && center == color);
#undef SHOW
#undef PUMP
    }
    info(before);
    destroy(hwnd);
    hwnd = window(0, L"STATIC", L"Second window", 0x10cf0000, 120, 120, 160, 120, 0, 0, 0, 0);
    if (!hwnd)
        finish(0, 0);
    for (unsigned i = 0; i < 32 * 32; ++i)
        pixels[16 + i] = 0xff20e040u;
    center = 0;
    shown = present(hwnd, (unsigned long long)(pixels + 16), 32, 32, &center);
    info(after);
    pass &= ok("a new window gets its own swapchain and shows the frame",
               shown == 0 && center == 0xff20e040u && after[1] == before[1] + 1);
    destroy(hwnd);
    CloseHandle(ev);
    drop(read);
    drop(gate);
    drop(done);
    drop(q);
    finish(1, pass);
}
