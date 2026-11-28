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
__declspec(dllimport) void* VirtualAlloc(void*, unsigned long long, DWORD, DWORD);
__declspec(dllimport) BOOL VirtualFree(void*, unsigned long long, DWORD);
typedef int (*placed_fn)(object*, unsigned long long, const res_desc*, unsigned, const void*,
                         const void*, void**);
typedef void (*write_fn)(object*, unsigned long long, unsigned, unsigned long long,
                         unsigned long long);

#ifdef ALLOCATION_OWNER
#include "xruntime_memory.h"
typedef struct { void** vtable; unsigned refs; void* memory; unsigned freed; } memory_owner;
static unsigned owner_add(memory_owner* p) { return __atomic_add_fetch(&p->refs,1,__ATOMIC_RELAXED); }
static unsigned owner_release(memory_owner* p) {
    unsigned refs=__atomic_sub_fetch(&p->refs,1,__ATOMIC_ACQ_REL);
    if (!refs) { VirtualFree(p->memory,0,0x8000); __atomic_store_n(&p->freed,1,__ATOMIC_RELEASE); }
    return refs;
}
static int owner_query(memory_owner* p,const void* iid,void** out) {
    const unsigned char* bytes=iid;
    static const unsigned char unknown[16]={0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46};
    if (!out) return (int)0x80004003; *out=0;
    if (!bytes)
        return (int)0x80004002;
    for (unsigned i = 0; i < 16; i++)
        if (bytes[i] != unknown[i])
            return (int)0x80004002;
    owner_add(p);
    *out = p;
    return 0;
}
static void* owner_vtable[3] = {(void*)owner_query, (void*)owner_add, (void*)owner_release};
static memory_owner owner;
#endif
void start(void) {
    void* dll = LoadLibraryW(L"d3d12_xs.dll");
    create_fn create = dll ? (create_fn)GetProcAddress(dll, "D3D12XboxCreateDevice") : 0;
    unsigned params[24] = {0x20004, 0, 0x100000}, props[5] = {1, 0, 0, 1, 1}, ld[4] = {0, 2, 1, 0};
    object *dev = 0, *q = 0, *gate = 0, *done = 0, *al = 0, *list = 0, *parent = 0, *alias = 0,
           *alias2 = 0;
    queue_desc qd = {0, 0, 0, 1};
    res_desc large = {1, 0, 3 * 65536, 1, 1, 1, 0, 1, 0, 1, 0}, small = large;
    small.width = 4096;
    if (!create || create(0, params, device_iid, (void**)&dev) ||
        ((queue_fn)dev->vtable[8])(dev, &qd, queue_iid, (void**)&q) ||
        ((fence_create_fn)dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&gate) ||
        ((fence_create_fn)dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&done) ||
        ((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&al) ||
        ((list_create_fn)dev->vtable[73])(dev, ld, al, 0, list_iid, (void**)&list))
        finish(0, 0);
#ifdef ALLOCATION_OWNER
    void* borrowed = VirtualAlloc(0, 3 * 65536, 0x3000, 4);
    placed_fn create_placed = (placed_fn)dev->vtable[133];
    if (!borrowed || create_placed(dev, (unsigned long long)borrowed, &large, 0, 0, resource_iid,
                                   (void**)&parent))
        finish(0,0);
    owner=(memory_owner){owner_vtable,1,borrowed,0};
    typedef int (*attach_fn)(void*,void*);
    typedef int (*info_fn)(void*,XrmAllocationInfo*);
    attach_fn attach=(attach_fn)GetProcAddress(dll,"XRuntimeAttachAllocationOwner");
    info_fn info=(info_fn)GetProcAddress(dll,"XRuntimeGetBufferAllocation");
    if (!attach || !info || attach(parent,&owner)) finish(0,0);
    int unique_owner=owner.refs==2 && !attach(parent,&owner) && owner.refs==2;
    XrmAllocationInfo details={sizeof details,0,0,0,0};
    int ownership_info=!info(parent,&details) && (details.flags&3)==2 && details.base==(unsigned long long)borrowed && details.bytes==3*65536;
    owner_release(&owner); /* The allocation is now the sole owner of borrowed mapping lifetime. */
#else
    if (((committed_fn)dev->vtable[127])(dev,props,0,&large,0,0,0,0,0,resource_iid,(void**)&parent))
        finish(0,0);
#endif
    unsigned* memory = 0;
    ((map_fn)parent->vtable[8])(parent, 0, 0, (void**)&memory);
    for (unsigned i = 0; i < 3 * 65536 / 4; i++)
        memory[i] = 0xa5a5a5a5;
    placed_fn placed = (placed_fn)dev->vtable[133];
    unsigned long long base = (unsigned long long)memory;
    if (placed(dev, base + 65536 + 256, &small, 0, 0, resource_iid, (void**)&alias) ||
        placed(dev, base + 65536 + 512, &small, 0, 0, resource_iid, (void**)&alias2))
        finish(0, 0);
    int pass = ok("committed allocation supports overlapping placed aliases", alias && alias2);
#ifdef ALLOCATION_OWNER
    pass &= ok("borrowed owner identity is retained once",unique_owner && ownership_info);
    pass &= ok("allocation owner rejects self retention",attach(parent,parent)<0);
#endif
    ((refcount_fn)parent->vtable[2])(parent);
    pass &= ok("alias keeps owned allocation alive after parent release",
               memory_state(memory) == 0x1000);
    if (!pass)
        finish(1, 0); // baseline control stops before touching freed memory
    write_fn write = (write_fn)list->vtable[71];
    write(list, base + 65536 + 516, 0x12345678, 0, 0);
    // No resource covers page 2: allocation-wide address resolution is required.
    write(list, base + 2 * 65536 + 12, 0xabcdef01, 0, 0);
    write(list, base + 3 * 65536 - 4, 0x98765432, 0, 0);
    write(list, base + 3 * 65536, 0xffffffff, 0, 0);     // one-past allocation is refused
    write(list, ~0ull - 3, 0xffffffff, 0, 0);            // overflowing interval is refused
    write(list, base + 2 * 65536 + 1, 0xffffffff, 0, 0); // unaligned
    pass &= ok("address-write recording closes", ((reset_fn)list->vtable[9])(list) == 0);
    if (((qsignal_fn)q->vtable[15])(q, gate, 1))
        finish(0, 0);
    ((exec_fn)q->vtable[10])(q, 1, &list);
    ((refcount_fn)alias->vtable[2])(alias);
    ((refcount_fn)alias2->vtable[2])(alias2);
    ((refcount_fn)list->vtable[2])(list);
    ((refcount_fn)al->vtable[2])(al);
    pass &= ok("submission retains allocation after every resource is released",
               memory_state(memory) == 0x1000);
    // Keep a CPU readback alias until validation is complete, while the gate still blocks
    // execution.
    if (placed(dev, base, &large, 0, 0, resource_iid, (void**)&alias))
        finish(0, 0);
    if (((qsignal_fn)q->vtable[14])(q, done, 1) || ((signal_fn)gate->vtable[10])(gate, 1))
        finish(0, 0);
    HANDLE ev = event();
    if (((on_completion_fn)done->vtable[9])(done, 1, ev) || WaitForSingleObject(ev, TIMEOUT_MS))
        finish(0, 0);
    pass &= ok("GPU resolves aliased address with exact offset",
               memory[(65536 + 516) / 4] == 0x12345678);
    pass &= ok("GPU writes allocation page without a resource",
               memory[(2 * 65536 + 12) / 4] == 0xabcdef01);
    pass &= ok("last dword resolves within allocation bounds",
               memory[(3 * 65536 - 4) / 4] == 0x98765432);
    int guards = 1;
    for (unsigned i = 0; i < 3 * 65536 / 4; i++)
        if (i != (65536 + 516) / 4 && i != (2 * 65536 + 12) / 4 && i != (3 * 65536 - 4) / 4)
            guards &= memory[i] == 0xa5a5a5a5;
    pass &= ok("invalid and unaligned writes preserve all canaries", guards);
    // Resource bounds remain smaller than allocation bounds.
    object* narrow = 0;
    if (placed(dev, base + 65536, &small, 0, 0, resource_iid, (void**)&narrow) ||
        ((alloc_create_fn)dev->vtable[9])(dev, 0, allocator_iid, (void**)&al) ||
        ((list_create_fn)dev->vtable[73])(dev, ld, al, 0, list_iid, (void**)&list))
        finish(0, 0);
    ((copy_fn)list->vtable[15])(list, narrow, 4092, alias, 0, 8);
    pass &= ok("out-of-resource copy fails Close despite larger allocation",
               ((reset_fn)list->vtable[9])(list) < 0);
    ((refcount_fn)list->vtable[2])(list);
    ((refcount_fn)al->vtable[2])(al);
    ((refcount_fn)narrow->vtable[2])(narrow);
    ((refcount_fn)alias->vtable[2])(alias);
    unsigned wait = 0;
    while (memory_state(memory) != 0x10000 && wait++ < TIMEOUT_MS)
        Sleep(1);
    pass &= ok("last alias and GPU completion reclaim allocation", memory_state(memory) == 0x10000);
#ifdef ALLOCATION_OWNER
    pass &= ok("borrowed owner releases mapping after GPU retirement",__atomic_load_n(&owner.refs,__ATOMIC_ACQUIRE)==0 && __atomic_load_n(&owner.freed,__ATOMIC_ACQUIRE)==1);
#endif
    // A partially committed reservation must not import its uncommitted guard page.
    void* reservation = VirtualAlloc(0, 2 * 65536, 0x2000, 4);
    if (!reservation || !VirtualAlloc(reservation, 65536, 0x1000, 4))
        finish(0, 0);
    if (placed(dev, (unsigned long long)reservation, &small, 0, 0, resource_iid, (void**)&alias))
        finish(0, 0);
    pass &= ok("partial reservation keeps guard uncommitted",
               memory_state((char*)reservation + 65536) == 0x2000);
    ((refcount_fn)alias->vtable[2])(alias);
    VirtualFree(reservation, 0, 0x8000);
    object* bad = (object*)1;
    pass &= ok("overflowing resource range rejected",
               placed(dev, ~0ull - 3, &small, 0, 0, resource_iid, (void**)&bad) < 0 && !bad);
    CloseHandle(ev);
    ((refcount_fn)done->vtable[2])(done);
    ((refcount_fn)gate->vtable[2])(gate);
    ((refcount_fn)q->vtable[2])(q);
    finish(1, pass);
}
