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
void start(void) {
    void* dll = LoadLibraryW(L"d3d12_xs.dll");
    create_fn create = dll ? (create_fn)GetProcAddress(dll, "D3D12XboxCreateDevice") : 0;
    unsigned params[24] = {0x20004, 0, 0x100000};
    object *dev = 0, *queue = 0, *gate = 0, *done = 0, *allocator = 0, *next = 0, *list = 0,
           *src = 0, *dst = 0;
    queue_desc qd = {0, 0, 0, 1};
    unsigned ld[4] = {0, 2, 1, 0}, props[5] = {1, 0, 0, 1, 1};
    res_desc bd = {1, 0, 65536, 1, 1, 1, 0, 1, 0, 1, 0};
    if (!create || create(0, params, device_iid, (void**)&dev))
        finish(0, 0);
    int setup =
        ((queue_fn)dev->vtable[8])(dev, &qd, queue_iid, (void**)&queue) == 0 &&
        ((fence_create_fn)dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&gate) == 0 &&
        ((fence_create_fn)dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&done) == 0 &&
        ((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&allocator) == 0 &&
        ((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&next) == 0 &&
        ((list_create_fn)dev->vtable[73])(dev, ld, allocator, 0, list_iid, (void**)&list) == 0 &&
        ((committed_fn)dev->vtable[127])(dev, props, 0, &bd, 0, 0, 0, 0, 0, resource_iid,
                                         (void**)&src) == 0 &&
        ((committed_fn)dev->vtable[127])(dev, props, 0, &bd, 0, 0, 0, 0, 0, resource_iid,
                                         (void**)&dst) == 0;
    if (!setup)
        finish(0, 0);
    unsigned *source = 0, *destination = 0;
    ((map_fn)src->vtable[8])(src, 0, 0, (void**)&source);
    ((map_fn)dst->vtable[8])(dst, 0, 0, (void**)&destination);
    for (unsigned i = 0; i < 16384; i++) {
        source[i] = i * 2654435761u + 17;
        destination[i] = 0;
    }
    int pass = 1;
#ifndef LIFETIME_SKIP_RESET_CHECK
    pass = ok("allocator reset rejects an active recording",
              ((reset_fn)allocator->vtable[8])(allocator) < 0);
    if (!pass)
        finish(1, 0); // negative control never records into an invalidated command buffer
#endif
    ((copy_fn)list->vtable[15])(list, dst, 0, src, 0, 65536);
    pass &= ok("recorded copy closes", ((reset_fn)list->vtable[9])(list) == 0);

    unsigned source_refs = ((refcount_fn)src->vtable[2])(src);
    pass &= ok("recording retains source after caller release",
               source_refs != 0 && memory_state(source) == 0x1000);
    if (!source_refs)
        finish(1, 0); // baseline control exits before submitting the invalid recording
    pass &= ok("queue waits for CPU gate", ((qsignal_fn)queue->vtable[15])(queue, gate, 1) == 0);
    ((exec_fn)queue->vtable[10])(queue, 1, &list);
    pass &= ok("allocator reset rejects pending GPU work",
               ((reset_fn)allocator->vtable[8])(allocator) < 0);
    pass &= ok("list resets immediately while old GPU work is pending",
               ((list_reset_fn)list->vtable[10])(list, next, 0) == 0);
    pass &= ok("new empty recording closes", ((reset_fn)list->vtable[9])(list) == 0);
    pass &= ok("list releases before pending submission finishes",
               ((refcount_fn)list->vtable[2])(list) == 0);
    pass &= ok("old allocator retained by submission",
               ((refcount_fn)allocator->vtable[2])(allocator) != 0);
    ((refcount_fn)next->vtable[2])(next);
    pass &= ok("completion signal queued", ((qsignal_fn)queue->vtable[14])(queue, done, 1) == 0);
    pass &= ok("CPU gate signaled", ((signal_fn)gate->vtable[10])(gate, 1) == 0);
    HANDLE ev = event();
    if (((on_completion_fn)done->vtable[9])(done, 1, ev) || WaitForSingleObject(ev, TIMEOUT_MS))
        finish(0, 0);
    int correct = 1;
    for (unsigned i = 0; i < 16384; i++)
        correct &= destination[i] == i * 2654435761u + 17;
    pass &= ok("GPU copy survives caller releases and list reset", correct);
    // Poll OS allocation state, without dereferencing the released COM object or its memory.
    unsigned wait = 0;
    while (memory_state(source) != 0x10000 && wait++ < TIMEOUT_MS)
        Sleep(1);
    pass &=
        ok("completed submission reclaims owned source memory", memory_state(source) == 0x10000);
    CloseHandle(ev);
    ((refcount_fn)dst->vtable[2])(dst);
    ((refcount_fn)done->vtable[2])(done);
    ((refcount_fn)gate->vtable[2])(gate);
    ((refcount_fn)queue->vtable[2])(queue);
    finish(1, pass);
}
