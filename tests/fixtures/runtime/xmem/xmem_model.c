/* Random consistency test of xmem placement (libs/runtime/xmem) under Wine: scatter maps / unmaps / single maps against a model.
   Each physical page holds a marker (its index) at offset 0; after every operation each slot must
   show the model's page (marker) or be reserved (unmapped). */
#include "../tls/common.h"
typedef unsigned long long u64;
__declspec(dllimport) void* XMemVirtualAlloc(void*, u64, DWORD, u64, DWORD);
__declspec(dllimport) BOOL XMemAllocatePhysicalPages(u64, u64*, u64*);
__declspec(dllimport) void* XMemMapPhysicalPages(void*, u64, const u64*);
__declspec(dllimport) BOOL XMemMapPhysicalPagesScatter(void* const*, u64, const u64*);
__declspec(dllimport) u64 VirtualQuery(const void*, void*, u64);
#define PAGE (64ull << 10)
#define SLOTS 512
#define PAGES 256
static u64 pages[PAGES];
static int model[SLOTS]; /* -1 unmapped, else page index */
static unsigned rng = 12345;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }
typedef struct { void* base; void* ab; DWORD ap; unsigned short part; u64 size; DWORD state, protect, type; } bi;
static int check_all(char* base) {
    for (int s = 0; s < SLOTS; s++) {
        bi info; memset(&info, 0, sizeof info);
        VirtualQuery(base + (u64)s * PAGE, &info, sizeof info);
        if (model[s] < 0) {
#ifdef LOOSE
            continue; /* read-ahead may show a page the title has not mapped (documented deviation) */
#endif
            /* Unmapped: reserved, or a hidden page of a view (committed, PAGE_NOACCESS: any access
               faults, as unmapped; xmem hides pages it unmaps inside a view, boot n1). */
            if (info.state != 0x2000 && !(info.state == 0x1000 && (info.protect & 0xff) == 0x01)) {
                put("slot should be unmapped: "); put_int(s); put("\n"); return 0; } }
        else {
            if (info.state != 0x1000) { put("slot should be mapped: "); put_int(s); put("\n"); return 0; }
            if (*(volatile unsigned*)(base + (u64)s * PAGE) != (unsigned)model[s] + 1000) { put("wrong page at slot "); put_int(s); put("\n"); return 0; }
        }
    }
    return 1;
}
void start(void) {
    char* base = XMemVirtualAlloc(0, (u64)SLOTS * PAGE, 0x20402000u, 0x21, 0x04);
    u64 n = PAGES;
    if (!base || !XMemAllocatePhysicalPages(0, &n, pages)) { put("setup failed\n"); finish(1, 0); }
    for (int s = 0; s < SLOTS; s++) model[s] = -1;
    /* Write each page's marker through a temporary mapping at slot 0. */
    for (int p = 0; p < PAGES; p++) { XMemMapPhysicalPages(base, 1, &pages[p]); *(volatile unsigned*)base = 1000 + p; }
    XMemMapPhysicalPages(base, 1, 0);
    int pass = check_all(base);
    void* addrs[64]; u64 nums[64];
    for (int it = 0; it < 3000 && pass; it++) {
        unsigned op = rnd() % 4, start = rnd() % SLOTS, len = 1 + rnd() % 40;
        if (start + len > SLOTS) len = SLOTS - start;
        if (op == 0) { /* scatter map consecutive slots with consecutive pages (tile pattern) */
            unsigned p0 = rnd() % PAGES;
            for (unsigned i = 0; i < len; i++) { addrs[i] = base + (u64)(start + i) * PAGE; int p = (p0 + i) % PAGES; nums[i] = pages[p]; model[start + i] = p; }
            XMemMapPhysicalPagesScatter(addrs, len, nums);
        } else if (op == 1) { /* scatter unmap */
            for (unsigned i = 0; i < len; i++) { addrs[i] = base + (u64)(start + i) * PAGE; nums[i] = 0; model[start + i] = -1; }
            XMemMapPhysicalPagesScatter(addrs, len, nums);
        } else if (op == 2) { /* single maps, adjacent run */
            unsigned p0 = rnd() % PAGES;
            for (unsigned i = 0; i < len; i++) { int p = (p0 + i) % PAGES; XMemMapPhysicalPages(base + (u64)(start + i) * PAGE, 1, &pages[p]); model[start + i] = p; }
        } else { /* scatter with random pages and holes */
            for (unsigned i = 0; i < len; i++) { addrs[i] = base + (u64)(start + i) * PAGE; int p = rnd() % 3 == 0 ? -1 : (int)(rnd() % PAGES); nums[i] = p < 0 ? 0 : pages[p]; model[start + i] = p; }
            XMemMapPhysicalPagesScatter(addrs, len, nums);
        }
        pass = check_all(base);
        if (!pass) { put("failed at iteration "); put_int(it); put(" op "); put_int(op); put(" start "); put_int(start); put(" len "); put_int(len); put("\n"); }
    }
    finish(1, pass);
}
