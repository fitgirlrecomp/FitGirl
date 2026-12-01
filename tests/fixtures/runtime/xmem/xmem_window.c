/* Remap window test of xmem.dll under Wine: a reader thread keeps reading page 0 of a 2-page
 * view while the main thread keeps changing page 1 (which unmaps and re-maps the whole view on
 * the host). With xmem's window handler the reader never faults: exit 0, "result PASS".
 * XMEM_REMAP_WINDOW=0 (no handler): the reader faults (negative control, nonzero exit).
 * What the reader sees is not checked: page 1 gets a different page, so the view is split and
 * page 0 mapped again, and on this host a page being mapped can read as zeros for a moment
 * (scratch host_window.c, no xmem involved; the old check failed 3 of 30 runs at 74b85dd too).
 * xmem counts such splits; the unmap / same-page case it no longer splits is xmem_hidden.c. */
#include "../tls/common.h"
typedef unsigned long long u64;
__declspec(dllimport) void* XMemVirtualAlloc(void*, u64, DWORD, u64, DWORD);
__declspec(dllimport) BOOL XMemAllocatePhysicalPages(u64, u64*, u64*);
__declspec(dllimport) void* XMemMapPhysicalPages(void*, u64, const u64*);
#define PAGE (64ull << 10)
static volatile char* g_base;
static volatile int g_stop, g_bad;
static volatile u64 g_reads;
static DWORD __stdcall reader(void* arg) {
    (void)arg;
    while (!g_stop) {
        if (*(volatile unsigned*)g_base != 0x11111111u) g_bad = 1;
        ++g_reads;
    }
    return 0;
}
void start(void) {
    char* base = XMemVirtualAlloc(0, 4 * PAGE, 0x20402000u, 0x21, 0x04);
    u64 pages[4] = {0}, n = 4;
    if (!base || !XMemAllocatePhysicalPages(0, &n, pages)) { put("setup failed\n"); finish(1, 0); }
    /* pages 0 and 1 as one 2-page view at the base */
    if (XMemMapPhysicalPages(base, 2, pages) != base) { put("map failed\n"); finish(1, 0); }
    *(volatile unsigned*)base = 0x11111111u;
    g_base = base;
    HANDLE t = CreateThread(0, 0, reader, 0, 0, 0);
    int ok = t != 0;
    for (int i = 0; i < 2000 && ok; i++) {
        /* the whole 2-page view again (page 0 stays pages[0]), then page 1 alone (a split) */
        u64 two[2] = {pages[0], pages[1 + i % 3]};
        ok = XMemMapPhysicalPages(base, 2, two) == base &&
             XMemMapPhysicalPages(base + PAGE, 1, &pages[1 + (i + 1) % 3]) == base + PAGE;
    }
    g_stop = 1;
    join(t);
    (void)g_bad;
    finish(1, check("w1 reader survived every fault while page 1 changed 4000 times (2000 whole-view, 2000 split)",
                    ok && g_reads > 0, 1));
}
