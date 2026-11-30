/* RDNA2 compute at Dispatch through d3d12_xs (RAI-14): title-ABI kernels (dispatch_w32.s /
 * dispatch_w64.s) as console slot 67 pipelines with the title's register and metadata blob
 * layouts, a descriptor table in a title-address heap (the table-pointer user SGPR is the
 * descriptor-table root argument), SetDescriptorHeaps (32), SetPipelineState (25),
 * SetComputeRootSignature (33), SetComputeRootDescriptorTable (35), Dispatch (14), Close,
 * ExecuteCommandLists, a fence. The GPU's outputs must equal the CPU interpreter's
 * (dispatch_oracle.cpp, which also checks them against the closed form) word for word.
 * Negative cases: refused dispatches leave the outputs untouched (the table's root parameter not
 * set, a UAV whose
 * descriptor bytes are zero without a null view, a tiled T#); a null UAV view is honoured
 * (stores dropped, the rest runs). Variants: DISPATCH_FLAG_OFF (D3D12XS_RDNA_COMPUTE unset: every
 * dispatch refused), DISPATCH_CONTROL (a perturbed oracle: must fail). Freestanding PE caller. */
#include <stdint.h>

#include "../../fixtures/runtime/tls/common.h"
__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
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
typedef int (*queue_fn)(object*, const queue_desc*, const void*, void**);
typedef int (*fence_create_fn)(object*, unsigned long long, unsigned, const void*, void**);
typedef int (*alloc_create_fn)(object*, unsigned, const void*, void**);
typedef int (*list_create_fn)(object*, const void*, object*, void*, const void*, void**);
typedef int (*close_fn)(object*);
typedef void (*exec_fn)(object*, unsigned, object**);
typedef int (*qsignal_fn)(object*, object*, unsigned long long);
typedef int (*wait_fn)(object*, unsigned long long, HANDLE);
typedef int (*heap_create_fn)(object*, const void*, const void*, void**);
typedef unsigned long long (*handle_fn)(object*);
typedef int (*pso_fn)(object*, const void*, const void*, void**);
typedef int (*serialize_fn)(const void*, object**, object**);
typedef void* (*blob_ptr_fn)(object*);
typedef unsigned long long (*blob_size_fn)(object*);
typedef int (*rootsig_fn)(object*, unsigned, const void*, unsigned long long, const void*, void**);
#include "dispatch_oracle.h"
static const unsigned char list_iid[16] = {0x90, 0x78, 0x82, 0xc3, 0x24, 0x40, 0x4c, 0x47, 0x98, 0xcf, 0x64, 0x5b, 0x51, 0xdc, 0x48, 0x74};
static const unsigned char allocator_iid[16] = {0xe4, 0xde, 0x02, 0x61, 0x59, 0xaf, 0x09, 0x4b, 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24};
static const unsigned char fence_iid[16] = {0xcf, 0x3d, 0x75, 0x0a, 0xd8, 0xc4, 0x91, 0x4b, 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76};
static const unsigned char device_iid[16] = {0x44, 0xc3, 0x05, 0x54, 0x57, 0xd4, 0x4e, 0x44, 0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39};
static const unsigned char queue_iid[16] = {0xa6, 0x70, 0xc8, 0x0e, 0x7e, 0x5d, 0x22, 0x4c, 0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed};
static const unsigned char heap_iid[16] = {0x1d, 0x47, 0xfb, 0x8e, 0x6c, 0x61, 0x49, 0x4f, 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51};
static const unsigned char rootsig_iid[16] = {0x66, 0x6b, 0x4a, 0xc5, 0xdf, 0x72, 0xe8, 0x4e, 0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14};
static const unsigned char pso_iid[16] = {0xf3, 0x30, 0x5a, 0x76, 0x24, 0xf6, 0x6f, 0x4c, 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45};
int _fltused;
void* memcpy(void* dst, const void* src, unsigned long long n) {
    unsigned char* d = dst;
    const unsigned char* s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}
#define SLOT(o, i) ((o)->vtable[i])
#define SENTINEL 0xdeadbeefu

static object *dev, *queue, *fence, *heap, *rs;
static unsigned long long other_table; /* root parameter 0 (the program reads parameter 1, as 311b9e5f) */
static unsigned long long fence_value;
static unsigned *out, *in, *image; /* fixture memory: outputs, inputs, the linear image */
static unsigned char* heap_mem;    /* the heap's title memory: 32-byte descriptors */

static void v_sharp(unsigned* w, const void* base, unsigned bytes) {
    const unsigned long long a = (unsigned long long)base;
    w[0] = (unsigned)a;
    w[1] = (unsigned)(a >> 32) & 0xffff;
    w[2] = bytes;
    w[3] = 0x3002403c; /* OOB_SELECT 3: raw range check */
}
static void t_sharp(unsigned* w, const void* base, unsigned width, unsigned height, unsigned sw_mode) {
    const unsigned long long a = (unsigned long long)base >> 8;
    w[0] = (unsigned)a;
    w[1] = (unsigned)((a >> 32) & 0xff) | (20u << 20) | (((width - 1) & 3) << 30);
    w[2] = ((width - 1) >> 2) | ((height - 1) << 14);
    w[3] = (4u | (5u << 3) | (6u << 6) | (7u << 9)) | (sw_mode << 20) | (9u << 28);
    w[4] = w[5] = w[6] = w[7] = 0;
}
/* Descriptor table of 3 entries at heap slot `first`: out V#, in V#, image T#. */
static void write_table(unsigned first, unsigned image_sw_mode, int image_zero) {
    unsigned* t = (unsigned*)(heap_mem + 32 * first);
    memset(t, 0, 96);
    v_sharp(t, out, DISPATCH_ELEMS * 32);
    v_sharp(t + 8, in, DISPATCH_ELEMS * 4);
    if (!image_zero)
        t_sharp(t + 16, image, DISPATCH_THREADS, DISPATCH_GROUPS, image_sw_mode);
}
static void reset_memory(void) {
    for (unsigned i = 0; i < DISPATCH_ELEMS * 8; ++i) out[i] = SENTINEL;
    for (unsigned i = 0; i < DISPATCH_ELEMS; ++i) { image[i] = SENTINEL; in[i] = dispatch_input(i); }
}

/* Records SetDescriptorHeaps, SetPipelineState, SetComputeRootSignature, root parameter 0 (a
 * table the program does not read), root parameter 1 = `table` (when not 0: the one the metadata
 * names, user SGPR s5), Dispatch(DISPATCH_GROUPS, 1, 1); executes and waits. */
static int run(object* pso, unsigned long long table) {
    object *al = 0, *l = 0;
    if (((alloc_create_fn)SLOT(dev, 9))(dev, 0, allocator_iid, (void**)&al) || !al) return 0;
    unsigned ld[4] = {0, 2, 1, 0};
    if (((list_create_fn)SLOT(dev, 73))(dev, ld, al, 0, list_iid, (void**)&l) || !l) return 0;
    object* heaps[1] = {heap};
    ((void (*)(object*, unsigned, object**))SLOT(l, 32))(l, 1, heaps);
    ((void (*)(object*, object*))SLOT(l, 25))(l, pso);
    ((void (*)(object*, object*))SLOT(l, 33))(l, rs);
    ((void (*)(object*, unsigned, unsigned long long))SLOT(l, 35))(l, 0, other_table);
    if (table) ((void (*)(object*, unsigned, unsigned long long))SLOT(l, 35))(l, 1, table);
    ((void (*)(object*, unsigned, unsigned, unsigned))SLOT(l, 14))(l, DISPATCH_GROUPS, 1, 1);
    if (((close_fn)SLOT(l, 9))(l)) return 0;
    ((exec_fn)SLOT(queue, 10))(queue, 1, &l);
    ++fence_value;
    if (((qsignal_fn)SLOT(queue, 14))(queue, fence, fence_value)) return 0;
    if (((wait_fn)SLOT(fence, 9))(fence, fence_value, 0)) return 0;
    ((refcount_fn)SLOT(l, 2))(l);
    ((refcount_fn)SLOT(al, 2))(al);
    return 1;
}

/* Outputs equal to the interpreter's (`image_dropped`: the image untouched instead). */
static int matches(const unsigned* want_out, const unsigned* want_image, int image_dropped) {
    unsigned bad = 0;
    for (unsigned i = 0; i < DISPATCH_ELEMS * 8; ++i) {
        unsigned want = want_out[i];
#ifdef DISPATCH_CONTROL
        if (i == 8 * 83 + 3) want ^= 1u;
#endif
        if (out[i] != want && bad++ < 6) {
            put("out word "); put_int((long)i); put(" GPU "); put_int((long)out[i]); put(" interpreter "); put_int((long)want); put("\n");
        }
    }
    for (unsigned i = 0; i < DISPATCH_ELEMS; ++i) {
        const unsigned want = image_dropped ? SENTINEL : want_image[i];
        if (image[i] != want && bad++ < 6) {
            put("image texel "); put_int((long)i); put(" GPU "); put_int((long)image[i]); put(" want "); put_int((long)want); put("\n");
        }
    }
    return bad == 0;
}
static int untouched(void) {
    for (unsigned i = 0; i < DISPATCH_ELEMS * 8; ++i) if (out[i] != SENTINEL) return 0;
    for (unsigned i = 0; i < DISPATCH_ELEMS; ++i) if (image[i] != SENTINEL) return 0;
    return 1;
}

static object* make_pipeline(const unsigned* a, const unsigned* code, unsigned long long code_bytes) {
    static const unsigned blob_b[5] = {0x12345678, 3, 0, 0, 0};
    unsigned long long d[9] = {(unsigned long long)rs, (unsigned long long)a, 28, (unsigned long long)blob_b, 20,
                               (unsigned long long)code, code_bytes, (unsigned long long)dispatch_meta, sizeof dispatch_meta};
    object* pso = 0;
    return ((pso_fn)SLOT(dev, 67))(dev, d, pso_iid, (void**)&pso) == 0 ? pso : 0;
}

void start(void) {
#ifndef DISPATCH_FLAG_OFF
    SetEnvironmentVariableA("D3D12XS_RDNA_COMPUTE", "1");
#endif
    void* dll = LoadLibraryW(L"d3d12_xs.dll");
    create_fn create = dll ? (create_fn)GetProcAddress(dll, "D3D12XboxCreateDevice") : 0;
    serialize_fn ser = dll ? (serialize_fn)GetProcAddress(dll, "D3D12SerializeVersionedRootSignature") : 0;
    if (!create || !ser) finish(0, 0);
    unsigned params[24] = {0x20004, 0, 0x100000};
    int hr = create(0, params, device_iid, (void**)&dev);
    if (hr == (int)0x80004005) { put("SKIP: no usable Vulkan device\n"); flush(); ExitProcess(77); }
    int pass = check("device created", hr == 0 && dev != 0, 1);
    if (!dev) finish(0, 0);
    queue_desc qd = {0, 0, 0, 0};
    pass &= check("queue and fence", ((queue_fn)SLOT(dev, 8))(dev, &qd, queue_iid, (void**)&queue) == 0 &&
                  ((fence_create_fn)SLOT(dev, 36))(dev, 0, 0, fence_iid, (void**)&fence) == 0, 1);
    /* Title-address memory below 4 GiB (the table pointer is a 32-bit SGPR): the heap's 16
     * descriptors at +0, outputs at +0x1000, inputs at +0x3000, the image at +0x4000. */
    unsigned char* mem = VirtualAlloc((void*)0x30000000, 0x10000, 0x3000, 4);
    if (!mem) mem = VirtualAlloc(0, 0x10000, 0x3000, 4);
    pass &= check("fixture memory below 4 GiB", mem && ((unsigned long long)mem >> 32) == 0, 1);
    if (!mem) finish(0, 0);
    heap_mem = mem;
    out = (unsigned*)(mem + 0x1000);
    in = (unsigned*)(mem + 0x3000);
    image = (unsigned*)(mem + 0x4000);
    /* Shader-visible CBV/SRV/UAV heap over that memory (console desc: address and size after the
     * public fields). */
    unsigned long long hd[4] = {0 | (16ull << 32), 1 /* shader visible */, (unsigned long long)mem, 0x1000};
    pass &= check("title-address descriptor heap", ((heap_create_fn)SLOT(dev, 14))(dev, hd, heap_iid, (void**)&heap) == 0 && heap, 1);
    if (!heap) finish(0, 0);
    const unsigned long long gpu = ((handle_fn)SLOT(heap, 10))(heap);
    pass &= check("heap GPU handle is the title address", gpu == (unsigned long long)mem, 1);
    other_table = gpu + 32 * 15;
    /* Root signature: two descriptor tables as the title's 311b9e5f dispatches set them; the
     * program's metadata names parameter 1 (UAV u6, SRV t0, UAV u7 space 4) in user SGPR s5. */
    unsigned ranges0[6] = {0, 1, 1, 0, 0, 0};
    unsigned ranges[18] = {1, 1, 6, 4, 0, 0, 0, 1, 0, 0, 0, 1, 1, 1, 7, 4, 0, 2};
    struct { unsigned type; unsigned long long u[2]; unsigned vis; } rp[2];
    memset(rp, 0, sizeof rp);
    rp[0].type = 0; rp[0].u[0] = 1; rp[0].u[1] = (unsigned long long)ranges0;
    rp[1].type = 0; rp[1].u[0] = 3; rp[1].u[1] = (unsigned long long)ranges;
    struct { unsigned version; struct { unsigned np; const void* p; unsigned ns; const void* s; unsigned flags; } d; } vd =
        {2, {2, rp, 0, 0, 0}};
    object *blob = 0, *error = 0;
    pass &= check("root signature serialized", ser(&vd, &blob, &error) == 0 && blob, 1);
    if (!blob) finish(0, 0);
    pass &= check("root signature created",
                  ((rootsig_fn)SLOT(dev, 16))(dev, 0, ((blob_ptr_fn)SLOT(blob, 3))(blob), ((blob_size_fn)SLOT(blob, 4))(blob),
                                              rootsig_iid, (void**)&rs) == 0 && rs, 1);
    if (!rs) finish(0, 0);
    object* w32 = make_pipeline(dispatch_w32_a, dispatch_w32_code, sizeof dispatch_w32_code);
    object* w64 = make_pipeline(dispatch_w64_a, dispatch_w64_code, sizeof dispatch_w64_code);
    pass &= check("ISA compute pipelines (slot 67, wave32 and wave64)", w32 && w64, 1);
    if (!w32 || !w64) finish(0, 0);
    write_table(0, 0, 0);  /* slots 0..2: the good table */
    write_table(4, 0, 1);  /* slots 4..6: image descriptor zero, never a view */
    write_table(8, 1, 0);  /* slots 8..10: image T# tiled (SW mode 1) */
    write_table(12, 0, 1); /* slots 12..14: image a null UAV view */
    {
        unsigned uav[10] = {42 /* R32_UINT */, 4 /* TEXTURE2D */};
        ((void (*)(object*, void*, void*, const void*, unsigned long long))SLOT(dev, 19))(dev, 0, 0, uav, gpu + 32 * 14);
    }
#ifdef DISPATCH_FLAG_OFF
    reset_memory();
    pass &= check("flag off: wave32 list executes", run(w32, gpu), 1);
    pass &= check("flag off: dispatch refused, outputs untouched", untouched(), 1);
#else
    for (int round = 0; round < 2; ++round) { /* imports are re-made once the first recording retires */
        reset_memory();
        pass &= check("wave32 dispatch executes", run(w32, gpu), 1);
        pass &= check("wave32: GPU == interpreter (LDS, barriers, partial wave, TG word, V#, T#)",
                      matches(dispatch_w32_out, dispatch_w32_image, 0), 1);
        reset_memory();
        pass &= check("wave64 dispatch executes", run(w64, gpu), 1);
        pass &= check("wave64: GPU == interpreter (LDS, barriers, partial wave, TG word, V#, T#)",
                      matches(dispatch_w64_out, dispatch_w64_image, 0), 1);
    }
    reset_memory();
    pass &= check("null UAV view: dispatch executes", run(w32, gpu + 32 * 12), 1);
    pass &= check("null UAV view: stores to it dropped, the rest == interpreter",
                  matches(dispatch_w32_out, dispatch_w32_image, 1), 1);
    reset_memory();
    pass &= check("root parameter 1 not set (only 0): list executes", run(w32, 0), 1);
    pass &= check("root parameter 1 not set: dispatch refused, outputs untouched", untouched(), 1);
    reset_memory();
    pass &= check("zero UAV bytes without a null view: list executes", run(w64, gpu + 32 * 4), 1);
    pass &= check("zero UAV bytes without a null view: refused, outputs untouched", untouched(), 1);
    reset_memory();
    pass &= check("tiled T#: list executes", run(w32, gpu + 32 * 8), 1);
    pass &= check("tiled T#: refused, outputs untouched", untouched(), 1);
#endif
    ((refcount_fn)SLOT(w32, 2))(w32);
    ((refcount_fn)SLOT(w64, 2))(w64);
    finish(1, pass);
}
