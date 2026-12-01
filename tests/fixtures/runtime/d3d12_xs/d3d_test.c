/* Test of our d3d12_xs.dll under Wine, through Wine's vulkan-1.dll to the host driver (own
 * code, no CRT). Exit 0 PASS, 1 FAIL, 77 skip (no usable Vulkan: the device is not created). */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);

typedef struct object { void** vtable; } object;
typedef int (*create_fn)(void*, const void*, const void*, void**);
typedef struct { unsigned type, cpu_page, pool, creation_mask, visible_mask; } heap_props;
typedef heap_props* (*heap_fn)(heap_props*, object*, unsigned, unsigned);
typedef struct { unsigned type; int priority; unsigned flags, node_mask; } queue_desc;
typedef int (*queue_fn)(object*, const queue_desc*, const void*, void**);
typedef unsigned (*refcount_fn)(object*);
typedef int (*fence_create_fn)(object*, unsigned long long, unsigned, const void*, void**);
typedef unsigned long long (*completed_fn)(object*);
typedef int (*signal_fn)(object*, unsigned long long);
typedef int (*on_completion_fn)(object*, unsigned long long, HANDLE);
typedef int (*get_device_fn)(object*, const void*, void**);
typedef int (*alloc_create_fn)(object*, unsigned, const void*, void**);
typedef int (*reset_fn)(object*);
typedef int (*list_create_fn)(object*, const void*, object*, void*, const void*, void**);
typedef void (*sync_fn)(object*, unsigned long long, unsigned long long, unsigned long long, unsigned long long);
typedef unsigned (*type_fn)(object*);
typedef void (*mesh_fn)(object*, unsigned, unsigned, unsigned);
typedef void (*ei_fn)(object*, const void*, unsigned, void*, unsigned long long, void*, unsigned long long);
typedef void (*toggle_fn)(object*, unsigned, unsigned);
typedef void (*ctr_fn)(object*, const void*, unsigned, unsigned, unsigned, const void*, const void*, unsigned);
typedef struct { unsigned dim; unsigned long long align, width; unsigned height; unsigned short depth, mips;
                 unsigned format, count, quality, layout, flags; } res_desc;
typedef int (*placed_fn)(object*, unsigned long long, const res_desc*, unsigned, const void*, const void*, void**);
typedef unsigned long long (*gpuva_fn)(object*);
typedef int (*map_fn)(object*, unsigned, const void*, void**);
typedef res_desc* (*getdesc_fn)(object*, res_desc*); /* the title's order: this, return buffer */
/* {696442be-a72e-4059-bc79-5b5c98040fad} */
static const unsigned char resource_iid[16] = {0xbe, 0x42, 0x64, 0x69, 0x2e, 0xa7, 0x59, 0x40,
                                               0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad};
static unsigned char backing[65536];
__declspec(dllimport) void* VirtualAlloc(void*, unsigned long long, DWORD, DWORD);
typedef void (*exec_fn)(object*, unsigned, object**);
typedef int (*qsignal_fn)(object*, object*, unsigned long long);
typedef void (*copy_fn)(object*, object*, unsigned long long, object*, unsigned long long, unsigned long long);
typedef int (*list_reset_fn)(object*, object*, void*);
typedef int (*heap_create_fn)(object*, const unsigned*, const void*, void**);
typedef unsigned long long (*handle_fn)(object*);
typedef unsigned* (*heapdesc_fn)(unsigned*, object*);
typedef unsigned* (*heapdesc_this_first_fn)(object*, unsigned*);
/* {8efb471d-616c-4f49-90f7-127bb763fa51} */
static const unsigned char heap_iid[16] = {0x1d, 0x47, 0xfb, 0x8e, 0x6c, 0x61, 0x49, 0x4f,
                                           0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51};
/* {c3827890-4024-474c-98cf-645b51dc4874} */
static const unsigned char list_iid[16] = {0x90, 0x78, 0x82, 0xc3, 0x24, 0x40, 0x4c, 0x47,
                                           0x98, 0xcf, 0x64, 0x5b, 0x51, 0xdc, 0x48, 0x74};
/* {6102dee4-af59-4b09-b999-b44d73f09b24} */
static const unsigned char allocator_iid[16] = {0xe4, 0xde, 0x02, 0x61, 0x59, 0xaf, 0x09, 0x4b,
                                                0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24};
/* {0a753dcf-c4d8-4b91-adf6-be5a60d95a76} */
static const unsigned char fence_iid[16] = {0xcf, 0x3d, 0x75, 0x0a, 0xd8, 0xc4, 0x91, 0x4b,
                                            0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76};

/* {5405c344-d457-444e-b4dd-2366e45aee39}, {0ec870a6-5d7e-4c22-8cfc-5baae07616ed} */
static const unsigned char device_iid[16] = {0x44, 0xc3, 0x05, 0x54, 0x57, 0xd4, 0x4e, 0x44,
                                             0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39};
static const unsigned char queue_iid[16] = {0xa6, 0x70, 0xc8, 0x0e, 0x7e, 0x5d, 0x22, 0x4c,
                                            0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed};

static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }

void start(void) {
    static const unsigned short name[] = {'d', '3', 'd', '1', '2', '_', 'x', 's', '.', 'd', 'l', 'l', 0};
    void* dll = LoadLibraryW(name);
    create_fn create = dll ? (create_fn)GetProcAddress(dll, "D3D12XboxCreateDevice") : 0;
    int pass = ok("v1 d3d12_xs.dll loaded", create != 0);
    if (!create) finish(1, 0);
    unsigned params[24] = {0x20004, 0, 0x100000};
    object* dev = 0;
    const int hr = create(0, params, device_iid, (void**)&dev);
    if (hr == (int)0x80004005) { put("SKIP: no usable Vulkan device\n"); flush(); ExitProcess(77); }
    pass &= ok("v2 device created over Vulkan", hr == 0 && dev != 0);
    if (!dev) finish(1, 0);
    heap_props hp = {0};
    heap_props* back = ((heap_fn)dev->vtable[26])(&hp, dev, 1, 2);
    pass &= ok("v3 GetCustomHeapProperties(UPLOAD) returns the buffer", back == &hp);
    pass &= ok("v3 UPLOAD -> CUSTOM, WRITE_COMBINE, L0, masks 1",
               hp.type == 4 && hp.cpu_page == 2 && hp.pool == 1 && hp.creation_mask == 1 && hp.visible_mask == 1);
    queue_desc qd = {0, 0, 0, 1};
    object* q = 0;
    pass &= ok("v4 CreateCommandQueue(DIRECT)", ((queue_fn)dev->vtable[8])(dev, &qd, queue_iid, (void**)&q) == 0 && q != 0);
    if (q) pass &= ok("v4 queue Release -> 0", ((refcount_fn)q->vtable[2])(q) == 0);
    object* f = 0;
    pass &= ok("v5 CreateFence(0)", ((fence_create_fn)dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&f) == 0 && f != 0);
    if (f) {
        void** v = f->vtable;
        pass &= ok("v5 completed value starts at 0", ((completed_fn)v[8])(f) == 0);
        pass &= ok("v6 Signal(5)", ((signal_fn)v[10])(f, 5) == 0 && ((completed_fn)v[8])(f) == 5);
        pass &= ok("v6 Signal(3) after 5 refused", ((signal_fn)v[10])(f, 3) == (int)0x80070057);
        HANDLE e = event();
        pass &= ok("v7 event for a reached value is set at once",
                   ((on_completion_fn)v[9])(f, 5, e) == 0 && WaitForSingleObject(e, 0) == 0);
        HANDLE e2 = event();
        pass &= ok("v8 event for a future value is not set yet",
                   ((on_completion_fn)v[9])(f, 7, e2) == 0 && WaitForSingleObject(e2, 50) != 0);
        ((signal_fn)v[10])(f, 7);
        pass &= ok("v8 event set after Signal(7)", WaitForSingleObject(e2, TIMEOUT_MS) == 0);
        pass &= ok("v9 null event: blocking wait on a reached value", ((on_completion_fn)v[9])(f, 7, 0) == 0);
        object* d = 0;
        pass &= ok("v10 GetDevice returns the device", ((get_device_fn)v[7])(f, device_iid, (void**)&d) == 0 && d == dev);
        pass &= ok("v11 fence Release -> 0", ((refcount_fn)v[2])(f) == 0);
        CloseHandle(e);
        CloseHandle(e2);
    }
    object* al = 0;
    pass &= ok("v12 CreateCommandAllocator(DIRECT)", ((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&al) == 0 && al != 0);
    if (al) {
        pass &= ok("v12 allocator Reset", ((reset_fn)al->vtable[8])(al) == 0);
        unsigned desc[4] = {0, 2, 1, 0};
        object* l = 0;
        pass &= ok("v13 console CreateCommandList", ((list_create_fn)dev->vtable[73])(dev, desc, al, 0, list_iid, (void**)&l) == 0 && l != 0);
        if (l) {
            const unsigned long long* raw = (const unsigned long long*)l;
            pass &= ok("v13 inline put (+0x18) and limit (+0x28) are zero", raw[3] == 0 && raw[5] == 0);
            pass &= ok("v13 GetType is DIRECT", ((type_fn)l->vtable[8])(l) == 0);
            ((sync_fn)l->vtable[132])(l, 0x700000, 0, 0, 0xffffffffff00ull);
            ((sync_fn)l->vtable[131])(l, 0xc3c0, 0x80020000, 0, 0xffffffffff00ull);
            /* Slot 129, the title's mesh dispatch (exe+0x14555e640: count, 1, 1; boot m1a) is
             * refused, not a stub that ends the process; the list still closes. */
            ((mesh_fn)l->vtable[129])(l, 0x5c, 1, 1);
            pass &= ok("v14 mesh dispatch (slot 129) returns", 1);
            /* Slot 85, the title's CopyTextureRegion form (exe+0x1404f49b7, boot m1c): decoded and
             * logged, not recorded yet; it must return (a stub ended the process). */
            {
                unsigned long long dst_loc[6] = {0}, src_loc[6] = {0};
                ((ctr_fn)l->vtable[85])(l, dst_loc, 0, 0, 0, src_loc, 0, 0);
                pass &= ok("v14 CopyTextureRegion (slot 85) returns", 1);
            }
            /* Slot 86, the title's CopyResource form (exe+0x1404f4b4c, boot a2): (dst, src, 0); with
             * unknown resources it is logged, not recorded; it must return (a stub ended the process). */
            {
                typedef void (*cr_fn)(object*, void*, void*, unsigned);
                ((cr_fn)l->vtable[86])(l, 0, 0, 0);
                pass &= ok("v14 CopyResource (slot 86) returns", 1);
            }
            /* Slot 148, XboxBvhBuilder.dll's transient memory (+0x20ec9, boot a9): n * 40 bytes
             * aligned to 16; writable, aligned, distinct per call (null makes the caller throw). */
            {
                typedef void* (*tm_fn)(object*, unsigned long long, unsigned long long, void*);
                unsigned char* m1 = (unsigned char*)((tm_fn)l->vtable[148])(l, 0x280, 0x10, 0);
                unsigned char* m2 = (unsigned char*)((tm_fn)l->vtable[148])(l, 0x28, 0x100, 0);
                int good = m1 && m2 && ((unsigned long long)m1 & 0xf) == 0 && ((unsigned long long)m2 & 0xff) == 0 &&
                           (m2 >= m1 + 0x280 || m2 + 0x28 <= m1);
                if (good) {
                    m1[0] = 1; m1[0x27f] = 2; m2[0x27] = 3;
                    good = m1[0] == 1 && m1[0x27f] == 2 && m2[0x27] == 3;
                }
                pass &= ok("v14 transient memory (slot 148): aligned, writable, disjoint", good);
            }
            /* Slot 28, the title's query end (exe+0x144f55040, boot a12): (heap, type, index); with a
             * heap that is not a query heap it is logged, not recorded; it must return. */
            {
                typedef void (*eq_fn)(object*, void*, unsigned, unsigned);
                ((eq_fn)l->vtable[28])(l, 0, 0, 0);
                pass &= ok("v14 query end (slot 28) returns", 1);
            }
            /* Slot 101 (2, 1) / (2, 0), the title's toggle around batches of 3+ clears: ignored. */
            ((toggle_fn)l->vtable[101])(l, 2, 1);
            ((toggle_fn)l->vtable[101])(l, 2, 0);
            pass &= ok("v14 clear-batch toggle (slot 101) returns", 1);
            /* Slot 61, the title's ExecuteIndirect (exe+0x14248cbba, boot m1g): refused, not a stub. */
            ((ei_fn)l->vtable[61])(l, 0, 1, 0, 0, 0, 0);
            pass &= ok("v14 ExecuteIndirect (slot 61) returns", 1);
            pass &= ok("v14 Close", ((reset_fn)l->vtable[9])(l) == 0);
            pass &= ok("v14 second Close fails", ((reset_fn)l->vtable[9])(l) != 0);
            /* A sync after Close must record nothing (the T2 negative control removes this guard). */
            ((sync_fn)l->vtable[132])(l, 0x700000, 0, 0, 0xffffffffff00ull);
            pass &= ok("v14 list Release -> 0", ((refcount_fn)l->vtable[2])(l) == 0);
        }
        pass &= ok("v12 allocator Release -> 0", ((refcount_fn)al->vtable[2])(al) == 0);
    }
    res_desc rd = {1, 0, sizeof backing, 1, 1, 1, 0, 1, 0, 1, 0};
    object* res = 0;
    const unsigned long long at = (unsigned long long)backing;
    pass &= ok("v15 placed resource at a test-owned address", ((placed_fn)dev->vtable[133])(dev, at, &rd, 0xffffffffu, 0, resource_iid, (void**)&res) == 0 && res);
    if (res) {
        void* mapped = 0;
        pass &= ok("v15 GetGPUVirtualAddress is the address", ((gpuva_fn)res->vtable[11])(res) == at);
        pass &= ok("v15 Map returns the address", ((map_fn)res->vtable[8])(res, 0, 0, &mapped) == 0 && mapped == (void*)backing);
        res_desc back = {0};
        pass &= ok("v15 GetDesc (this, return buffer) copies the desc",
                   ((getdesc_fn)res->vtable[10])(res, &back) == &back && back.dim == 1 && back.width == sizeof backing && back.layout == 1);
        /* Regression (boot s13): GetDesc with its arguments swapped overwrote the resource object;
         * the object must still answer afterwards. */
        pass &= ok("v15 the resource is intact after GetDesc", ((gpuva_fn)res->vtable[11])(res) == at &&
                   ((getdesc_fn)res->vtable[10])(res, &back) == &back && back.width == sizeof backing);
        pass &= ok("v15 resource Release -> 0", ((refcount_fn)res->vtable[2])(res) == 0);
    }
    unsigned hd[8] = {0, 1024, 1, 1, 0, 0, 0, 0}; /* console desc: address 0 -> the heap allocates */
    object* heap = 0;
    pass &= ok("v16 CreateDescriptorHeap(1024 views)", ((heap_create_fn)dev->vtable[14])(dev, hd, heap_iid, (void**)&heap) == 0 && heap);
    if (heap) {
        const unsigned long long cpu = ((handle_fn)heap->vtable[9])(heap); /* 8-byte struct in rax */
        const unsigned long long gpu = ((handle_fn)heap->vtable[10])(heap);
        pass &= ok("v16 CPU and GPU handles are the same address", cpu != 0 && cpu == gpu);
        ((unsigned char*)cpu)[1024 * 32 - 1] = 0x5a; /* the last byte of the last descriptor */
        unsigned back[4] = {9, 9, 9, 9};
        ((heapdesc_fn)heap->vtable[8])(back, heap);
        pass &= ok("v16 GetDesc copies the desc", back[0] == 0 && back[1] == 1024 && back[2] == 1);
        unsigned back2[4] = {9, 9, 9, 9};
        ((heapdesc_this_first_fn)heap->vtable[8])(heap, back2);
        pass &= ok("v16 GetDesc in the other order copies it too, heap intact",
                   back2[1] == 1024 && ((handle_fn)heap->vtable[9])(heap) == cpu);
        pass &= ok("v16 heap Release -> 0", ((refcount_fn)heap->vtable[2])(heap) == 0);
    }
    /* Console desc with the title's own memory: the heap must start exactly there. */
    unsigned long long at2 = (unsigned long long)backing;
    unsigned hx[8] = {1, 256, 1, 1, (unsigned)at2, (unsigned)(at2 >> 32), sizeof backing, 0};
    object* heap2 = 0;
    pass &= ok("v17 heap over title memory", ((heap_create_fn)dev->vtable[14])(dev, hx, heap_iid, (void**)&heap2) == 0 && heap2);
    if (heap2) {
        pass &= ok("v17 heap start is the title's address", ((handle_fn)heap2->vtable[9])(heap2) == at2);
        pass &= ok("v17 heap Release -> 0 (memory stays the title's)", ((refcount_fn)heap2->vtable[2])(heap2) == 0);
        backing[0] = 1; /* still writable: not freed */
    }
    /* Regression (boot sig41): a non-shader-visible heap whose console address field holds
       garbage (0xb) allocates its own memory instead of using that address. */
    unsigned hg[8] = {0, 64, 0, 1, 0xb, 0, 0, 0};
    object* heapg = 0;
    pass &= ok("v17 heap with a garbage address field (flags 0)", ((heap_create_fn)dev->vtable[14])(dev, hg, heap_iid, (void**)&heapg) == 0 && heapg);
    if (heapg) {
        unsigned char* start = (unsigned char*)((handle_fn)heapg->vtable[9])(heapg);
        pass &= ok("v17 ... ignores it: the heap start is its own, writable memory", start != (unsigned char*)0xb && start != 0);
        if (start) start[64 * 32 - 1] = 1;
        ((refcount_fn)heapg->vtable[2])(heapg);
    }
    /* v18 CreateShaderResourceView(null resource, desc, dest) on a view heap over test memory:
       the destination slot's 32 guest bytes become zero (null descriptor, ADR-0001) and the
       neighbouring slots stay untouched. */
    {
        static unsigned char views[32 * 8];
        for (unsigned i = 0; i < sizeof views; ++i)
            views[i] = 0xAB;
        unsigned long long at3 = (unsigned long long)views;
        unsigned hv[8] = {0, 8, 1, 1, (unsigned)at3, (unsigned)(at3 >> 32), sizeof views, 0};
        object* heap3 = 0;
        pass &= ok("v18 view heap over test memory", ((heap_create_fn)dev->vtable[14])(dev, hv, heap_iid, (void**)&heap3) == 0 && heap3);
        if (heap3) {
            /* D3D12_SHADER_RESOURCE_VIEW_DESC: R8G8B8A8_UNORM, TEXTURE2D, default mapping. */
            unsigned srv[10] = {28, 4, 0x1688, 0, 0, 1, 0, 0, 0, 0};
            ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[18])(dev, 0, srv, at3 + 3 * 32);
            int zero = 1, kept = 1;
            for (unsigned i = 0; i < 32; ++i)
                zero &= views[3 * 32 + i] == 0;
            for (unsigned i = 0; i < 32; ++i)
                kept &= views[2 * 32 + i] == 0xAB && views[4 * 32 + i] == 0xAB;
            pass &= ok("v18 null SRV: destination slot bytes are zero", zero);
            pass &= ok("v18 null SRV: neighbouring slots unchanged", kept);
            /* D3D12_UNORDERED_ACCESS_VIEW_DESC: R32_UINT, BUFFER. */
            unsigned uav[10] = {42, 1, 0, 0, 16, 0, 0, 0, 0, 0};
            ((void (*)(object*, const void*, const void*, const void*, unsigned long long))dev->vtable[19])(dev, 0, 0, uav, at3 + 5 * 32);
            zero = 1;
            for (unsigned i = 0; i < 32; ++i)
                zero &= views[5 * 32 + i] == 0 && views[4 * 32 + i] == 0xAB && views[6 * 32 + i] == 0xAB;
            pass &= ok("v18 null UAV: destination slot zero, neighbours unchanged", zero);
            /* Console slot 70: SRV of memory described by a resource desc (64x64 R8G8B8A8_UNORM
               Texture2D at the test buffer) and a view struct with the address at +0x28. */
            unsigned long long rd[7] = {3, 64, 64 | (1ull << 32) | (1ull << 48), 28 | (1ull << 32), 0, 0, 0};
            unsigned long long vx[8] = {28 | (4ull << 32), 0x1688, 0, 0, 0, (unsigned long long)backing, 0, 3ull << 32};
            for (unsigned i = 0; i < 32; ++i)
                views[6 * 32 + i] = 0xAB;
            ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[70])(dev, rd, vx, at3 + 6 * 32);
            zero = 1;
            for (unsigned i = 0; i < 32; ++i)
                zero &= views[6 * 32 + i] == 0 && views[5 * 32 + i] == 0 && views[7 * 32 + i] == 0xAB;
            pass &= ok("v18 SRV at address (slot 70): guest slot zero, neighbours unchanged", zero);
            /* Slot 70 with a buffer desc (the builder passes those too): a structured SRV
               (stride 64, 30 elements from element 1) gets its V#; with a 256-aligned 2D texture
               desc, its T#. */
            {
                const unsigned long long al = ((unsigned long long)backing + 255) & ~255ull;
                /* D3D12_RESOURCE_DESC: Dimension, Alignment, Width, Height | Depth << 32 | Mips << 48,
                   Format | SampleCount << 32, Quality | Layout << 32, Flags. */
                unsigned long long brd70[7] = {1, 0, sizeof backing, 1 | (1ull << 32) | (1ull << 48), 0 | (1ull << 32), 1ull << 32, 0};
                unsigned sv[16] = {0, 1, 0x1688, 0, 1, 0, 30, 64, 0, 0, (unsigned)al, (unsigned)(al >> 32), 0, 0, 0, 0};
                ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[70])(dev, brd70, sv, at3 + 0 * 32);
                const unsigned* w0 = (const unsigned*)(views + 0 * 32);
                const unsigned long long b0 = al + 64;
                pass &= ok("v18 slot 70 structured buffer: V#",
                           w0[0] == (unsigned)b0 && w0[1] == ((unsigned)((b0 >> 32) & 0xffff) | (64u << 16)) &&
                           w0[2] == 30 && w0[3] == 0x0002403cu);
                /* Console slot 71, slot 70's UAV twin (boot m1i: buffer desc + buffer UAV desc,
                   address at +0x28): the same structured buffer gets the same V#. */
                unsigned uv[16] = {0, 1, 1, 0, 30, 64, 0, 0, 0, 0, (unsigned)al, (unsigned)(al >> 32), 0, 0, 0, 0};
                ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[71])(dev, brd70, uv, at3 + 1 * 32);
                const unsigned* w1 = (const unsigned*)(views + 1 * 32);
                pass &= ok("v18 slot 71 (UAV at address) structured buffer: V#",
                           w1[0] == w0[0] && w1[1] == w0[1] && w1[2] == w0[2] && w1[3] == w0[3]);
                /* Layout 0x100 (linear): the layer's linear layout, SW_MODE 0. */
                unsigned long long trd[7] = {3, 0, 64, 64 | (1ull << 32) | (1ull << 48), 28 | (1ull << 32), 0x100ull << 32, 0};
                unsigned long long tvx[8] = {28 | (4ull << 32), 0x1688, 1ull << 32 /* MipLevels 1 */, 0, 0, al, 0, 3ull << 32};
                ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[70])(dev, trd, tvx, at3 + 2 * 32);
                const unsigned* w2 = (const unsigned*)(views + 2 * 32);
                pass &= ok("v18 slot 70 aligned Texture2D: T#",
                           w2[0] == (unsigned)(al >> 8) && w2[1] == ((unsigned)((al >> 40) & 0xff) | (56u << 20) | (3u << 30)) &&
                           w2[2] == ((63u >> 2) | (63u << 14) | (1u << 31)) && w2[3] == (0xfacu | (9u << 28)));
                /* Layout 0 (UNKNOWN), a 64 KiB placement: the console's SW_64KB_D (rt/texture_swizzle.hpp,
                   RAI-26), MAX_MIP 0 (one mip). */
                trd[5] = 0;
                ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[70])(dev, trd, tvx, at3 + 3 * 32);
                const unsigned* w3 = (const unsigned*)(views + 3 * 32);
                pass &= ok("v18 slot 70 Texture2D of a layout-0 resource: tiled T# (SW_64KB_D)",
                           w3[0] == (unsigned)(al >> 8) && w3[3] == (0xfacu | (10u << 20) | (9u << 28)) && w3[5] == 0);
            }
            /* Raw UAV of a placed buffer resource (the boot's first resource view). */
            res_desc brd = {1, 0, sizeof backing, 1, 1, 1, 0, 1, 0, 1, 0};
            object* buf = 0;
            pass &= ok("v18 placed buffer for a UAV", ((placed_fn)dev->vtable[133])(dev, (unsigned long long)backing, &brd, 0xffffffffu, 0, resource_iid, (void**)&buf) == 0 && buf);
            if (buf) {
                /* R32_TYPELESS, BUFFER, FirstElement 0, NumElements = width / 4, RAW. */
                unsigned raw[10] = {39, 1, 0, 0, sizeof backing / 4, 0, 0, 0, 1, 0};
                for (unsigned i = 0; i < 32; ++i)
                    views[7 * 32 + i] = 0xAB;
                ((void (*)(object*, const void*, const void*, const void*, unsigned long long))dev->vtable[19])(dev, buf, 0, raw, at3 + 7 * 32);
                /* The slot holds the RDNA2 V# (table 44): base, stride 0, records in bytes, the
                   title's word-3 template; the rest of the slot zero. */
                const unsigned* vs = (const unsigned*)(views + 7 * 32);
                const unsigned long long ba = (unsigned long long)backing;
                int vsharp = vs[0] == (unsigned)ba && vs[1] == (unsigned)((ba >> 32) & 0xffff) &&
                             vs[2] == sizeof backing && vs[3] == 0x0002403cu;
                zero = 1;
                for (unsigned i = 16; i < 32; ++i)
                    zero &= views[7 * 32 + i] == 0;
                for (unsigned i = 0; i < 32; ++i)
                    zero &= views[6 * 32 + i] == 0;
                pass &= ok("v18 raw buffer UAV: guest slot holds its V#, neighbours unchanged", vsharp && zero);
                /* A typed buffer view (R32_UINT, no stride): stride 4, records in elements. */
                unsigned typed[10] = {42, 1, 0, 0, sizeof backing / 4, 0, 0, 0, 0, 0};
                for (unsigned i = 0; i < 32; ++i)
                    views[1 * 32 + i] = 0xAB;
                ((void (*)(object*, const void*, const void*, const void*, unsigned long long))dev->vtable[19])(dev, buf, 0, typed, at3 + 1 * 32);
                const unsigned* ts = (const unsigned*)(views + 1 * 32);
                pass &= ok("v18 typed buffer UAV: V# with the element stride",
                           ts[0] == (unsigned)ba && ts[1] == ((unsigned)((ba >> 32) & 0xffff) | (4u << 16)) &&
                           ts[2] == sizeof backing / 4 && ts[3] == 0x0002403cu);
                pass &= ok("v18 placed buffer Release -> 0", ((refcount_fn)buf->vtable[2])(buf) == 0);
            }
            pass &= ok("v18 view heap Release -> 0", ((refcount_fn)heap3->vtable[2])(heap3) == 0);
        }
    }
    /* v19 GetResourceAllocationInfo (slot 25): 16-byte struct through the return buffer in
       rcx, `this` in rdx. The console's AMD tiled size (rt/resource_size.hpp): buffers to 64 KiB;
       a 256x256 RGBA8 texture without mips is its 128x128-block-aligned size; a small-resource
       request (Alignment 4096) gets 4 KiB only when mip 0 fits 16 4 KiB tiles (64x64 RGBA8: 2x2
       tiles of 32x32), else 64 KiB (256x256: 8x8 tiles); an invalid desc gives ~0. */
    {
        typedef unsigned long long* (*alloc_fn)(unsigned long long*, object*, unsigned, unsigned, const res_desc*);
        unsigned long long info[2] = {0, 0};
        res_desc b = {1, 0, 100000, 1, 1, 1, 0, 1, 0, 1, 0};
        pass &= ok("v19 allocation info returns the buffer", ((alloc_fn)dev->vtable[25])(info, dev, 0, 1, &b) == info);
        pass &= ok("v19 buffer: 128 KiB, 64 KiB aligned", info[0] == 131072 && info[1] == 65536);
        res_desc t = {3, 4096, 256, 256, 1, 1, 28, 1, 0, 0, 0};
        ((alloc_fn)dev->vtable[25])(info, dev, 0, 1, &t);
        pass &= ok("v19 256x256 RGBA8 asked with Alignment 4096 (small resource, 64 tiles): 256 KiB, 64 KiB aligned", info[0] == 262144 && info[1] == 65536);
        t.width = t.height = 64;
        ((alloc_fn)dev->vtable[25])(info, dev, 0, 1, &t);
        pass &= ok("v19 64x64 RGBA8 asked with Alignment 4096 (4 tiles): 16 KiB, 4 KiB aligned", info[0] == 16384 && info[1] == 4096);
        t.width = t.height = 256;
        t.align = 0;
        ((alloc_fn)dev->vtable[25])(info, dev, 0, 1, &t);
        pass &= ok("v19 the same with Alignment 0: 64 KiB aligned", info[0] == 262144 && info[1] == 65536);
        t.align = 4096;
        t.flags = 1; /* ALLOW_RENDER_TARGET */
        ((alloc_fn)dev->vtable[25])(info, dev, 0, 1, &t);
        pass &= ok("v19 a render target asking for 4096 still gets 64 KiB", info[1] == 65536);
        res_desc bad = {3, 0, 0, 256, 1, 1, 28, 1, 0, 0, 0};
        ((alloc_fn)dev->vtable[25])(info, dev, 0, 1, &bad);
        pass &= ok("v19 invalid desc: SizeInBytes = UINT64_MAX", info[0] == ~0ull);
        /* v20 committed resource (console slot 127, CreateCommittedResource3 shape). */
        typedef int (*committed_fn)(object*, const unsigned*, unsigned, const res_desc*, unsigned, const void*,
                                    const void*, unsigned, const void*, const void*, void**);
        const unsigned props[5] = {1, 0, 0, 1, 1};
        object* cr = 0;
        pass &= ok("v20 committed 256x256 RGBA8 texture", ((committed_fn)dev->vtable[127])(dev, props, 8, &t, 0, 0, 0, 0, 0, resource_iid, (void**)&cr) == 0 && cr);
        if (cr) {
            unsigned char* p = (unsigned char*)((gpuva_fn)cr->vtable[11])(cr);
            p[0] = 1; p[262143] = 2; /* the whole bound is writable */
            pass &= ok("v20 committed memory is 64 KiB aligned and writable", ((unsigned long long)p & 0xffff) == 0 && p[262143] == 2);
            /* Texture2D SRV of it (the boot's first texture view) into a title-memory heap: the slot
               holds the RDNA2 T# (table 45: address >> 8, 8_8_8_8 format 56, width / height - 1,
               resource level, dst_sel XYZW, 2D type), as the console GPU reads it. An integer (UINT) view
               (outside the encoder) leaves zeros, a null T#. */
            static unsigned char tv[32 * 3];
            for (unsigned i = 0; i < sizeof tv; ++i)
                tv[i] = 0xAB;
            unsigned th[8] = {0, 3, 1, 1, (unsigned)(unsigned long long)tv, (unsigned)((unsigned long long)tv >> 32), sizeof tv, 0};
            object* theap = 0;
            if (((heap_create_fn)dev->vtable[14])(dev, th, heap_iid, (void**)&theap) == 0 && theap) {
                unsigned srv2d[10] = {28, 4, 0x1688, 0, 0, 1, 0, 0, 0, 0};
                unsigned integer_view[10] = {30, 4, 0x1688, 0, 0, 1, 0, 0, 0, 0}; /* R8G8B8A8_UINT */
                ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[18])(dev, cr, srv2d, (unsigned long long)tv + 32);
                ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[18])(dev, cr, integer_view, (unsigned long long)tv + 64);
                const unsigned long long va = (unsigned long long)p >> 8;
                const unsigned want[8] = {(unsigned)va, (unsigned)((va >> 32) & 0xff) | (56u << 20) | (3u << 30),
                                          (255u >> 2) | (255u << 14) | (1u << 31), 0xfacu | (9u << 28), 0, 0, 0, 0};
                const unsigned* got = (const unsigned*)(tv + 32);
                int words = 1, z = 1, kept = 1;
                for (unsigned i = 0; i < 8; ++i)
                    words &= got[i] == want[i];
                for (unsigned i = 0; i < 32; ++i)
                    z &= tv[64 + i] == 0, kept &= tv[i] == 0xAB;
                pass &= ok("v20 Texture2D SRV of the committed texture: slot holds its T#", words);
                pass &= ok("v20 integer SRV (not encodable): null T#; neighbour slot kept", z && kept);
                ((refcount_fn)theap->vtable[2])(theap);
            }
            /* v20b texture UAVs (CreateUnorderedAccessView, slot 19) leave a storage T# (linear, one
               mip): a Texture3D UAV of a 32x32x8 R32_UINT texture (the title's compute programs write
               such a 3D texture through a table entry, RAI-14), a Texture2D UAV of the RGBA8 texture
               (the SRV's words), and a Texture1DArray UAV (outside the encoder: zeros). */
            res_desc vol = {4, 0, 32, 32, 8, 1, 42, 1, 0, 0, 4};
            object* vr = 0;
            static unsigned char uv[32 * 3] __attribute__((aligned(64)));
            for (unsigned i = 0; i < sizeof uv; ++i)
                uv[i] = 0xAB;
            unsigned uh[8] = {0, 3, 1, 1, (unsigned)(unsigned long long)uv, (unsigned)((unsigned long long)uv >> 32), sizeof uv, 0};
            object* uheap = 0;
            if (((committed_fn)dev->vtable[127])(dev, props, 8, &vol, 0, 0, 0, 0, 0, resource_iid, (void**)&vr) == 0 && vr &&
                ((heap_create_fn)dev->vtable[14])(dev, uh, heap_iid, (void**)&uheap) == 0 && uheap) {
                typedef void (*uav_fn)(object*, const void*, const void*, const void*, unsigned long long);
                const unsigned uav3d[10] = {42, 8, 0, 0, 0xffffffffu, 0, 0, 0, 0, 0};
                const unsigned uav2d[10] = {28, 4, 0, 0, 0, 0, 0, 0, 0, 0};
                const unsigned uav1da[10] = {42, 3, 0, 0, 1, 0, 0, 0, 0, 0};
                ((uav_fn)dev->vtable[19])(dev, vr, 0, uav3d, (unsigned long long)uv);
                ((uav_fn)dev->vtable[19])(dev, cr, 0, uav2d, (unsigned long long)uv + 32);
                ((uav_fn)dev->vtable[19])(dev, vr, 0, uav1da, (unsigned long long)uv + 64);
                const unsigned long long vva = ((gpuva_fn)vr->vtable[11])(vr) >> 8;
                const unsigned want3d[8] = {(unsigned)vva, (unsigned)((vva >> 32) & 0xff) | (20u << 20) | (3u << 30),
                                            (31u >> 2) | (31u << 14) | (1u << 31), 0x204u | (10u << 28), 7, 0, 0, 0};
                const unsigned long long cva = (unsigned long long)p >> 8;
                const unsigned want2d[8] = {(unsigned)cva, (unsigned)((cva >> 32) & 0xff) | (56u << 20) | (3u << 30),
                                            (255u >> 2) | (255u << 14) | (1u << 31), 0xfacu | (9u << 28), 0, 0, 0, 0};
                const unsigned* g3 = (const unsigned*)uv;
                const unsigned* g2 = (const unsigned*)(uv + 32);
                int w3 = 1, w2 = 1, z1 = 1;
                for (unsigned i = 0; i < 8; ++i)
                    w3 &= g3[i] == want3d[i], w2 &= g2[i] == want2d[i];
                for (unsigned i = 0; i < 32; ++i)
                    z1 &= uv[64 + i] == 0;
                pass &= ok("v20b Texture3D UAV of a 32x32x8 R32_UINT texture: slot holds its storage T#", w3);
                pass &= ok("v20b Texture2D UAV of the RGBA8 texture: the SRV's T# words", w2);
                pass &= ok("v20b Texture1DArray UAV (outside the encoder): null T#", z1);
                ((refcount_fn)uheap->vtable[2])(uheap);
            } else {
                pass &= ok("v20b 3D texture and UAV heap", 0);
            }
            if (vr)
                ((refcount_fn)vr->vtable[2])(vr);
            /* Views from a later mip / slice: a 64x64 RGBA8 texture with 7 mips and 4 slices. In the
               layer's linear layout (each subresource at a 256-byte multiple) mip 2 of slice 0 is at
               20480 and the slice stride is 22528 (computed by hand: 16384, 4096, 1024, 256, 64, 16,
               4 bytes per mip). Such a view is the standalone texture at its first subresource;
               an array view of part of the mip chain is refused (null T#). */
            res_desc mt = {3, 0, 64, 64, 4, 7, 28, 1, 0, 0x100, 0}; /* Layout 0x100: linear */
            object* mr = 0;
            static unsigned char mv[32 * 4] __attribute__((aligned(64))); /* heap addresses are 64-byte aligned */
            unsigned mh[8] = {0, 4, 1, 1, (unsigned)(unsigned long long)mv, (unsigned)((unsigned long long)mv >> 32), sizeof mv, 0};
            object* mheap = 0;
            if (((committed_fn)dev->vtable[127])(dev, props, 8, &mt, 0, 0, 0, 0, 0, resource_iid, (void**)&mr) == 0 && mr &&
                ((heap_create_fn)dev->vtable[14])(dev, mh, heap_iid, (void**)&mheap) == 0 && mheap) {
                const unsigned long long mp = ((gpuva_fn)mr->vtable[11])(mr);
                for (unsigned i = 0; i < sizeof mv; ++i)
                    mv[i] = 0xAB;
                unsigned mip2[10] = {28, 4, 0x1688, 0, 2, 2, 0, 0, 0, 0};                   /* Texture2D, mips 2-3 */
                unsigned slices[10] = {28, 5, 0x1688, 0, 0, 0xffffffffu, 2, 2, 0, 0};      /* 2DArray, slices 2-3 */
                unsigned partial[10] = {28, 5, 0x1688, 0, 1, 0xffffffffu, 1, 2, 0, 0};     /* slices 1-2 from mip 1 */
                typedef void (*srv_fn)(object*, const void*, const void*, unsigned long long);
                ((srv_fn)dev->vtable[18])(dev, mr, mip2, (unsigned long long)mv);
                ((srv_fn)dev->vtable[18])(dev, mr, slices, (unsigned long long)mv + 32);
                ((srv_fn)dev->vtable[18])(dev, mr, partial, (unsigned long long)mv + 64);
                const unsigned long long a2 = (mp + 20480) >> 8, as = (mp + 2 * 22528) >> 8;
                const unsigned want2[8] = {(unsigned)a2, (unsigned)((a2 >> 32) & 0xff) | (56u << 20) | (3u << 30),
                                           (15u >> 2) | (15u << 14) | (1u << 31), 0xfacu | (1u << 16) | (9u << 28), 0, 0, 0, 0};
                const unsigned wants[8] = {(unsigned)as, (unsigned)((as >> 32) & 0xff) | (56u << 20) | (3u << 30),
                                           (63u >> 2) | (63u << 14) | (1u << 31), 0xfacu | (6u << 16) | (13u << 28), 1, 0, 0, 0};
                const unsigned *g2 = (const unsigned*)mv, *gs = (const unsigned*)(mv + 32);
                int m_ok = 1, s_ok = 1, null_ok = 1;
                for (unsigned i = 0; i < 8; ++i) {
                    m_ok &= g2[i] == want2[i];
                    s_ok &= gs[i] == wants[i];
                }
                for (unsigned i = 64; i < 96; ++i)
                    null_ok &= mv[i] == 0;
                pass &= ok("v20 SRV from mip 2: T# of the 16x16 texture at mip 2's offset, 2 levels", m_ok);
                pass &= ok("v20 2DArray SRV from slice 2: T# at slice 2's offset, 2 layers, 7 levels", s_ok);
                pass &= ok("v20 array SRV of part of the mip chain from slice 1: refused (null T#)", null_ok);
                /* The same texture with Layout 0 (UNKNOWN): the console's tiled layout (SW_64KB_D in a
                   64 KiB placement). A whole-resource 2DArray view: SW_MODE 10, LAST_LEVEL 6, MAX_MIP 6,
                   DEPTH 3, at the resource's base. A view from mip 2: refused (null T#; tiled views start
                   at mip 0 / slice 0). */
                res_desc mt0 = mt;
                mt0.layout = 0;
                object* mr0 = 0;
                if (((committed_fn)dev->vtable[127])(dev, props, 8, &mt0, 0, 0, 0, 0, 0, resource_iid, (void**)&mr0) == 0 && mr0) {
                    const unsigned long long mp0 = ((gpuva_fn)mr0->vtable[11])(mr0);
                    unsigned whole[10] = {28, 5, 0x1688, 0, 0, 0xffffffffu, 0, 4, 0, 0};
                    for (unsigned i = 0; i < 64; ++i)
                        mv[i] = 0xAB;
                    ((srv_fn)dev->vtable[18])(dev, mr0, whole, (unsigned long long)mv);
                    ((srv_fn)dev->vtable[18])(dev, mr0, mip2, (unsigned long long)mv + 32);
                    const unsigned* gt = (const unsigned*)mv;
                    int t_ok = gt[0] == (unsigned)(mp0 >> 8) && gt[3] == (0xfacu | (6u << 16) | (10u << 20) | (13u << 28)) &&
                               gt[4] == 3 && gt[5] == (6u << 4);
                    int n_ok = 1;
                    for (unsigned i = 32; i < 64; ++i)
                        n_ok &= mv[i] == 0;
                    pass &= ok("v20 layout-0 texture: whole 2DArray SRV is a tiled T# (SW_64KB_D, MAX_MIP 6)", t_ok);
                    pass &= ok("v20 layout-0 texture: SRV from mip 2 refused (null T#)", n_ok);
                    ((refcount_fn)mr0->vtable[2])(mr0);
                } else {
                    pass &= ok("v20 layout-0 texture", 0);
                }
                ((refcount_fn)mheap->vtable[2])(mheap);
                ((refcount_fn)mr->vtable[2])(mr);
            } else {
                pass &= ok("v20 mipmapped array texture and heap", 0);
            }
            /* RTV of it into a CPU RTV heap the layer allocates (type 2, increment 128). */
            unsigned rh[8] = {2, 4, 0, 1, 0, 0, 0, 0};
            object* rheap = 0;
            if (((heap_create_fn)dev->vtable[14])(dev, rh, heap_iid, (void**)&rheap) == 0 && rheap) {
                unsigned char* base = (unsigned char*)((handle_fn)rheap->vtable[9])(rheap);
                base[128] = 0xAB;
                unsigned rtv[6] = {28, 4, 0, 0, 0, 0};
                ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[20])(dev, cr, rtv, (unsigned long long)base + 128);
                ((void (*)(object*, const void*, const void*, unsigned long long))dev->vtable[20])(dev, 0, rtv, (unsigned long long)base + 256);
                pass &= ok("v20 RTV of the committed texture and a null RTV", base[128] == 0);
                ((refcount_fn)rheap->vtable[2])(rheap);
            }
            pass &= ok("v20 committed resource Release -> 0", ((refcount_fn)cr->vtable[2])(cr) == 0);
        }
    }
    /* v21 root signature 1.1: a table (SRV x4 at t0, UAV at u0), 4 root constants at b0, a root
       CBV at b1 and one static sampler. RTS0 size: 24 + 3*12 + (8 + 2*24) + 12 + 12 + 52 = 192;
       blob = DXBC header 32 + offset 4 + part header 8 + 192 = 236. */
    {
        typedef int (*serialize_fn)(const void*, object**, object**);
        typedef void* (*blob_ptr_fn)(object*);
        typedef unsigned long long (*blob_size_fn)(object*);
        typedef int (*rootsig_fn)(object*, unsigned, const void*, unsigned long long, const void*, void**);
        static const unsigned char rootsig_iid[16] = {0x66, 0x6b, 0x4a, 0xc5, 0xdf, 0x72, 0xe8, 0x4e,
                                                      0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14};
        serialize_fn ser = (serialize_fn)GetProcAddress(dll, "D3D12SerializeVersionedRootSignature");
        unsigned ranges[12] = {0, 4, 0, 0, 0, 0xffffffffu, /* SRV t0-t3, append */
                               1, 1, 0, 0, 0, 4};          /* UAV u0 at offset 4 */
        struct { unsigned type; unsigned long long u[2]; unsigned vis; } params[3];
        memset(params, 0, sizeof params);
        params[0].type = 0; params[0].u[0] = 2; params[0].u[1] = (unsigned long long)ranges;
        params[1].type = 1; params[1].u[0] = 0; params[1].u[1] = 4; /* b0 space 0, 4 values */
        params[2].type = 2; params[2].u[0] = 1;                     /* b1 space 0 */
        unsigned sampler[13] = {0x15, 1, 1, 1, 0, 16, 1, 0, 0, 0x7f7fffff, 0, 0, 0};
        /* D3D12_VERSIONED_ROOT_SIGNATURE_DESC: Version, then the desc union at +8. */
        struct { unsigned version; struct { unsigned np; const void* p; unsigned ns; const void* s; unsigned flags; } d; } vd =
            {2, {3, params, 1, sampler, 1}};
        object* blob = 0;
        object* error = (object*)1;
        pass &= ok("v21 serialize 1.1 root signature", ser && ser(&vd, &blob, &error) == 0 && blob && error == 0);
        if (blob) {
            const unsigned char* b = (const unsigned char*)((blob_ptr_fn)blob->vtable[3])(blob);
            const unsigned long long n = ((blob_size_fn)blob->vtable[4])(blob);
            const unsigned* rts = (const unsigned*)(b + 44);
            pass &= ok("v21 blob: DXBC with one RTS0 part of 192 bytes, 236 in all",
                       n == 236 && b[0] == 'D' && b[3] == 'C' && b[36] == 'R' && b[39] == '0' && *(const unsigned*)(b + 40) == 192);
            pass &= ok("v21 RTS0 header: version 2, 3 params at 24, 1 sampler, flags 1",
                       rts[0] == 2 && rts[1] == 3 && rts[2] == 24 && rts[3] == 1 && rts[5] == 1 && rts[4] == 192 - 52);
            const unsigned table = rts[24 / 4 + 2] / 4; /* payload offset of parameter 0 */
            pass &= ok("v21 table: 2 ranges after its header, UAV range intact",
                       rts[table] == 2 && rts[table + 1] == rts[24 / 4 + 2] + 8 && rts[table + 2 + 6] == 1 && rts[table + 2 + 11] == 4);
            object* rs = 0;
            pass &= ok("v21 CreateRootSignature from the blob",
                       ((rootsig_fn)dev->vtable[16])(dev, 0, b, n, rootsig_iid, (void**)&rs) == 0 && rs);
            /* v22 compute pipeline (console slot 62): desc, 0, 0, riid, out. The bytecode is
               recorded, not translated. */
            if (rs) {
                static const unsigned char pso_iid[16] = {0xf3, 0x30, 0x5a, 0x76, 0x24, 0xf6, 0x6f, 0x4c,
                                                          0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45};
                static const unsigned char code[8] = {1, 2, 3, 4, 5, 6, 7, 8};
                struct { void* rs; const void* cs; unsigned long long n; unsigned node; const void* c; unsigned long long cn; unsigned flags; } cd =
                    {rs, code, sizeof code, 0, 0, 0, 0};
                object* pso = 0;
                pass &= ok("v22 compute pipeline (slot 62) records the shader",
                           ((int (*)(object*, const void*, unsigned long long, unsigned long long, const void*, void**))dev->vtable[62])(dev, &cd, 0, 0, pso_iid, (void**)&pso) == 0 && pso);
                if (pso) pass &= ok("v22 pipeline Release -> 0", ((refcount_fn)pso->vtable[2])(pso) == 0);
            }
            static const unsigned short rs_name[] = {'B', 'v', 'h', 0};
            if (rs) pass &= ok("v21 SetName (ID3D12Object slot 6) -> S_OK", ((int (*)(object*, const unsigned short*))rs->vtable[6])(rs, rs_name) == 0);
            if (rs) pass &= ok("v21 root signature Release -> 0", ((refcount_fn)rs->vtable[2])(rs) == 0);
            pass &= ok("v21 blob Release -> 0", ((refcount_fn)blob->vtable[2])(blob) == 0);
        }
        vd.version = 9;
        blob = 0;
        pass &= ok("v21 unknown version: E_INVALIDARG", ser && ser(&vd, &blob, 0) == (int)0x80070057 && blob == 0);
    }
    /* v23 CreateQueryHeap (slot 39): a timestamp heap of 64 queries over a VkQueryPool. */
    {
        static const unsigned char qh_iid[16] = {0xae, 0x58, 0x96, 0x0d, 0x45, 0xed, 0x9e, 0x46,
                                                 0xa6, 0x1d, 0x97, 0x0e, 0xc5, 0x83, 0xca, 0xb4};
        const unsigned qd[3] = {1, 64, 0};
        object* qh = 0;
        pass &= ok("v23 CreateQueryHeap(TIMESTAMP, 64)", ((int (*)(object*, const unsigned*, const void*, void**))dev->vtable[39])(dev, qd, qh_iid, (void**)&qh) == 0 && qh);
        if (qh) pass &= ok("v23 query heap Release -> 0", ((refcount_fn)qh->vtable[2])(qh) == 0);
        const unsigned qs[3] = {2, 4, 0}; /* PIPELINE_STATISTICS, as the title creates it */
        qh = 0;
        pass &= ok("v23 CreateQueryHeap(PIPELINE_STATISTICS, 4)", ((int (*)(object*, const unsigned*, const void*, void**))dev->vtable[39])(dev, qs, qh_iid, (void**)&qh) == 0 && qh);
        if (qh) ((refcount_fn)qh->vtable[2])(qh);
        /* v24 CreateCommandSignature (slot 41): one DISPATCH argument, stride 12. */
        static const unsigned char cs_iid[16] = {0x7c, 0x79, 0x6a, 0xc3, 0x80, 0xec, 0x0a, 0x4f,
                                                 0x89, 0x85, 0xa7, 0xb2, 0x47, 0x50, 0x82, 0xd1};
        const unsigned dispatch_arg[4] = {2, 0, 0, 0};
        struct { unsigned stride, n; const unsigned* args; unsigned node; } sd = {12, 1, dispatch_arg, 0};
        object* sig = 0;
        pass &= ok("v24 CreateCommandSignature(DISPATCH)", ((int (*)(object*, const void*, const void*, const void*, void**))dev->vtable[41])(dev, &sd, 0, cs_iid, (void**)&sig) == 0 && sig);
        if (sig) pass &= ok("v24 command signature Release -> 0", ((refcount_fn)sig->vtable[2])(sig) == 0);
    }
    /* T3/T4: the GPU copies one buffer to another through ExecuteCommandLists, the fence is
       signalled by the GPU, and the CPU compares the bytes. Three full cycles reuse the
       allocator and the list (Reset), with a different pattern each time. */
    {
        enum { N = 65536 };
        unsigned* srcm = (unsigned*)VirtualAlloc(0, N, 0x3000, 4);
        unsigned* dstm = (unsigned*)VirtualAlloc(0, N, 0x3000, 4);
        res_desc bd = {1, 0, N, 1, 1, 1, 0, 1, 0, 1, 0};
        object *rs = 0, *rd = 0, *q2 = 0, *f2 = 0, *al2 = 0, *l2 = 0;
        queue_desc qd2 = {0, 0, 0, 1};
        unsigned ldesc[4] = {0, 2, 1, 0};
        int setup = srcm && dstm &&
            ((placed_fn)dev->vtable[133])(dev, (unsigned long long)srcm, &bd, 0, 0, resource_iid, (void**)&rs) == 0 &&
            ((placed_fn)dev->vtable[133])(dev, (unsigned long long)dstm, &bd, 0, 0, resource_iid, (void**)&rd) == 0 &&
            ((queue_fn)dev->vtable[8])(dev, &qd2, queue_iid, (void**)&q2) == 0 &&
            ((fence_create_fn)dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&f2) == 0 &&
            ((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&al2) == 0 &&
            ((list_create_fn)dev->vtable[73])(dev, ldesc, al2, 0, list_iid, (void**)&l2) == 0;
        pass &= ok("t3 objects for GPU execution", setup);
        HANDLE ev = event();
        for (unsigned cycle = 1; setup && cycle <= 3; ++cycle) {
            for (unsigned i = 0; i < N / 4; ++i) { srcm[i] = i * 2654435761u + cycle; dstm[i] = 0; }
            if (cycle > 1) {
                pass &= ok("t3 allocator Reset after the GPU finished", ((reset_fn)al2->vtable[8])(al2) == 0);
                pass &= ok("t3 list Reset on the allocator", ((list_reset_fn)l2->vtable[10])(l2, al2, 0) == 0);
            }
#ifndef T4_CONTROL_NO_COPY
            ((copy_fn)l2->vtable[15])(l2, rd, 0, rs, 0, N);
#endif
            pass &= ok("t3 Close", ((reset_fn)l2->vtable[9])(l2) == 0);
            ((exec_fn)q2->vtable[10])(q2, 1, &l2);
            pass &= ok("t3 queue Signal (GPU)", ((qsignal_fn)q2->vtable[14])(q2, f2, cycle) == 0);
            pass &= ok("t3 fence reaches the cycle value",
                       ((on_completion_fn)f2->vtable[9])(f2, cycle, ev) == 0 && WaitForSingleObject(ev, TIMEOUT_MS) == 0 &&
                       ((completed_fn)f2->vtable[8])(f2) >= cycle);
            int same = 1;
            for (unsigned i = 0; i < N / 4; ++i) same &= dstm[i] == srcm[i];
            put("t4 cycle "); put_int((long)cycle); put(": ");
            pass &= ok("GPU copy equals the source bytes", same);
            /* the event is manual-reset: re-arm it for the next cycle */
            CloseHandle(ev);
            ev = event();
        }
        CloseHandle(ev);
        if (l2) ((refcount_fn)l2->vtable[2])(l2);
        if (al2) ((refcount_fn)al2->vtable[2])(al2);
        if (f2) ((refcount_fn)f2->vtable[2])(f2);
        if (q2) ((refcount_fn)q2->vtable[2])(q2);
        if (rs) ((refcount_fn)rs->vtable[2])(rs);
        if (rd) ((refcount_fn)rd->vtable[2])(rd);
    }
    finish(1, pass);
}
