/* Hidden pages of xmem.dll under Wine: readers read page 0 of a 2-page view while the main thread
 * unmaps page 1 and maps both pages again as one run, 2000 times, as the title's scatter batches
 * do (boot n1). xmem hides and shows page 1 (PAGE_NOACCESS / PAGE_READWRITE) and never maps page 0 again, so the readers
 * never fault and never see other bytes; page 1 itself faults while unmapped and shows its
 * bytes again afterwards. Boot n1: the old split re-mapped such neighbours, and on this host a
 * page being mapped reads as zeros for a moment (scratch host_window.c) or faults.
 * Expected: exit 0, "result PASS". XMEM_HIDE=0 (always split): the readers fault (control,
 * exit 1). */
#include "../tls/common.h"
typedef unsigned long long u64;
__declspec(dllimport) void* XMemVirtualAlloc(void*, u64, DWORD, u64, DWORD);
__declspec(dllimport) BOOL XMemAllocatePhysicalPages(u64, u64*, u64*);
__declspec(dllimport) void* XMemMapPhysicalPages(void*, u64, const u64*);
__declspec(dllimport) BOOL XMemMapPhysicalPagesScatter(void* const*, u64, const u64*);
__declspec(dllimport) void* AddVectoredExceptionHandler(DWORD, long (*)(void*));
__declspec(dllimport) DWORD GetCurrentThreadId(void);
#define PAGE (64ull << 10)
#define READERS 4
static volatile char* g_base;
static volatile int g_stop, g_bad;
static volatile long g_reader_faults, g_page1_faults;
static volatile u64 g_reads;
static volatile DWORD g_main;
static volatile int g_probe; /* the main thread is probing page 1 */

static long first_handler(void* pointers) {
    const unsigned char* rec = *(unsigned char* const*)pointers;
    if (*(const DWORD*)rec != 0xC0000005u) return 0;
    const u64 addr = *(const u64*)(rec + 40);
    if (GetCurrentThreadId() == g_main && g_probe && addr >= (u64)g_base + PAGE && addr < (u64)g_base + 2 * PAGE) {
        __atomic_add_fetch(&g_page1_faults, 1, __ATOMIC_RELAXED);
        /* skip the probing load: rip += 2 for "mov eax, [rcx]" emitted below */
        unsigned char* ctx = ((unsigned char* const*)pointers)[1];
        *(u64*)(ctx + 0xf8) += 2;
        *(u64*)(ctx + 0x78) = 0xdeadu; /* rax */
        return -1;
    }
    if (GetCurrentThreadId() != g_main) __atomic_add_fetch(&g_reader_faults, 1, __ATOMIC_RELAXED);
    return 0; /* xmem's handler (or the end of the chain) decides */
}
static unsigned probe_page1(void) {
    unsigned v;
    g_probe = 1;
    __asm__ volatile("movl (%1), %0" : "=a"(v) : "c"(g_base + PAGE) : "memory"); /* 8b 01 */
    g_probe = 0;
    return v;
}
static DWORD __stdcall reader(void* arg) {
    (void)arg;
    while (!g_stop) {
        if (*(volatile unsigned*)g_base != 0x11111111u) g_bad = 1;
        __atomic_add_fetch(&g_reads, 1, __ATOMIC_RELAXED);
    }
    return 0;
}
void start(void) {
    char* base = XMemVirtualAlloc(0, 4 * PAGE, 0x20402000u, 0x21, 0x04);
    u64 pages[2] = {0}, n = 2;
    if (!base || !XMemAllocatePhysicalPages(0, &n, pages)) { put("setup failed\n"); finish(1, 0); }
    void* addrs[2] = {base, base + PAGE};
    if (!XMemMapPhysicalPagesScatter(addrs, 2, pages)) { put("map failed\n"); finish(1, 0); } /* one 2-page view */
    *(volatile unsigned*)base = 0x11111111u;
    *(volatile unsigned*)(base + PAGE) = 0x22222222u;
    g_base = base;
    g_main = GetCurrentThreadId();
    AddVectoredExceptionHandler(1, first_handler);
    HANDLE t[READERS];
    int ok = 1;
    for (int r = 0; r < READERS; r++) ok &= (t[r] = CreateThread(0, 0, reader, 0, 0, 0)) != 0;
    int unmapped_faults = 1, shown_again = 1;
    const u64 none = 0;
    for (int i = 0; i < 2000 && ok; i++) {
        void* one[1] = {base + PAGE};
        ok = XMemMapPhysicalPagesScatter(one, 1, &none) != 0; /* unmap page 1 */
        if (i < 50) unmapped_faults &= probe_page1() == 0xdeadu;
        ok = ok && XMemMapPhysicalPagesScatter(addrs, 2, pages) != 0; /* both again, one run */
        if (i < 50) shown_again &= probe_page1() == 0x22222222u;
    }
    g_stop = 1;
    for (int r = 0; r < READERS; r++) ok &= join(t[r]);
    check("h1 page 1 faults while unmapped", unmapped_faults, 1);
    check("h2 page 1 shows its bytes again when mapped again", shown_again, 1);
    check("h3 readers of page 0 never faulted", g_reader_faults == 0, 1);
    check("h4 readers of page 0 always saw its bytes", !g_bad && g_reads > 0, 1);
    finish(ok, unmapped_faults && shown_again && g_reader_faults == 0 && !g_bad && g_reads > 0);
}
