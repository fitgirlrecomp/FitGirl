/* Remap window test, late handler: as xmem_window.c (readers on page 0 of a 2-page view while
 * page 1 keeps changing), but another vectored handler runs before xmem's and takes ~5 ms per
 * access violation (in the title's boot that is d3d12_xs's crash diagnostics, registered after
 * xmem with first = 1: it logs every register before xmem's handler is asked), and the main
 * thread places pages in a second region after every split. By the time xmem's handler sees the
 * fault, the split's window has closed and later windows (the second region) followed it.
 * Boot n1 (30/11/2026): five threads faulted on live objects at 0x5a7a0b000-0x5a7a1c000 that
 * were mapped again moments later; only one fault was retried, the process died (exit 5).
 * Expected with xmem's fix: no fault reaches the end of the chain, exit 0, "result PASS".
 * Not checked here: what the readers see. Page 1 gets a different page each time, so the view is
 * split and page 0 mapped again, and on this host a page being mapped can read as zeros for a
 * moment (scratch host_window.c); xmem counts such splits ("split maps shown pages again"). The
 * unmap / same-page case, which xmem no longer splits, is xmem_hidden.c.
 * XMEM_REMAP_WINDOW=0: the readers fault (negative control, exit 5). */
#include "../tls/common.h"
typedef unsigned long long u64;
__declspec(dllimport) void* XMemVirtualAlloc(void*, u64, DWORD, u64, DWORD);
__declspec(dllimport) BOOL XMemAllocatePhysicalPages(u64, u64*, u64*);
__declspec(dllimport) void* XMemMapPhysicalPages(void*, u64, const u64*);
__declspec(dllimport) void* AddVectoredExceptionHandler(DWORD, long (*)(void*));
__declspec(dllimport) void Sleep(DWORD);
__declspec(dllimport) DWORD GetEnvironmentVariableA(const char*, char*, DWORD);
/* Experiment switches (diagnosis only; the tests use the defaults): W2_SLOW=0 no slow handler,
 * W2_OTHER=0 no later windows elsewhere, W2_READERS=n readers (1..4). */
static int env_int(const char* name, int def) {
    char v[8] = {0};
    return GetEnvironmentVariableA(name, v, sizeof v) == 1 ? v[0] - '0' : def;
}
#define PAGE (64ull << 10)
#define READERS 4
static volatile char* g_base;
static volatile int g_stop, g_bad;
static volatile long g_late;
static volatile u64 g_reads;
static volatile unsigned g_badval;

static long slow_first_handler(void* pointers) {
    const DWORD code = **(const DWORD* const*)pointers;
    if (code == 0xC0000005u) {
        __atomic_add_fetch(&g_late, 1, __ATOMIC_RELAXED);
        Sleep(5);
    }
    return 0; /* EXCEPTION_CONTINUE_SEARCH: xmem's handler decides */
}
static DWORD __stdcall reader(void* arg) {
    (void)arg;
    while (!g_stop) {
        const unsigned v = *(volatile unsigned*)g_base;
        if (v != 0x11111111u) { g_badval = v; g_bad = 1; }
        __atomic_add_fetch(&g_reads, 1, __ATOMIC_RELAXED);
    }
    return 0;
}
void start(void) {
    char* base = XMemVirtualAlloc(0, 4 * PAGE, 0x20402000u, 0x21, 0x04);
    char* other = XMemVirtualAlloc(0, 4 * PAGE, 0x20402000u, 0x21, 0x04);
    u64 pages[6] = {0}, n = 6;
    if (!base || !other || !XMemAllocatePhysicalPages(0, &n, pages)) { put("setup failed\n"); finish(1, 0); }
    if (XMemMapPhysicalPages(base, 2, pages) != base) { put("map failed\n"); finish(1, 0); }
    *(volatile unsigned*)base = 0x11111111u;
    g_base = base;
    const int slow = env_int("W2_SLOW", 1), others = env_int("W2_OTHER", 1), readers = env_int("W2_READERS", READERS);
    if (slow) AddVectoredExceptionHandler(1, slow_first_handler); /* runs before xmem's */
    HANDLE t[READERS];
    int ok = 1;
    for (int r = 0; r < readers; r++) ok &= (t[r] = CreateThread(0, 0, reader, 0, 0, 0)) != 0;
    for (int i = 0; i < 1500 && ok; i++) {
        u64 two[2] = {pages[0], pages[1 + i % 3]};
        ok = XMemMapPhysicalPages(base, 2, two) == base &&
             XMemMapPhysicalPages(base + PAGE, 1, &pages[1 + (i + 1) % 3]) == base + PAGE;
        /* later windows elsewhere: the split's window is no longer the last one */
        for (int k = 0; k < 4 * others && ok; k++)
            ok = XMemMapPhysicalPages(other + (u64)(k % 2) * PAGE, 1, &pages[4 + (i + k) % 2]) ==
                 other + (u64)(k % 2) * PAGE;
    }
    const int maps_ok = ok;
    g_stop = 1;
    int joined = 1;
    for (int r = 0; r < readers; r++) joined &= join(t[r]);
    ok &= joined;
    if (!maps_ok || !joined) {
        put("detail maps_ok="); put_int(maps_ok); put(" joined="); put_int(joined);
         put(" late_faults="); put_int(g_late); put("\n");
    }
    (void)g_badval;
    finish(1, check("w2 readers survive every fault with a slow handler ahead of xmem's and later windows elsewhere",
                    ok && g_reads > 0, 1));
}
