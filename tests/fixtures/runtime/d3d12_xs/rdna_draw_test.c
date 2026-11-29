/* Synthetic RDNA2 draw through the normal path: pipelines (console slots 57 and 55), list state
 * (slots 50, 21, 22, 20, 48, 36, 25), DrawInstanced (12), Close, ExecuteCommandLists, a fence, then
 * an exact CPU oracle on the render target. The shaders (rdna_draw_vs.s / rdna_draw_ps.s) are in
 * the title's ABI; vertices, descriptor table and constant buffer are fixture memory. No title
 * input. Freestanding PE caller. */
#include <stdint.h>

#include "../tls/common.h"
__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) void Sleep(DWORD);
__declspec(dllimport) int SetEnvironmentVariableA(const char*, const char*);
__declspec(dllimport) void* VirtualAlloc(void*, unsigned long long, DWORD, DWORD);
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
typedef struct {
    unsigned dim;
    unsigned long long align, width;
    unsigned height;
    unsigned short depth, mips;
    unsigned format, count, quality, layout, flags;
} res_desc;
typedef int (*queue_fn)(object*, const queue_desc*, const void*, void**);
typedef int (*fence_create_fn)(object*, unsigned long long, unsigned, const void*, void**);
typedef int (*alloc_create_fn)(object*, unsigned, const void*, void**);
typedef int (*list_create_fn)(object*, const void*, object*, void*, const void*, void**);
typedef int (*close_fn)(object*);
typedef void (*exec_fn)(object*, unsigned, object**);
typedef int (*qsignal_fn)(object*, object*, unsigned long long);
typedef int (*wait_fn)(object*, unsigned long long, HANDLE);
typedef int (*committed_fn)(object*, const unsigned*, unsigned, const res_desc*, unsigned, const void*,
                            const void*, unsigned, const void*, const void*, void**);
typedef int (*heap_create_fn)(object*, const void*, const void*, void**);
typedef unsigned long long (*handle_fn)(object*);
typedef int (*pso_fn)(object*, const void*, const void*, void**);
typedef int (*final_fn)(object*, object*, unsigned long long, const void*, const void*, void**);
typedef int (*probe_fn)(void*, const unsigned*, unsigned, unsigned*);
typedef struct { unsigned long long address; unsigned bytes, stride; } vb_view;
typedef struct { float x, y, w, h, zmin, zmax; } viewport;
typedef struct { int l, t, r, b; } rect;
#include "rdna_bytes.h"
static const unsigned char list_iid[16] = {0x90, 0x78, 0x82, 0xc3, 0x24, 0x40, 0x4c, 0x47, 0x98, 0xcf, 0x64, 0x5b, 0x51, 0xdc, 0x48, 0x74};
static const unsigned char allocator_iid[16] = {0xe4, 0xde, 0x02, 0x61, 0x59, 0xaf, 0x09, 0x4b, 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24};
static const unsigned char fence_iid[16] = {0xcf, 0x3d, 0x75, 0x0a, 0xd8, 0xc4, 0x91, 0x4b, 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76};
static const unsigned char device_iid[16] = {0x44, 0xc3, 0x05, 0x54, 0x57, 0xd4, 0x4e, 0x44, 0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39};
static const unsigned char queue_iid[16] = {0xa6, 0x70, 0xc8, 0x0e, 0x7e, 0x5d, 0x22, 0x4c, 0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed};
static const unsigned char resource_iid[16] = {0xbe, 0x42, 0x64, 0x69, 0x2e, 0xa7, 0x59, 0x40, 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad};
static const unsigned char heap_iid[16] = {0x1d, 0x47, 0xfb, 0x8e, 0x6c, 0x61, 0x49, 0x4f, 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51};
/* the console pipeline interface id: ISA graphics pipelines and final pipelines are both created with it */
static const unsigned char final_iid[16] = {0xf3, 0x30, 0x5a, 0x76, 0x24, 0xf6, 0x6f, 0x4c, 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45};
int _fltused;
void* memcpy(void* dst, const void* src, unsigned long long n) {
    unsigned char* d = dst;
    const unsigned char* s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}
#define SZ 32
#define SLOT(o, i) ((o)->vtable[i])

/* One vertex: position, RGBA8 color, uv (24 bytes). */
typedef struct { float x, y, z; unsigned char c[4]; float u, v; } vertex;

static object *dev, *queue, *fence, *alloc, *rt, *rheap;
static unsigned long long rtv_handle;
static unsigned long long fence_value;

static float fabsf_(float x) { return x < 0 ? -x : x; }
static unsigned char unorm(float f) {
    if (!(f > 0)) return 0;
    if (f >= 1) return 255;
    return (unsigned char)(f * 255.0f + 0.5f);
}
static int near_(unsigned got, unsigned want) {
    for (int c = 0; c < 4; ++c) {
        int g = (got >> (8 * c)) & 255, w = (want >> (8 * c)) & 255;
        if (fabsf_((float)(g - w)) > 1.0f) return 0;
    }
    return 1;
}

typedef struct {
    int set_table;          /* SetGraphicsRootDescriptorTable called */
    unsigned long long table; /* its value */
    unsigned long long vb;
    int clear;              /* clear the target first */
    float clear_rgba[4];
    unsigned filler;        /* draws recorded first with an empty scissor (each takes arena memory) */
    int abandon;            /* close but never execute */
} job;

/* Records one list: optional clear, the draw state, DrawInstanced(3), executes it and waits. */
static int run(const job* j, object* pso) {
    object *al = 0, *l = 0;
    if (((alloc_create_fn)SLOT(dev, 9))(dev, 0, allocator_iid, (void**)&al) || !al) return 0;
    unsigned ld[4] = {0, 2, 1, 0};
    if (((list_create_fn)SLOT(dev, 73))(dev, ld, al, 0, list_iid, (void**)&l) || !l) return 0;
    if (j->clear) ((void (*)(object*, unsigned long long, const float*, unsigned, const void*))SLOT(l, 52))(l, rtv_handle, j->clear_rgba, 0, 0);
    ((void (*)(object*, unsigned, const unsigned long long*, unsigned, const void*))SLOT(l, 50))(l, 1, &rtv_handle, 0, 0);
    viewport vp = {0, 0, SZ, SZ, 0, 1};
    rect sc = {0, 0, SZ, SZ};
    ((void (*)(object*, unsigned, const void*))SLOT(l, 21))(l, 1, &vp);
    ((void (*)(object*, unsigned, const void*))SLOT(l, 22))(l, 1, &sc);
    ((void (*)(object*, unsigned))SLOT(l, 20))(l, 0x11); /* rect list */
    vb_view v = {j->vb, 3 * sizeof(vertex), sizeof(vertex)};
    ((void (*)(object*, unsigned, unsigned, const void*))SLOT(l, 48))(l, 0, 1, &v);
    if (j->set_table) ((void (*)(object*, unsigned, unsigned long long))SLOT(l, 36))(l, 0, j->table);
    ((void (*)(object*, object*))SLOT(l, 25))(l, pso);
    if (j->filler) {
        rect none = {0, 0, 0, 0};
        ((void (*)(object*, unsigned, const void*))SLOT(l, 22))(l, 1, &none);
        for (unsigned k = 0; k < j->filler; ++k)
            ((void (*)(object*, unsigned, unsigned, unsigned, unsigned))SLOT(l, 12))(l, 3, 1, 0, 0);
        ((void (*)(object*, unsigned, const void*))SLOT(l, 22))(l, 1, &sc);
    }
    ((void (*)(object*, unsigned, unsigned, unsigned, unsigned))SLOT(l, 12))(l, 3, 1, 0, 0);
    if (((close_fn)SLOT(l, 9))(l)) return 0;
    if (j->abandon) {
        ((refcount_fn)SLOT(l, 2))(l);
        ((refcount_fn)SLOT(al, 2))(al);
        return 1;
    }
    ((exec_fn)SLOT(queue, 10))(queue, 1, &l);
    ++fence_value;
    if (((qsignal_fn)SLOT(queue, 14))(queue, fence, fence_value)) return 0;
    if (((wait_fn)SLOT(fence, 9))(fence, fence_value, 0)) return 0;
    ((refcount_fn)SLOT(l, 2))(l);
    ((refcount_fn)SLOT(al, 2))(al);
    return 1;
}

void start(void) {
    void* dll = LoadLibraryW(L"d3d12_xs.dll");
    create_fn create = dll ? (create_fn)GetProcAddress(dll, "D3D12XboxCreateDevice") : 0;
    probe_fn probe = dll ? (probe_fn)GetProcAddress(dll, "XRuntimeProbeTexture") : 0;
    if (!create || !probe) finish(0, 0);
    /* 64 KiB descriptor arena: 16 chunks of 4 KiB, each holding 64 draws (64 bytes each). */
    SetEnvironmentVariableA("D3D12XS_ARENA_BYTES", "65536");
    unsigned params[24] = {0x20004, 0, 0x100000};
    int hr = create(0, params, device_iid, (void**)&dev);
    if (hr == (int)0x80004005) { put("SKIP: no usable Vulkan device\n"); flush(); ExitProcess(77); }
    int pass = check("rdna device created", hr == 0 && dev != 0, 1);
    if (!dev) finish(0, 0);
    queue_desc qd = {0, 0, 0, 0};
    pass &= check("queue and fence", ((queue_fn)SLOT(dev, 8))(dev, &qd, queue_iid, (void**)&queue) == 0 &&
                  ((fence_create_fn)SLOT(dev, 36))(dev, 0, 0, fence_iid, (void**)&fence) == 0, 1);
    /* The render target: a 32x32 RGBA8 committed texture with an RTV in a layer-allocated heap. */
    res_desc td = {3, 0, SZ, SZ, 1, 1, 28, 1, 0, 0, 1 /* ALLOW_RENDER_TARGET */};
    const unsigned props[5] = {1, 0, 0, 1, 1};
    pass &= check("render target texture", ((committed_fn)SLOT(dev, 127))(dev, props, 8, &td, 0, 0, 0, 0, 0, resource_iid, (void**)&rt) == 0 && rt, 1);
    unsigned rh[8] = {2, 4, 0, 1, 0, 0, 0, 0};
    pass &= check("RTV heap", ((heap_create_fn)SLOT(dev, 14))(dev, rh, heap_iid, (void**)&rheap) == 0 && rheap, 1);
    if (!rt || !rheap) finish(0, 0);
    rtv_handle = ((handle_fn)SLOT(rheap, 9))(rheap);
    unsigned rtv[6] = {28, 4, 0, 0, 0, 0};
    ((void (*)(object*, const void*, const void*, unsigned long long))SLOT(dev, 20))(dev, rt, rtv, rtv_handle);
    /* Fixture memory below 4 GiB when possible (the pixel-shader table address is 32-bit): vertices
     * at +0, descriptor table at +0x1000, constant buffer at +0x2000. */
    unsigned char* mem = VirtualAlloc((void*)0x20000000, 0x10000, 0x3000, 4);
    if (!mem) mem = VirtualAlloc(0, 0x10000, 0x3000, 4);
    unsigned char* reserved = VirtualAlloc(0, 0x10000, 0x2000 /* MEM_RESERVE only */, 1);
    pass &= check("fixture memory", mem && reserved && ((unsigned long long)mem >> 32) == 0, 1);
    if (!mem) finish(0, 0);
    vertex* vtx = (vertex*)mem;
    const vertex v0 = {-0.5f, 0.5f, 0, {255, 0, 0, 255}, 0, 0}, v1 = {-0.5f, -0.5f, 0, {0, 255, 0, 255}, 0, 1},
                 v2 = {0.5f, -0.5f, 0, {0, 0, 255, 255}, 1, 1};
    vtx[0] = v0; vtx[1] = v1; vtx[2] = v2;
    unsigned* table = (unsigned*)(mem + 0x1000);
    unsigned long long cb_va = (unsigned long long)(mem + 0x2000);
    float* cb = (float*)(mem + 0x2000);
    cb[8] = 0.2f; cb[9] = 0.4f; cb[10] = 0.6f; cb[11] = 1.0f; /* offset 0x20 */
    table[0] = (unsigned)cb_va;
    table[1] = (unsigned)(cb_va >> 32) | (16u << 16);
    table[2] = 6; /* records of 16 bytes */
    table[3] = 0x0002403c;
    /* Pipelines: slot 57 (ISA graphics pipeline: root signature, blobs a b, then {code, meta} per
     * stage, pixel stage first) and slot 55 (the final pipeline over it). */
    static unsigned char blob_a[16] = {1}, blob_b[16] = {2}, meta[16] = {3};
    unsigned long long d[14] = {0, (unsigned long long)blob_a, 16, (unsigned long long)blob_b, 16,
                                (unsigned long long)rdna_ps, sizeof rdna_ps, (unsigned long long)meta, 16,
                                (unsigned long long)rdna_vs, sizeof rdna_vs, (unsigned long long)meta, 16, 0};
    object *isa = 0, *fin = 0;
    pass &= check("ISA graphics pipeline (slot 57)", ((pso_fn)SLOT(dev, 57))(dev, d, final_iid, (void**)&isa) == 0 && isa, 1);
    unsigned char state[0x140] = {0};
    pass &= check("final pipeline (slot 55)", isa && ((final_fn)SLOT(dev, 55))(dev, isa, 1, state, final_iid, (void**)&fin) == 0 && fin, 1);
    if (!fin) finish(0, 0);
    unsigned px[16], xy[16];
    unsigned pts[8][2] = {{0, 0}, {31, 31}, {10, 10}, {20, 12}, {12, 20}, {23, 23}, {8, 8}, {15, 15}};
    for (int i = 0; i < 8; ++i) { xy[2 * i] = pts[i][0]; xy[2 * i + 1] = pts[i][1]; }
    /* 1: clear to opaque blue, then draw: inside the rectangle the interpolated colors times the
     * constant buffer; outside, the clear color (the render pass loads, it does not clear). */
    for (int round = 0; round < 3; ++round) { /* repeated: imports are held by the recording and re-made after retirement */
    job j = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}};
    pass &= check("draw executes through the queue", run(&j, fin), 1);
    pass &= check("pixels readable", probe(rt, xy, 8, px) == 0, 1);
    int good = 1;
    for (int i = 0; i < 8; ++i) {
        unsigned want;
        const float fx = (float)pts[i][0] + 0.5f, fy = (float)pts[i][1] + 0.5f;
        if (fx < 8 || fx > 24 || fy < 8 || fy > 24) want = 0xffff0000; /* clear color blue: ABGR 0xffff0000 */
        else {
            const float b = (fx - 8) / 16, a = (fy - 8) / 16;
            const float r = (1 - a) * 0.2f, g = (a - b) * 0.4f, bl = b * 0.6f;
            want = (unsigned)unorm(r) | ((unsigned)unorm(g) << 8) | ((unsigned)unorm(bl) << 16) | (255u << 24);
        }
#ifdef RDNA_CONTROL_WRONG_CB
        if (i == 4) want ^= 0x00404040;
#endif
        if (!near_(px[i], want)) {
            put("pixel mismatch at index "); put_int(i); put(" got "); put_int((long)px[i]); put(" want "); put_int((long)want); put("\n");
            good = 0;
        }
    }
    pass &= check("rect list interpolation x constant buffer matches the oracle; load preserved outside", good, 1);
    Sleep(round == 1 ? 50 : 0);
    }
    /* 2 (negative): no root table set: the draw is refused, the clear color stays. */
    job n1 = {0, 0, (unsigned long long)mem, 1, {0, 1, 0, 1}};
    pass &= check("no root table: list still executes", run(&n1, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("no root table: draw refused, target keeps the clear color", near_(px[2], 0xff00ff00) && near_(px[0], 0xff00ff00), 1);
    /* 3 (negative): the table lies in memory that is reserved but not committed: not importable. */
    job n2 = {1, (unsigned long long)reserved + 0x100, (unsigned long long)mem, 1, {1, 0, 0, 1}};
    pass &= check("uncommitted table: list still executes", run(&n2, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("uncommitted table: draw refused", near_(px[2], 0xff0000ff), 1);
    /* 4 (negative): the vertex buffer lies in uncommitted memory. */
    job n3 = {1, (unsigned long long)table, (unsigned long long)reserved, 1, {1, 1, 0, 1}};
    pass &= check("uncommitted vertex buffer: list still executes", run(&n3, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("uncommitted vertex buffer: draw refused", near_(px[2], 0xff00ffff), 1);
    /* Arena exhaustion and recycling. Every draw takes 64 bytes; 16 chunks of 64 draws. The
     * pause lets the retirement worker return the chunks of earlier submissions. */
    job a = {1, (unsigned long long)table, (unsigned long long)mem, 1, {0, 0, 1, 1}, 1023, 0};
    Sleep(200);
    pass &= check("1023 draws then a visible one: executes", run(&a, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("draw 1024 of 1024 still has arena memory (visible)", !near_(px[2], 0xffff0000), 1);
    a.filler = 1024;
    Sleep(200);
    pass &= check("1024 draws then a visible one: executes", run(&a, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("arena exhausted: draw 1025 refused, clear colour kept", near_(px[2], 0xffff0000), 1);
    a.filler = 0;
    Sleep(200);
    pass &= check("after retirement: executes", run(&a, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("chunks returned at retirement (visible again)", !near_(px[2], 0xffff0000), 1);
    job abandoned = {1, (unsigned long long)table, (unsigned long long)mem, 0, {0, 0, 1, 1}, 1023, 1};
    Sleep(200);
    pass &= check("full arena recorded and never submitted", run(&abandoned, fin), 1);
    pass &= check("after releasing the unsubmitted list: executes", run(&a, fin), 1);
    probe(rt, xy, 8, px);
    pass &= check("chunks of an unsubmitted list returned (visible)", !near_(px[2], 0xffff0000), 1);
    finish(1, pass);
}
