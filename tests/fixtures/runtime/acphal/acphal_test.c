/* Test of our AcpHal.dll under Wine (own code, no CRT), in the title's order (boot s12): heap,
 * SHAPE contexts, AcpHalCreate, IAcpHal Connect and SubmitCommand. Positive and negative
 * controls for every APU translation. stdout = expected-acphal.txt, exit 0. */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);

typedef int (*create_heap_fn)(unsigned, unsigned);
typedef int (*alloc_fn)(void**, unsigned*, unsigned, unsigned, unsigned);
typedef void (*free_fn)(void*);
typedef unsigned (*map_va_fn)(const void*);
typedef void* (*map_apu_fn)(unsigned);
typedef unsigned char (*valid_fn)(const void*, unsigned);
typedef struct { unsigned count[6]; void* array[6]; unsigned apu[6]; } shape_contexts;
typedef int (*shape_fn)(shape_contexts*);
typedef struct object { void** vtable; } object;
typedef int (*acp_create_fn)(object**);
typedef int (*connect_fn)(object*, unsigned, unsigned);
typedef int (*submit_fn)(object*, unsigned, unsigned long long, unsigned, const void*, unsigned);

static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }

void start(void) {
    static const unsigned short name[] = {'A', 'c', 'p', 'H', 'a', 'l', '.', 'd', 'l', 'l', 0};
    void* dll = LoadLibraryW(name);
    int pass = ok("h0 AcpHal.dll loaded", dll != 0);
    if (!dll) finish(1, 0);
    create_heap_fn create = (create_heap_fn)GetProcAddress(dll, "ApuCreateHeap");
    alloc_fn alloc = (alloc_fn)GetProcAddress(dll, "ApuAlloc");
    free_fn apu_free = (free_fn)GetProcAddress(dll, "ApuFree");
    map_va_fn map_va = (map_va_fn)GetProcAddress(dll, "ApuMapVirtualAddress");
    map_apu_fn map_apu = (map_apu_fn)GetProcAddress(dll, "ApuMapApuAddress");
    valid_fn valid = (valid_fn)GetProcAddress(dll, "ApuIsVirtualAddressValid");
    shape_fn shape = (shape_fn)GetProcAddress(dll, "AcpHalAllocateShapeContexts");
    acp_create_fn acp_create = (acp_create_fn)GetProcAddress(dll, "AcpHalCreate");
    pass &= ok("h0 exports resolve", create && alloc && apu_free && map_va && map_apu && valid && shape && acp_create);
    if (!pass) finish(1, 0);
    pass &= ok("h1 cached size 0 is E_INVALIDARG", create(0, 0x1000) == (int)0x80070057);
    pass &= ok("h1 heap of the title's sizes", create(0x1c700000, 0x226e00) == 0);
    void* va = 0;
    unsigned apu = 0;
    pass &= ok("h2 ApuAlloc 0x1000 aligned 0x800", alloc(&va, &apu, 0x1000, 0x800, 2) == 0 && va && apu && (apu & 0x7ff) == 0);
    pass &= ok("h2 the memory is writable", (((volatile unsigned char*)va)[0xfff] = 0x5a) == 0x5a);
    pass &= ok("h3 virtual -> APU and back", map_va(va) == apu && map_apu(apu) == va);
    pass &= ok("h3 interior byte translates", map_va((char*)va + 0x10) == apu + 0x10 && map_apu(apu + 0xfff) == (char*)va + 0xfff);
    pass &= ok("h3 past the block: no translation", map_va((char*)va + 0x1000) == 0 && map_apu(apu + 0x1000) == 0);
    pass &= ok("h3 foreign address: no translation", map_va(&pass) == 0 && map_apu(0) == 0);
    pass &= ok("h4 valid with its alignment", valid(va, 0x800) && !valid((char*)va + 4, 0x800) && valid((char*)va + 4, 4));
    void* bad = (void*)1;
    pass &= ok("h5 size 0 refused, out cleared", alloc(&bad, 0, 0, 4, 0) == (int)0x80070057 && bad == 0);
    pass &= ok("h5 alignment 2 refused", alloc(&bad, 0, 16, 2, 0) == (int)0x80070057);
    pass &= ok("h5 larger than the heap: E_OUTOFMEMORY", alloc(&bad, 0, 0xfffffff0u, 4, 0) == (int)0x8007000E);
    apu_free(va);
    pass &= ok("h6 freed: no longer valid or translatable", !valid(va, 4) && map_va(va) == 0 && map_apu(apu) == 0);
    shape_contexts sc = {{0, 0, 0, 0, 350, 0}, {0}, {0}};
    pass &= ok("s1 350 XMA contexts", shape(&sc) == 0 && sc.array[4] && sc.apu[4] && map_va(sc.array[4]) == sc.apu[4]);
    int zero = 1;
    for (unsigned i = 0; sc.array[4] && i < 350 * 64; ++i) zero &= ((unsigned char*)sc.array[4])[i] == 0;
    pass &= ok("s1 contexts zeroed, 64 bytes each, other kinds empty", zero && valid((char*)sc.array[4] + 350 * 64 - 1, 1) &&
               !sc.array[0] && !sc.array[5]);
    object* acp = 0;
    pass &= ok("a1 AcpHalCreate", acp_create(&acp) == 0 && acp);
    if (!acp) finish(1, 0);
    pass &= ok("a2 Connect with an empty command queue refused", ((connect_fn)acp->vtable[0])(acp, 0, 16) == (int)0x80070057);
    pass &= ok("a2 Connect(0x1000, 0x1000)", ((connect_fn)acp->vtable[0])(acp, 0x1000, 0x1000) == 0);
    const unsigned mask = 0xc0;
    pass &= ok("a3 SubmitCommand type 2 accepted (not executed)", ((submit_fn)acp->vtable[2])(acp, 2, 0xf0f0f0f0ull, 0xffffffffu, &mask, 0) == 0);
    const unsigned index = 3; /* the title's type 5: data = one context index (boot m1f) */
    pass &= ok("a4 SubmitCommand type 5 accepted (not executed)", ((submit_fn)acp->vtable[2])(acp, 5, 0xf6f6f6f6ull, 0xffffffffu, &index, 0) == 0);
    pass &= ok("a4 SubmitCommand type 7 accepted (not executed)", ((submit_fn)acp->vtable[2])(acp, 7, index + 1, 0xffffffffu, &index, 0) == 0);
#ifdef ACPHAL_UNEXAMINED_COMMAND
    put("submitting an unexamined command type\n");
    flush();
    ((submit_fn)acp->vtable[2])(acp, 9, 1, 0, &mask, 0); /* 9: not examined (2, 5, 7 are) */
    finish(1, 0);
#endif
    finish(1, pass);
}
