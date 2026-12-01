/* Functional test of our xmem.dll (libs/runtime/xmem) under Wine (own code, no CRT).
 *
 * Builds (cmake/RuntimeFixtures.cmake):
 *   xmem/xmem_test.exe + xmem.dll        expected: exit 0, stdout = expected-xmem-pass.txt
 *   xmem-control/ + fault-injected dll   XMEM_FAULT_NO_PLACEHOLDER: plain reservations, so
 *                                        physical pages cannot be placed: exit 1
 *   xmem_stub.exe (-DXMEM_CALL_STUB)     an unimplemented export must log and exit 86
 * Exit codes: 0 PASS, 1 a check failed.
 */
#include "../tls/common.h"

typedef unsigned long long u64;

__declspec(dllimport) u64 VirtualQuery(const void*, void*, u64);
__declspec(dllimport) DWORD GetLastError(void);
__declspec(dllimport) void OutputDebugStringA(const char*);

__declspec(dllimport) void* XMemVirtualAlloc(void*, u64, DWORD, u64, DWORD);
__declspec(dllimport) BOOL XMemIsToolsMemAvailable(void);
__declspec(dllimport) BOOL XMemAllocatePhysicalPages(u64, u64*, u64*);
__declspec(dllimport) BOOL XMemFreePhysicalPages(u64, const u64*);
__declspec(dllimport) void* XMemMapPhysicalPages(void*, u64, const u64*);
__declspec(dllimport) BOOL XMemMapPhysicalPagesScatter(void* const*, u64, const u64*);
__declspec(dllimport) void* XMemAlloc(u64, u64);
__declspec(dllimport) void XMemFree(void*, u64);
__declspec(dllimport) u64 XMemVirtualQuery(void*, void*, u64);
__declspec(dllimport) void* XMemAllocDefault(u64, u64);
__declspec(dllimport) void XMemFreeDefault(void*, u64);

#define PAGE (64ull << 10)
#define MIB (1ull << 20)
#define GIB (1ull << 30)

typedef struct {
    void* base;
    void* allocation_base;
    DWORD allocation_protect;
    unsigned short partition;
    u64 region_size;
    DWORD state, protect, type;
} basic_information;

static DWORD state_of(const void* at) {
    basic_information info;
    memset(&info, 0, sizeof info);
    VirtualQuery(at, &info, sizeof info);
    return info.state;
}
/* Unmapped: reserved again, or a hidden page of a view (committed, PAGE_NOACCESS: any access
   faults; xmem unmaps a page inside one of its views that way, boot n1). */
static int unmapped(const void* at) {
    basic_information info;
    memset(&info, 0, sizeof info);
    VirtualQuery(at, &info, sizeof info);
    return info.state == 0x2000 || (info.state == 0x1000 && (info.protect & 0xff) == 0x01);
}
static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }
#define U32(p) (*(volatile unsigned*)(p))

void start(void) {
#ifdef XMEM_CALL_STUB
    put("calling the XMemVirtualQuery stub\n");
    flush();
    XMemVirtualQuery((void*)0x1234, 0, 0);
    put("stub returned\n");
    finish(1, 0);
#endif
    int pass = 1;
    /* Loading xmem.dll installs the debug-string log (rt/debug_output.hpp): the test requires
       `debug-output: xmem-test debug string 42` on stderr (cmake/RuntimeFixtures.cmake). */
    OutputDebugStringA("xmem-test debug string 42\n");
    /* The game's first call (boot-20261127T024524Z-args1), with protect PAGE_READWRITE. */
    const u64 big = 24 * GIB;
    char* base = XMemVirtualAlloc(0, big, 0x20402000u, 0x21, 0x04);
    pass &= ok("x1 24 GiB 64K-page reservation granted", base != 0);
    if (!base) finish(1, 0);
    pass &= ok("x1 inside [4 GiB, 2^40)", (u64)base >= 4 * GIB && (u64)base + big - 1 < (1ull << 40));
    pass &= ok("x1 reserved, not committed", state_of(base) == 0x2000);

    u64 pages[4] = {0}, n = 4;
    pass &= ok("x2 4 physical pages allocated", XMemAllocatePhysicalPages(0, &n, pages) && n == 4);
    int numbers_ok = 1;
    for (int i = 0; i < 4; i++) numbers_ok &= pages[i] != 0 && pages[i] % 16 == 0 && (i == 0 || pages[i] != pages[i - 1]);
    pass &= ok("x2 page numbers nonzero, distinct, multiples of 16", numbers_ok);

    pass &= ok("x3 pages 0-1 mapped at the base", XMemMapPhysicalPages(base, 2, pages) == base);
    if (state_of(base) != 0x1000) finish(1, 0); /* nothing below can be touched */
    U32(base) = 0xaaaa0000u;
    U32(base + PAGE) = 0xbbbb0000u;
    pass &= ok("x3 both pages hold their writes", U32(base) == 0xaaaa0000u && U32(base + PAGE) == 0xbbbb0000u);

    void* where[2] = {base + 2 * PAGE, base + 3 * PAGE};
    pass &= ok("x4 scatter shows pages 0-1 again at slots 2-3", XMemMapPhysicalPagesScatter(where, 2, pages));
    pass &= ok("x4 slot 2 aliases page 0", U32(base + 2 * PAGE) == 0xaaaa0000u);
    U32(base + 3 * PAGE) = 0xbbbb1111u;
    pass &= ok("x4 a write through slot 3 shows at slot 1", U32(base + PAGE) == 0xbbbb1111u);

    pass &= ok("x5 slot 0 unmapped (null pages)", XMemMapPhysicalPages(base, 1, 0) == base);
    pass &= ok("x5 slot 0 reserved again", unmapped(base));
    pass &= ok("x5 slot 2 still shows page 0", U32(base + 2 * PAGE) == 0xaaaa0000u);

    pass &= ok("x6 page 2 mapped at slot 0", XMemMapPhysicalPages(base, 1, &pages[2]) == base);
    pass &= ok("x6 fresh page reads zero", U32(base) == 0u);
    pass &= ok("x7 page 3 replaces page 1 at slot 1", XMemMapPhysicalPages(base + PAGE, 1, &pages[3]) == base + PAGE);
    pass &= ok("x7 slot 1 now reads zero", U32(base + PAGE) == 0u);
    pass &= ok("x7 slot 3 still shows page 1", U32(base + 3 * PAGE) == 0xbbbb1111u);

    const u64 bogus = 0x7;
    pass &= ok("x8 an unknown page number is refused", XMemMapPhysicalPages(base + 4 * PAGE, 1, &bogus) == 0);

    void* all[4] = {base, base + PAGE, base + 2 * PAGE, base + 3 * PAGE};
    pass &= ok("x9 all slots unmapped (scatter, null pages)", XMemMapPhysicalPagesScatter(all, 4, 0));
    pass &= ok("x9 pages freed", XMemFreePhysicalPages(4, pages));
    pass &= ok("x9 a second free is refused", !XMemFreePhysicalPages(1, pages));

    pass &= ok("x10 no tools memory", XMemIsToolsMemAvailable() == 0);

    char* big_pages = XMemVirtualAlloc(0, 4 * MIB, 0x20000000u | 0x3000u, 0x3, 0x04);
    pass &= ok("x11 2 MiB-page commit is 2 MiB aligned above 4 GiB",
               big_pages && ((u64)big_pages & (2 * MIB - 1)) == 0 && (u64)big_pages >= 4 * GIB);
    if (big_pages) { U32(big_pages + 4 * MIB - 4) = 1; pass &= ok("x11 last word writable", U32(big_pages + 4 * MIB - 4) == 1); }

    char* low = XMemVirtualAlloc(0, 16 * MIB, 0x3000u, 0x7, 0x04);
    pass &= ok("x12 32-bit commit below 4 GiB", low && (u64)low + 16 * MIB - 1 <= 0xffffffffull);

    void* again = XMemVirtualAlloc(low, 16 * MIB, 0x2000u, 0x7, 0x04);
    pass &= ok("x13 reserving over an allocation fails with a host error", again == 0 && GetLastError() != 0);

    /* The title's render-target budget block (boot hook1: size 64 MiB, attributes 0x808000). */
    char* block = XMemAllocDefault(64 * MIB, 0x808000);
    pass &= ok("x14 XMemAllocDefault 64 MiB: 64 KiB aligned, zeroed",
               block && ((u64)block & 0xffff) == 0 && U32(block) == 0 && U32(block + 64 * MIB - 4) == 0);
    if (block) { U32(block + 64 * MIB - 4) = 7; XMemFreeDefault(block, 0x808000); }
    pass &= ok("x14 XMemFreeDefault releases the region", block && state_of(block) == 0x10000 /* MEM_FREE */);
    /* x16 a run of consecutive pages is one view; replacing its middle page keeps the other
       pages' contents (the view is split, its outer parts mapped again). */
    {
        u64 run[5];
        u64 m = 5;
        char* r = XMemVirtualAlloc(0, 4 * PAGE, 0x20402000u, 0x21, 0x04);
        int ok16 = r && XMemAllocatePhysicalPages(0, &m, run) && m == 5 && XMemMapPhysicalPages(r, 4, run) == r;
        pass &= ok("x16 4 consecutive pages mapped", ok16);
        if (ok16) {
            for (int i = 0; i < 4; ++i) U32(r + i * PAGE + 8) = 0x1000 + i;
            U32(r + 1 * PAGE + PAGE - 4) = 0xBEEF;
            pass &= ok("x16 page 4 replaces slot 2", XMemMapPhysicalPages(r + 2 * PAGE, 1, &run[4]) == r + 2 * PAGE);
            pass &= ok("x16 slots 0, 1 and 3 keep their pages", U32(r + 8) == 0x1000 && U32(r + PAGE + 8) == 0x1001 &&
                       U32(r + 2 * PAGE - 4) == 0xBEEF && U32(r + 3 * PAGE + 8) == 0x1003);
            pass &= ok("x16 slot 2 shows page 4 (fresh, zero)", U32(r + 2 * PAGE + 8) == 0);
            pass &= ok("x16 page 2 again at slot 2 still has its data", XMemMapPhysicalPages(r + 2 * PAGE, 1, &run[2]) == r + 2 * PAGE &&
                       U32(r + 2 * PAGE + 8) == 0x1002);
            pass &= ok("x16 unmapping the whole run", XMemMapPhysicalPages(r, 4, 0) == r && state_of(r + PAGE) != 0x1000);
            pass &= ok("x16 pages freed", XMemFreePhysicalPages(5, run));
        }
    }
    /* x17 regression: freeing the physical pages of a mapped run, then replacing part of the run,
       must map the rest again from the freed allocation (its section stays open while views show
       it), even when a new allocation could reuse the old section handle value. */
    {
        u64 a[2], bpage[1];
        u64 na = 2, nb = 1;
        char* r = XMemVirtualAlloc(0, 2 * PAGE, 0x20402000u, 0x21, 0x04);
        int ok17 = r && XMemAllocatePhysicalPages(0, &na, a) && na == 2 && XMemMapPhysicalPages(r, 2, a) == r;
        pass &= ok("x17 run of 2 pages mapped", ok17);
        if (ok17) {
            U32(r + 8) = 0xA0; U32(r + PAGE + 8) = 0xA1;
            pass &= ok("x17 pages freed while mapped", XMemFreePhysicalPages(2, a));
            pass &= ok("x17 still readable after free", U32(r + PAGE + 8) == 0xA1);
            pass &= ok("x17 new allocation", XMemAllocatePhysicalPages(0, &nb, bpage) && nb == 1);
            pass &= ok("x17 new page replaces slot 0", XMemMapPhysicalPages(r, 1, bpage) == r);
            pass &= ok("x17 slot 1 still shows the freed allocation's page", U32(r + PAGE + 8) == 0xA1 && U32(r + 8) == 0);
            pass &= ok("x17 unmapped and freed", XMemMapPhysicalPages(r, 2, 0) == r && XMemFreePhysicalPages(1, bpage));
        }
    }
    unsigned* small = XMemAllocDefault(100, 0);
    pass &= ok("x15 XMemAllocDefault 100 bytes: zeroed", small && small[0] == 0 && small[24] == 0);
    if (small) XMemFreeDefault(small, 0);
    /* The fixture exports no __XMemAllocationHooks__: XMemAlloc / XMemFree use the default
     * allocator (with the title's hooks they go through them; boot s12). */
    unsigned* via = XMemAlloc(0x60000, 0xf0814000ull);
    pass &= ok("x18 XMemAlloc without title hooks: default allocator, zeroed", via && via[0] == 0 && via[0x60000 / 4 - 1] == 0);
    if (via) { via[7] = 0x77; XMemFree(via, 0xf0814000ull); }
    finish(1, pass);
}
