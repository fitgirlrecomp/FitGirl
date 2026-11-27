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
typedef struct { unsigned dim; unsigned long long align, width; unsigned height; unsigned short depth, mips;
                 unsigned format, count, quality, layout, flags; } res_desc;
typedef int (*placed_fn)(object*, unsigned long long, const res_desc*, unsigned, const void*, const void*, void**);
typedef unsigned long long (*gpuva_fn)(object*);
typedef int (*map_fn)(object*, unsigned, const void*, void**);
typedef res_desc* (*getdesc_fn)(res_desc*, object*);
/* {696442be-a72e-4059-bc79-5b5c98040fad} */
static const unsigned char resource_iid[16] = {0xbe, 0x42, 0x64, 0x69, 0x2e, 0xa7, 0x59, 0x40,
                                               0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad};
static unsigned char backing[65536];
typedef int (*heap_create_fn)(object*, const unsigned*, const void*, void**);
typedef unsigned long long (*handle_fn)(object*);
typedef unsigned* (*heapdesc_fn)(unsigned*, object*);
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
        pass &= ok("v15 GetDesc (return buffer first) copies the desc",
                   ((getdesc_fn)res->vtable[10])(&back, res) == &back && back.dim == 1 && back.width == sizeof backing && back.layout == 1);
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
    finish(1, pass);
}
