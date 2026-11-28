/* Pending command-buffer ownership regression. Synthetic data only, freestanding PE caller. */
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
static const unsigned char rootsig_iid[16] = {0x66, 0x6b, 0x4a, 0xc5, 0xdf, 0x72, 0xe8, 0x4e,
                                              0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14};
static const unsigned char pso_iid[16] = {0xf3, 0x30, 0x5a, 0x76, 0x24, 0xf6, 0x6f, 0x4c,
                                          0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45};
static const unsigned char heap_iid[16] = {0x1d, 0x47, 0xfb, 0x8e, 0x6c, 0x61, 0x49, 0x4f,
                                           0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51};
#include "table_shader.h"
__declspec(dllimport) BOOL VirtualFree(void*, unsigned long long, DWORD);
static unsigned pixel(unsigned seed, unsigned index) {
#ifdef TABLE_PRESENT
    return 0xff400000u | (((index / 16) * 31) << 8) | ((seed + 19 * (index % 16)) & 255);
#else
    return seed + 7 * index;
#endif
}
typedef int (*placed_fn)(object*, unsigned long long, const res_desc*, unsigned, const void*,
                         const void*, void**);
__declspec(dllimport) void* VirtualAlloc(void*, unsigned long long, DWORD, DWORD);
typedef void (*table_fn)(object*, unsigned, unsigned long long);
typedef void (*set_pso_fn)(object*, object*);
typedef void (*constant_fn)(object*, unsigned, unsigned, unsigned);
typedef void (*dispatch_fn)(object*, unsigned, unsigned, unsigned);
typedef void (*uav_fn)(object*, object*, object*, const void*, unsigned long long);
typedef unsigned long long (*handle_fn)(object*);

void start(void) {
    void* dll = LoadLibraryW(L"d3d12_xs.dll");
    create_fn create = dll ? (create_fn)GetProcAddress(dll, "D3D12XboxCreateDevice") : 0;
    unsigned params[24] = {0x20004, 0, 0x100000}, ld[4] = {0, 2, 1, 0};
    object *dev = 0, *q = 0, *fence = 0, *al = 0, *list = 0, *rs = 0, *pso = 0, *heap = 0, *a = 0,
           *b = 0, *decoy = 0;
    queue_desc qd = {0, 0, 0, 1};
    if (!create || create(0, params, device_iid, (void**)&dev))
        finish(0, 0);
    if (((int (*)(object*, unsigned, const void*, unsigned long long, const void*, void**))
             dev->vtable[16])(dev, 0, table_cs, sizeof table_cs, rootsig_iid, (void**)&rs))
        finish(0, 0);
    struct {
        object* root;
        const void* code;
        unsigned long long size;
        unsigned node;
        const void* cached;
        unsigned long long cached_bytes;
        unsigned flags;
    } cd = {rs, table_cs, sizeof table_cs, 0, 0, 0, 0};
    if (((int (*)(object*, const void*, unsigned long long, unsigned long long, const void*,
                  void**))dev->vtable[62])(dev, &cd, 0, 0, pso_iid, (void**)&pso))
        finish(0, 0);
    struct {
        unsigned type, count, flags, node;
        unsigned long long address, bytes;
    } hd = {0, 8, 1, 0, 0, 0};
    if (((int (*)(object*, const void*, const void*, void**))dev->vtable[14])(dev, &hd, heap_iid,
                                                                              (void**)&heap) ||
        ((queue_fn)dev->vtable[8])(dev, &qd, queue_iid, (void**)&q) ||
        ((fence_create_fn)dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&fence) ||
        ((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&al) ||
        ((list_create_fn)dev->vtable[73])(dev, ld, al, 0, list_iid, (void**)&list))
        finish(0, 0);
    unsigned *am = VirtualAlloc(0, 65536, 0x3000, 4), *bm = VirtualAlloc(0, 65536, 0x3000, 4),
             *dm = VirtualAlloc(0, 65536, 0x3000, 4);
    if (!am || !bm || !dm)
        finish(0, 0);
    for (unsigned i = 0; i < 65536 / 4; i++)
        am[i] = bm[i] = dm[i] = 0xa5a5a5a5;
    res_desc bd = {1, 0, 65536, 1, 1, 1, 0, 1, 0, 1, 0};
    placed_fn placed = (placed_fn)dev->vtable[133];
    if (placed(dev, (unsigned long long)am, &bd, 0, 0, resource_iid, (void**)&a) ||
        placed(dev, (unsigned long long)bm, &bd, 0, 0, resource_iid, (void**)&b) ||
        placed(dev, (unsigned long long)dm, &bd, 0, 0, resource_iid, (void**)&decoy))
        finish(0, 0);
    unsigned long long base = ((handle_fn)heap->vtable[9])(heap);
    unsigned increment = ((unsigned (*)(object*, unsigned))dev->vtable[15])(dev, 0);
    uav_fn uav = (uav_fn)dev->vtable[19];
    struct {
        unsigned format, dimension;
        unsigned long long first;
        unsigned count, stride;
        unsigned long long counter;
        unsigned flags, pad;
    } view = {0, 1, 4, 128, 4, 0, 0, 0};
    ((void (*)(object*, unsigned, object**))list->vtable[32])(list, 1, &heap);
    ((set_pso_fn)list->vtable[33])(list, rs);
    ((set_pso_fn)list->vtable[25])(list, pso);
    ((constant_fn)list->vtable[37])(list, 1, 13, 0);
    table_fn table = (table_fn)list->vtable[35];
    dispatch_fn dispatch = (dispatch_fn)list->vtable[14];
    uav(dev, decoy, 0, &view, base + 5 * increment);
    table(list, 0, base + 1); // unaligned handle must invalidate the table argument
    dispatch(list, 256, 1, 1);
    view.first = ~0ull;
    uav(dev, decoy, 0, &view, base + 5 * increment);
    table(list, 0, base + 3 * increment);
    dispatch(list, 256, 1, 1); // malformed range must be refused before vkUpdateDescriptorSets
    view.first = 4;
    uav(dev, a, 0, &view, base + 2 * increment);
    uav(dev, b, 0, &view, base + 3 * increment);
#ifdef TABLE_CONTROL_WRONG_SLOT
    uav(dev, decoy, 0, &view, base + 4 * increment);
    table(list, 0, base + 2 * increment);
#else
    table(list, 0, base);
#endif
    dispatch(list, 256, 1, 1);
    // Static descriptors stay unchanged. A second root handle selects another initialized slot.
    table(list, 0, base + increment);
    ((constant_fn)list->vtable[37])(list, 1, 29, 0);
    dispatch(list, 256, 1, 1);
    int pass = ok("descriptor-table recording closes", ((reset_fn)list->vtable[9])(list) == 0);
    ((refcount_fn)heap->vtable[2])(heap);
    ((refcount_fn)a->vtable[2])(a);
    ((refcount_fn)b->vtable[2])(b);
    ((refcount_fn)decoy->vtable[2])(decoy);
    ((refcount_fn)rs->vtable[2])(rs);
    ((refcount_fn)pso->vtable[2])(pso);
    ((exec_fn)q->vtable[10])(q, 1, &list);
    ((refcount_fn)list->vtable[2])(list);
    ((refcount_fn)al->vtable[2])(al);
    HANDLE ev = event();
    if (((qsignal_fn)q->vtable[14])(q, fence, 1) ||
        ((on_completion_fn)fence->vtable[9])(fence, 1, ev) || WaitForSingleObject(ev, TIMEOUT_MS))
        finish(0, 0);
    int first = 1, second = 1, guards = 1, untouched = 1;
    for (unsigned i = 0; i < 65536 / 4; i++) {
        if (i >= 4 && i < 132) {
            first &= am[i] == pixel(13, i - 4);
            second &= bm[i] == pixel(29, i - 4);
        } else
            guards &= am[i] == 0xa5a5a5a5 && bm[i] == 0xa5a5a5a5;
        untouched &= dm[i] == 0xa5a5a5a5;
    }
    pass &= ok("first descriptor snapshot writes the first buffer", first);
    pass &= ok("second descriptor snapshot writes the second buffer", second);
    pass &= ok("view bounds discard out-of-view shader writes", guards);
    pass &= ok("invalid handles and overflow preserve the decoy", untouched);
#ifdef TABLE_PRESENT
    // A private, synchronous bring-up API exercises the real Vulkan WSI path.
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
    void* hwnd = window(0, L"STATIC", L"Synthetic GPU buffer through Vulkan", 0x10cf0000, 80, 80,
                        320, 240, 0, 0, 0, 0);
    if (!hwnd)
        finish(0, 0);
    object* frame = 0;
    if (placed(dev, (unsigned long long)am, &bd, 0, 0, resource_iid, (void**)&frame))
        finish(0, 0);
    unsigned observed = 0;
    int shown = present(hwnd, (unsigned long long)(am + 4), 16, 8, &observed);
    pass &= ok("Vulkan swapchain presents the synthetic compute frame", shown == 0);
    pass &= ok("swapchain center readback matches the GPU pattern",
               shown == 0 && observed == pixel(13, 4 * 16 + 8));
    observed = 1;
    pass &= ok("presentation rejects an overflowing source range",
               present(hwnd, ~0ull - 3, 16, 8, &observed) < 0 && observed == 0);
    destroy(hwnd);
    ((refcount_fn)frame->vtable[2])(frame);
#endif
    VirtualFree(am, 0, 0x8000);
    VirtualFree(bm, 0, 0x8000);
    VirtualFree(dm, 0, 0x8000);
    CloseHandle(ev);
    ((refcount_fn)fence->vtable[2])(fence);
    ((refcount_fn)q->vtable[2])(q);
    finish(1, pass);
}
