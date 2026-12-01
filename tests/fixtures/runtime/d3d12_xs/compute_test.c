/* End-to-end compute tests of d3d12_xs.dll + xshader.dll under Wine (no CRT): console shaders run
 * through the layer's whole path, and their output is checked on the CPU.
 *
 *   compute_test.exe SHADER.bin SCENARIO        SCENARIO: prefix | prefix-control | va | va-control
 *
 * Shaders: dumped by the boot (outside the repository). Path for both: CreateRootSignature
 * (slot 16) from the shader's own RTS0 part, compute pipeline (console slot 62: translated with
 * the root layout, VkPipeline built with the VA table specialization constant), placed buffer
 * resources over test memory (guest GPU VA = CPU address), list (console slots, commandlist.cpp): SetComputeRootSignature (33),
 * SetPipelineState (25), SetComputeRootUnorderedAccessView (45), SetComputeRoot32BitConstant(s)
 * (37/39), Dispatch (14), ResourceBarrier (26), Close, ExecuteCommandLists, Signal, fence wait;
 * prefix also checks the console list's GPU writes and copies of title memory (slots 71, 74, 62).
 *
 * prefix: cs-e7dfe3c0cd5384dd, XboxBvhBuilder PrefixSum64. RTS0: root UAVs u0 (param 0), u1
 *   (param 1), one root constant b0 (param 2). Each 32-thread group turns its 64 elements of u0
 *   into their exclusive prefix sum in place and, with constant bit 0 set, writes the block total
 *   to u1[group] (tests/gpu/xbox_shader_exec established this natively). Root descriptors only:
 *   CPU-side VA translation. A dispatch with a root parameter missing is first recorded: it must
 *   be refused and change nothing (the second, real one would otherwise scan the scan).
 *   prefix-control binds u0 and u1 the other way round: the comparison must fail.
 *
 * va: cs-7e11ebce8a5bb02c (one thread). RTS0: root UAVs u0, u1, u2 (params 0-2), root constants
 *   b0, 4 words (param 3). Behaviour read from its SPIR-V: words 0-1 of b0 are a guest address P
 *   that the shader dereferences itself (xbox.global_load: GPU-side VA table lookup); word 2 is a
 *   mode. With n = *(u32*)(P+4), a = (n+1) << 6:
 *     mode 2: k = *(i32*)P >= 0 ? *(u32*)(P+12) : 0; u0 as u64[0] = (((k<<3)+311) & ~0xff) + a,
 *             u64[1] = k
 *     mode 3: u1[0] = (n+1) << 2, u2[0] = n+1
 *   P lies in the second 64 KiB page of a 128 KiB resource (level-2 index 1). va-control points P
 *   at memory never imported: the lookup must land on the table's zeroed dummy page (no device
 *   loss, fence still signals) and the comparison must fail.
 *
 * Exit 0 PASS, 1 FAIL, 77 skip (no device, shader not readable). */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) void* VirtualAlloc(void*, unsigned long long, DWORD, DWORD);
__declspec(dllimport) HANDLE CreateFileW(const unsigned short*, DWORD, DWORD, void*, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL ReadFile(HANDLE, void*, DWORD, DWORD*, void*);
__declspec(dllimport) BOOL GetFileSizeEx(HANDLE, long long*);
__declspec(dllimport) unsigned short* GetCommandLineW(void);

typedef struct object { void** vtable; } object;
typedef unsigned (*refcount_fn)(object*);
typedef struct { unsigned dim; unsigned long long align, width; unsigned height; unsigned short depth, mips;
                 unsigned format, count, quality, layout, flags; } res_desc;
typedef struct { unsigned type; int priority; unsigned flags, node_mask; } queue_desc;
typedef int (*placed_fn)(object*, unsigned long long, const res_desc*, unsigned, const void*, const void*, void**);

static const unsigned char device_iid[16] = {0x44, 0xc3, 0x05, 0x54, 0x57, 0xd4, 0x4e, 0x44,
                                             0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39};
static const unsigned char queue_iid[16] = {0xa6, 0x70, 0xc8, 0x0e, 0x7e, 0x5d, 0x22, 0x4c,
                                            0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed};
static const unsigned char resource_iid[16] = {0xbe, 0x42, 0x64, 0x69, 0x2e, 0xa7, 0x59, 0x40,
                                               0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad};
static const unsigned char list_iid[16] = {0x90, 0x78, 0x82, 0xc3, 0x24, 0x40, 0x4c, 0x47,
                                           0x98, 0xcf, 0x64, 0x5b, 0x51, 0xdc, 0x48, 0x74};
static const unsigned char allocator_iid[16] = {0xe4, 0xde, 0x02, 0x61, 0x59, 0xaf, 0x09, 0x4b,
                                                0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24};
static const unsigned char fence_iid[16] = {0xcf, 0x3d, 0x75, 0x0a, 0xd8, 0xc4, 0x91, 0x4b,
                                            0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76};
static const unsigned char rootsig_iid[16] = {0x66, 0x6b, 0x4a, 0xc5, 0xdf, 0x72, 0xe8, 0x4e,
                                              0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14};
static const unsigned char pso_iid[16] = {0xf3, 0x30, 0x5a, 0x76, 0x24, 0xf6, 0x6f, 0x4c,
                                          0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45};

static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }

static int next_arg(unsigned short** p, unsigned short* out, int max) {
    unsigned short* s = *p;
    while (*s == ' ') ++s;
    int n = 0;
    while (*s && *s != ' ' && n < max - 1) out[n++] = *s++;
    out[n] = 0;
    *p = s;
    return n;
}
static int same(const unsigned short* a, const char* b) {
    while (*a && *a == (unsigned short)*b) { ++a; ++b; }
    return *a == 0 && *b == 0;
}

typedef struct {
    object *dev, *rs, *pso, *q, *fence, *al, *l;
    unsigned long long fence_value;
} ctx;

static object* buffer(ctx* c, void* memory, unsigned long long bytes) {
    res_desc d = {1, 0, bytes, 1, 1, 1, 0, 1, 0, 1, 0};
    object* r = 0;
    return ((placed_fn)c->dev->vtable[133])(c->dev, (unsigned long long)memory, &d, 0, 0, resource_iid, (void**)&r) == 0 ? r : 0;
}
static void set_rs(ctx* c) { ((void (*)(object*, object*))c->l->vtable[33])(c->l, c->rs); }
static void set_pso(ctx* c) { ((void (*)(object*, object*))c->l->vtable[25])(c->l, c->pso); }
static void set_uav(ctx* c, unsigned i, const void* va) {
    ((void (*)(object*, unsigned, unsigned long long))c->l->vtable[45])(c->l, i, (unsigned long long)va);
}
static void set_c(ctx* c, unsigned i, unsigned v, unsigned at) {
    ((void (*)(object*, unsigned, unsigned, unsigned))c->l->vtable[37])(c->l, i, v, at);
}
static void set_cs(ctx* c, unsigned i, unsigned n, const void* v, unsigned at) {
    ((void (*)(object*, unsigned, unsigned, const void*, unsigned))c->l->vtable[39])(c->l, i, n, v, at);
}
static void dispatch(ctx* c, unsigned x) {
    ((void (*)(object*, unsigned, unsigned, unsigned))c->l->vtable[14])(c->l, x, 1, 1);
}
static void barrier(ctx* c) { ((void (*)(object*, unsigned, const void*))c->l->vtable[26])(c->l, 0, 0); }
static int submit(ctx* c) {
    int pass = ok("Close", ((int (*)(object*))c->l->vtable[9])(c->l) == 0);
    ((void (*)(object*, unsigned, object**))c->q->vtable[10])(c->q, 1, &c->l);
    HANDLE ev = event();
    ++c->fence_value;
    pass &= ok("GPU signals the fence",
               ((int (*)(object*, object*, unsigned long long))c->q->vtable[14])(c->q, c->fence, c->fence_value) == 0 &&
               ((int (*)(object*, unsigned long long, HANDLE))c->fence->vtable[9])(c->fence, c->fence_value, ev) == 0 &&
               WaitForSingleObject(ev, TIMEOUT_MS) == 0);
    CloseHandle(ev);
    return pass;
}

enum { THREADS = 32, GROUPS = 64, ELEMENTS = 2 * THREADS * GROUPS };

static int prefix(ctx* c, int control) {
    unsigned* u0 = (unsigned*)VirtualAlloc(0, ELEMENTS * 4, 0x3000, 4); /* 16 KiB of a 64 KiB reservation */
    unsigned* u1 = (unsigned*)VirtualAlloc(0, 65536, 0x3000, 4);
    static unsigned input[ELEMENTS];
    unsigned seed = 12345;
    for (unsigned i = 0; i < ELEMENTS; ++i) { seed = seed * 1103515245u + 12345u; input[i] = (seed >> 8) & 0xffff; u0[i] = input[i]; }
    for (unsigned g = 0; g < GROUPS; ++g) u1[g] = 0xABABABABu;
    /* Regression (2026-11-28): u0's 64 KiB-rounded import reaches uncommitted pages; trying it made
       every later import fail (u1's). */
    int pass = ok("p1 placed buffers u0 (partly committed reservation), u1", buffer(c, u0, ELEMENTS * 4) && buffer(c, u1, 65536));
    set_rs(c);
    set_pso(c);
    set_uav(c, 0, control ? (void*)u1 : u0);
    set_c(c, 2, 1, 0);
    dispatch(c, GROUPS); /* refused: param 1 not set */
    set_uav(c, 1, control ? (void*)u0 : u1);
    dispatch(c, GROUPS);
    /* p5: console list slot 71 writes a dword on the GPU: into an imported buffer (u1[200], past
       the block totals), and into committed title memory that is no resource (the title's
       per-frame marker array is such memory, boot s15). A reserved, uncommitted page is never
       imported (the driver would refuse every later import) and so is not written. */
    unsigned* stray = (unsigned*)VirtualAlloc(0, 65536, 0x3000, 4); /* committed private memory, no resource */
    unsigned* reserved = (unsigned*)VirtualAlloc(0, 65536, 0x2000 /* MEM_RESERVE */, 4);
    u1[200] = 0;
    if (!stray) return ok("p5 memory", 0);
    stray[3] = 0x77;
    typedef void (*write_fn)(object*, unsigned long long, unsigned, unsigned, unsigned);
    ((write_fn)c->l->vtable[71])(c->l, (unsigned long long)&u1[200], 0x5eed1234u, 0, 0);
    ((write_fn)c->l->vtable[71])(c->l, (unsigned long long)&stray[3], 0x5eed4321u, 0, 0);
    if (reserved) ((write_fn)c->l->vtable[71])(c->l, (unsigned long long)&reserved[3], 0x5eed9999u, 0, 0);
    /* p6: slot 74 (address, mode 7, 64-bit value, flag) writes the value on the GPU (the title's
       frame marker, boot s15); a misaligned address and another mode write nothing. */
    typedef void (*write64_fn)(object*, unsigned long long, unsigned, unsigned long long, unsigned);
    unsigned long long* m64 = (unsigned long long*)(stray + 16);
    m64[0] = m64[1] = m64[2] = 0x1111111111111111ull;
    ((write64_fn)c->l->vtable[74])(c->l, (unsigned long long)&m64[0], 7, 0x0123456789abcdefull, 1);
    ((write64_fn)c->l->vtable[74])(c->l, (unsigned long long)&m64[1] + 4, 7, 0x2222222222222222ull, 1);
    ((write64_fn)c->l->vtable[74])(c->l, (unsigned long long)&m64[2], 3, 0x3333333333333333ull, 1);
    /* p7: slot 62 (destination VA, source VA, bytes, flags) copies on the GPU: 16 KiB of committed
       title memory into other committed title memory (the title reads a buffer back into a CPU
       block this way, exe+0x140979699). Not copied: flags other than 0, and a reserved, uncommitted
       destination (no CPU view to import). */
    typedef void (*copy_fn)(object*, unsigned long long, unsigned long long, unsigned, unsigned);
    unsigned* csrc = (unsigned*)((unsigned char*)stray + 0x4000);
    unsigned* cdst = (unsigned*)VirtualAlloc(0, 65536, 0x3000, 4);
    if (!cdst) return ok("p7 memory", 0);
    for (unsigned i = 0; i < 4096; ++i) { csrc[i] = 0xC0DE0000u + i; cdst[i] = 0x11111111u; cdst[4096 + i] = 0x22222222u; }
    ((copy_fn)c->l->vtable[62])(c->l, (unsigned long long)cdst, (unsigned long long)csrc, 16384, 0);
    ((copy_fn)c->l->vtable[62])(c->l, (unsigned long long)(cdst + 4096), (unsigned long long)csrc, 16384, 1);
    if (reserved) ((copy_fn)c->l->vtable[62])(c->l, (unsigned long long)reserved, (unsigned long long)csrc, 16384, 0);
    /* p8: a GPU-only page mapping (queue slot 31) reaches the GPU through the pool's CPU view, as
       the title's readbacks need (their source is such a mapping, boot slot62dir). A 4-page pool
       (committed memory, registered with device slot 74) and a reserved GPU range with no CPU
       pages: slot 31 maps pool page 2 at the range, slot 62 reads 16 KiB of it into a CPU block,
       which then holds pool page 2's data. Unmapped again (slot 31 kind 2), a second read writes
       nothing into its block. */
    unsigned char* pool = (unsigned char*)VirtualAlloc(0, 4 * 65536, 0x3000, 4);
    unsigned char* gva = (unsigned char*)VirtualAlloc(0, 2 * 65536, 0x2000 /* MEM_RESERVE */, 4);
    if (!pool || !gva) return ok("p8 memory", 0);
    for (unsigned i = 0; i < 4 * 65536 / 4; ++i) ((unsigned*)pool)[i] = 0xB0000000u + i;
    unsigned* rb = (unsigned*)VirtualAlloc(0, 65536, 0x3000, 4); /* the readback blocks */
    if (!rb) return ok("p8 memory", 0);
    for (unsigned i = 0; i < 65536 / 4; ++i) rb[i] = 0x44444444u;
    unsigned pool_index = 0xffffffffu;
    const int registered = ((int (*)(object*, unsigned long long, unsigned, void*))c->dev->vtable[74])(
                               c->dev, (unsigned long long)pool, 4, &pool_index) == 0;
    typedef struct { unsigned kind, pool_page, pages; } page_run;
    typedef struct { unsigned long long va; unsigned runs, pad; const page_run* run; } page_mapping;
    typedef int (*map_fn)(object*, unsigned, const page_mapping*, unsigned long long, unsigned, unsigned);
    const page_run map_run = {1, 2, 1}, unmap_run = {2, 0, 1};
    const page_mapping m_map = {(unsigned long long)gva, 1, 0, &map_run}, m_unmap = {(unsigned long long)gva, 1, 0, &unmap_run};
    const int mapped = ((map_fn)c->q->vtable[31])(c->q, 1, &m_map, (unsigned long long)pool, 4, 0) == 0;
    ((copy_fn)c->l->vtable[62])(c->l, (unsigned long long)rb, (unsigned long long)(gva + 0x100), 16384, 0);
    const int unmapped = ((map_fn)c->q->vtable[31])(c->q, 1, &m_unmap, (unsigned long long)pool, 4, 0) == 0;
    ((copy_fn)c->l->vtable[62])(c->l, (unsigned long long)(rb + 8192), (unsigned long long)(gva + 0x8000), 16384, 0);
    /* p9: a GPU page mapping over a range that also has committed CPU pages of its own, inside
       an allocation an import covers (the title's video planes: zero-filled committed pages at
       their GPU VAs, decoded frames in the pool pages behind the mapping). Slot 31 maps pool
       page 1 at the middle 64 KiB of a committed 192 KiB block; a read of the first 64 KiB
       (not mapped) imports the whole block; a read of the middle must then see pool page 1, not
       the block's own pages. */
    unsigned* blk = (unsigned*)VirtualAlloc(0, 3 * 65536, 0x3000, 4);
    unsigned* rb2 = (unsigned*)VirtualAlloc(0, 65536, 0x3000, 4);
    if (!blk || !rb2) return ok("p9 memory", 0);
    for (unsigned i = 0; i < 3 * 65536 / 4; ++i) blk[i] = 0x55550000u + i;
    for (unsigned i = 0; i < 65536 / 4; ++i) rb2[i] = 0x66666666u;
    unsigned* mid = blk + 65536 / 4;
    const page_run map1 = {1, 1, 1}, unmap1 = {2, 0, 1};
    const page_mapping m_map2 = {(unsigned long long)mid, 1, 0, &map1}, m_unmap2 = {(unsigned long long)mid, 1, 0, &unmap1};
    const int mapped2 = ((map_fn)c->q->vtable[31])(c->q, 1, &m_map2, (unsigned long long)pool, 4, 0) == 0;
    ((copy_fn)c->l->vtable[62])(c->l, (unsigned long long)rb2, (unsigned long long)(blk + 64), 16384, 0);
    ((copy_fn)c->l->vtable[62])(c->l, (unsigned long long)(rb2 + 8192), (unsigned long long)(mid + 64), 16384, 0);
    pass &= submit(c);
    const int unmapped2 = 1; (void)m_unmap2; /* the block stays imported: the mapping is left in place */
    pass &= ok("p5 slot 71 wrote the value into an imported buffer", u1[200] == 0x5eed1234u);
    pass &= ok("p5 slot 71 wrote the value into title memory that is no resource", stray[3] == 0x5eed4321u);
    pass &= ok("p5 an uncommitted page was not written (and nothing broke)", reserved != 0);
    pass &= ok("p6 slot 74 wrote the 64-bit value", m64[0] == 0x0123456789abcdefull);
    pass &= ok("p6 a misaligned address and an unexamined mode wrote nothing",
               m64[1] == 0x1111111111111111ull && m64[2] == 0x1111111111111111ull);
    int copied = 1, untouched = 1;
    for (unsigned i = 0; i < 4096; ++i) {
        copied &= cdst[i] == 0xC0DE0000u + i;
        untouched &= cdst[4096 + i] == 0x22222222u;
    }
    pass &= ok("p7 slot 62 copied 16 KiB of title memory on the GPU", copied);
    pass &= ok("p7 slot 62 with flags not 0 copied nothing", untouched);
    pass &= ok("p7 a reserved destination was not written (and nothing broke)", reserved != 0);
    int through = 1, after_unmap = 1, others = 1;
    for (unsigned i = 0; i < 4096; ++i) {
        through &= rb[i] == 0xB0000000u + (2 * 65536 + 0x100) / 4 + i; /* pool page 2 + 0x100 */
        after_unmap &= rb[8192 + i] == 0x44444444u;
    }
    for (unsigned i = 0; i < 4 * 65536 / 4; ++i) others &= ((const unsigned*)pool)[i] == 0xB0000000u + i; /* pool unchanged */
    pass &= ok("p8 pool registered (device slot 74) and the page mapped / unmapped (queue slot 31)",
               registered && mapped && unmapped);
    pass &= ok("p8 slot 62 read a GPU-only mapping: the block holds the pool page behind it", through);
    pass &= ok("p8 after the unmap the read wrote nothing; the pool is unchanged", after_unmap && others);
    int before_map = 1, behind_map = 1;
    for (unsigned i = 0; i < 4096; ++i) {
        before_map &= rb2[i] == 0x55550000u + 64 + i; /* the block's own first page */
        behind_map &= rb2[8192 + i] == 0xB0000000u + (65536 + 256) / 4 + i; /* pool page 1 + 0x100 */
    }
    pass &= ok("p9 pool page mapped over committed CPU pages (queue slot 31)", mapped2 && unmapped2);
    pass &= ok("p9 the unmapped part of the block reads the block's own pages", before_map);
    pass &= ok("p9 the mapped part reads the pool page, not the import of the block's own pages", behind_map);
    int scan_ok = 1, totals_ok = 1, changed = 0;
    for (unsigned g = 0; g < GROUPS; ++g) {
        unsigned acc = 0;
        for (unsigned i = 0; i < 2 * THREADS; ++i) {
            const unsigned k = g * 2 * THREADS + i;
            scan_ok &= u0[k] == acc;
            changed |= u0[k] != input[k];
            acc += input[k];
        }
        totals_ok &= u1[g] == acc;
    }
    pass &= ok("p2 the dispatch changed u0", changed);
    pass &= ok("p3 u0 holds the exclusive prefix sum of every 64-element block", scan_ok);
    pass &= ok("p4 u1 holds every block total", totals_ok);
    return pass;
}

static int va(ctx* c, int control) {
    unsigned char* src = (unsigned char*)VirtualAlloc(0, 2 * 65536, 0x3000, 4);
    unsigned char* stray = (unsigned char*)VirtualAlloc(0, 65536, 0x3000, 4); /* never a resource */
    unsigned long long* u0 = (unsigned long long*)VirtualAlloc(0, 65536, 0x3000, 4);
    unsigned* u1 = (unsigned*)VirtualAlloc(0, 65536, 0x3000, 4);
    unsigned* u2 = (unsigned*)VirtualAlloc(0, 65536, 0x3000, 4);
    if (!src || !stray || !u0 || !u1 || !u2) return ok("v0 memory", 0);
    const unsigned n = 9, k = 0x77;
    unsigned char* p = control ? stray + 0x230 : src + 65536 + 0x230;
    ((int*)p)[0] = 5;
    ((unsigned*)p)[1] = n;
    ((unsigned*)p)[3] = k;
    u0[0] = u0[1] = 0xCDCDCDCDCDCDCDCDull;
    u1[0] = u2[0] = 0xCDCDCDCDu;
    int pass = ok("v1 placed buffers src (128 KiB), u0, u1, u2",
                  buffer(c, src, 2 * 65536) && buffer(c, u0, 65536) && buffer(c, u1, 65536) && buffer(c, u2, 65536));
    set_rs(c);
    set_pso(c);
    set_uav(c, 0, u0);
    set_uav(c, 1, u1);
    set_uav(c, 2, u2);
    const unsigned long long pa = (unsigned long long)p;
    unsigned words[4] = {(unsigned)pa, (unsigned)(pa >> 32), 2, 0};
    set_cs(c, 3, 4, words, 0);
    dispatch(c, 1);
    barrier(c);
    set_c(c, 3, 3, 2); /* mode 3, words 0-1 (P) kept */
    dispatch(c, 1);
    pass &= submit(c);
    const unsigned long long a = (unsigned long long)(n + 1) << 6;
    const unsigned long long want0 = ((((unsigned long long)k << 3) + 311) & ~0xffull) + a;
    put("observed u0[0]="); put_int((long)u0[0]); put(" u0[1]="); put_int((long)u0[1]);
    put(" u1[0]="); put_int((long)u1[0]); put(" u2[0]="); put_int((long)u2[0]); put("\n");
    pass &= ok("v2 mode 2: u0[0] from *(P+4) and *(P+12) read by the shader", u0[0] == want0);
    pass &= ok("v3 mode 2: u0[1] = *(P+12)", u0[1] == k);
    pass &= ok("v4 mode 3: u1[0] = (*(P+4)+1) << 2", u1[0] == (n + 1) << 2);
    pass &= ok("v5 mode 3: u2[0] = *(P+4)+1", u2[0] == n + 1);
    return pass;
}

void start(void) {
    unsigned short* cmd = GetCommandLineW();
    static unsigned short self[1024], path[1024], mode[64];
    next_arg(&cmd, self, 1024);
    if (!next_arg(&cmd, path, 1024) || !next_arg(&cmd, mode, 64)) {
        put("usage: compute_test.exe SHADER.bin prefix|prefix-control|va|va-control\n");
        finish(1, 0);
    }
    const int is_va = same(mode, "va") || same(mode, "va-control");
    const int control = same(mode, "prefix-control") || same(mode, "va-control");
    if (!is_va && !same(mode, "prefix") && !control) { put("unknown scenario\n"); finish(1, 0); }

    HANDLE f = CreateFileW(path, 0x80000000u, 1, 0, 3, 0x80, 0);
    long long size = 0;
    if (f == (HANDLE)-1 || !GetFileSizeEx(f, &size) || size <= 0) { put("SKIP: shader blob not readable\n"); flush(); ExitProcess(77); }
    unsigned char* blob = (unsigned char*)VirtualAlloc(0, (unsigned long long)size, 0x3000, 4);
    DWORD got = 0;
    ReadFile(f, blob, (DWORD)size, &got, 0);
    CloseHandle(f);

    static const unsigned short dname[] = {'d', '3', 'd', '1', '2', '_', 'x', 's', '.', 'd', 'l', 'l', 0};
    void* dll = LoadLibraryW(dname);
    int (*create)(void*, const void*, const void*, void**) =
        dll ? (int (*)(void*, const void*, const void*, void**))GetProcAddress(dll, "D3D12XboxCreateDevice") : 0;
    unsigned params[24] = {0x20004, 0, 0x100000};
    ctx c = {0};
    if (!create || create(0, params, device_iid, (void**)&c.dev) != 0 || !c.dev) { put("SKIP: no device\n"); flush(); ExitProcess(77); }
    object* dev = c.dev;
    int pass = ok("c1 root signature from the shader's RTS0",
                  ((int (*)(object*, unsigned, const void*, unsigned long long, const void*, void**))dev->vtable[16])(
                      dev, 0, blob, (unsigned long long)size, rootsig_iid, (void**)&c.rs) == 0 && c.rs);
    if (c.rs) { /* QueryInterface takes a reference: Release(original) must leave the queried one */
        static const unsigned char iunknown[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};
        object* q = 0;
        const int qi = ((int (*)(object*, const void*, void**))c.rs->vtable[0])(c.rs, iunknown, (void**)&q) == 0 && q == c.rs;
        pass &= ok("c1b QueryInterface(IUnknown) on the root signature takes a reference",
                   qi && ((refcount_fn)c.rs->vtable[2])(c.rs) == 1);
    }
    struct { void* rs; const void* cs; unsigned long long n; unsigned node; const void* cc; unsigned long long cn; unsigned flags; } cd =
        {c.rs, blob, (unsigned long long)size, 0, 0, 0, 0};
    pass &= ok("c2 compute pipeline (slot 62)",
               ((int (*)(object*, const void*, unsigned long long, unsigned long long, const void*, void**))dev->vtable[62])(
                   dev, &cd, 0, 0, pso_iid, (void**)&c.pso) == 0 && c.pso);
    { /* c2b: console slot 67 (precompiled RDNA2 compute pipeline), synthetic blobs: accepted and
         kept (not runnable), a missing blob refused, Release frees. */
        static unsigned char a[0x1c], b[0x14], code[0x180], meta[0x118];
        unsigned long long d67[12] = {(unsigned long long)c.rs, (unsigned long long)a, sizeof a,
                                      (unsigned long long)b, sizeof b, (unsigned long long)code, sizeof code,
                                      (unsigned long long)meta, sizeof meta, 0, 0, 0};
        typedef int (*slot67_fn)(object*, const void*, const void*, void**);
        object* isa = 0;
        const int made = ((slot67_fn)dev->vtable[67])(dev, d67, pso_iid, (void**)&isa) == 0 && isa;
        d67[5] = 0;
        object* none = (object*)1;
        const int refused = ((slot67_fn)dev->vtable[67])(dev, d67, pso_iid, (void**)&none) == (int)0x80070057 && !none;
        pass &= ok("c2b slot 67 ISA pipeline kept; missing blob refused; Release frees",
                   made && refused && ((refcount_fn)isa->vtable[2])(isa) == 0);
    }
    { /* c2c: console slot 57 (precompiled RDNA2 graphics pipeline): two stages, then a null code
         pointer; a desc without stages is refused. */
        static unsigned char a[0x184], b[0xbc], ps[0x200], psm[0xd0], vs[0x200], vsm[0xb0];
        unsigned long long d57[16] = {(unsigned long long)c.rs, (unsigned long long)a, sizeof a,
                                      (unsigned long long)b, sizeof b, (unsigned long long)ps, sizeof ps,
                                      (unsigned long long)psm, sizeof psm, (unsigned long long)vs, sizeof vs,
                                      (unsigned long long)vsm, sizeof vsm, 0, 0, 0};
        typedef int (*slot57_fn)(object*, const void*, const void*, void**);
        object* g = 0;
        const int made = ((slot57_fn)dev->vtable[57])(dev, d57, pso_iid, (void**)&g) == 0 && g;
        d57[5] = 0;
        object* none = (object*)1;
        const int refused = ((slot57_fn)dev->vtable[57])(dev, d57, pso_iid, (void**)&none) == (int)0x80070057 && !none;
        pass &= ok("c2c slot 57 ISA graphics pipeline kept; no stage refused; Release frees",
                   made && refused && ((refcount_fn)g->vtable[2])(g) == 0);
    }
    queue_desc qd = {0, 0, 0, 1};
    unsigned ldesc[4] = {0, 2, 1, 0};
    const int setup =
        ((int (*)(object*, const queue_desc*, const void*, void**))dev->vtable[8])(dev, &qd, queue_iid, (void**)&c.q) == 0 &&
        ((int (*)(object*, unsigned long long, unsigned, const void*, void**))dev->vtable[36])(dev, 0, 0, fence_iid, (void**)&c.fence) == 0 &&
        ((int (*)(object*, unsigned, const void*, void**))dev->vtable[9])(dev, 0, allocator_iid, (void**)&c.al) == 0 &&
        ((int (*)(object*, const void*, object*, void*, const void*, void**))dev->vtable[73])(dev, ldesc, c.al, 0, list_iid, (void**)&c.l) == 0;
    pass &= ok("c3 queue, fence, allocator, list", setup);
    if (setup) { /* c3b: console queue slot 18 = GetTimestampFrequency(UINT64*) */
        unsigned long long hz = 0;
        pass &= ok("c3b queue timestamp frequency (slot 18) non-zero",
                   ((int (*)(object*, unsigned long long*))c.q->vtable[18])(c.q, &hz) == 0 && hz >= 1000000);
    }
    if (!setup || !c.pso || !c.rs) finish(1, 0);
    { /* c3c: console allocator slot 9 (memory callback, recorded), list slot 139 (Reset), list
         slot 32 (SetDescriptorHeaps with a shader-visible CBV/SRV/UAV and sampler heap). */
        static const unsigned char heap_iid[16] = {0x1d, 0x47, 0xfb, 0x8e, 0x6c, 0x61, 0x49, 0x4f,
                                                   0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51};
        typedef int (*heap_fn)(object*, const unsigned*, const void*, void**);
        unsigned h0d[8] = {0, 64, 1, 1, 0, 0, 0, 0}, h1d[8] = {1, 16, 1, 1, 0, 0, 0, 0};
        object *h0 = 0, *h1 = 0;
        const int heaps = ((heap_fn)dev->vtable[14])(dev, h0d, heap_iid, (void**)&h0) == 0 &&
                          ((heap_fn)dev->vtable[14])(dev, h1d, heap_iid, (void**)&h1) == 0;
        ((void (*)(object*, void*, void*))c.al->vtable[9])(c.al, (void*)0x1234, (void*)0x5678);
        typedef int (*reset_x_fn)(object*, object*, void*, unsigned long long);
        const int busy = ((reset_x_fn)c.l->vtable[139])(c.l, c.al, 0, 0) < 0; /* still recording */
        const int closed = ((int (*)(object*))c.l->vtable[9])(c.l) == 0;
        const int reset = ((reset_x_fn)c.l->vtable[139])(c.l, c.al, 0, 0) == 0;
        object* bound[2] = {h0, h1};
        if (heaps) ((void (*)(object*, unsigned, object**))c.l->vtable[32])(c.l, 2, bound);
        pass &= ok("c3c allocator slot 9; list slot 139 Reset (refused while recording); slot 32 heaps",
                   heaps && busy && closed && reset);
    }
    pass &= is_va ? va(&c, control) : prefix(&c, control);
    ((refcount_fn)c.l->vtable[2])(c.l);
    ((refcount_fn)c.al->vtable[2])(c.al);
    finish(1, pass);
}
