/* XCRDAPI.dll requests whose destination is a list of xmem physical pages (option bit 21: the
 * title's read planner sets it for destinations in its resource heap, exe+0x144ffd6bc; boot
 * t1-tiling: 630 such requests failed as unsupported). Independent C caller, no game inputs.
 *   - stored bytes from page offset 0xff80, across into the second page, written while the pages
 *     are mapped nowhere, then seen through XMemMapPhysicalPages;
 *   - zlib bytes (built-in decoder) at page offset 0x20;
 *   - a page number that is no allocated page fails with ERROR_INVALID_ADDRESS, nothing written.
 * Expected: exit 0, "result PASS". -DCONTROL_PLAIN (the same requests without bit 21): the bytes
 * never reach the pages (control, exit 1). */
#include <stddef.h>
#include <stdint.h>

#include "../tls/common.h"
__declspec(dllimport) HANDLE LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(HANDLE, const char*);
__declspec(dllimport) void Sleep(DWORD);
__declspec(dllimport) uint64_t GetTickCount64(void);
__declspec(dllimport) void* XMemVirtualAlloc(void*, uint64_t, DWORD, uint64_t, DWORD);
__declspec(dllimport) BOOL XMemAllocatePhysicalPages(uint64_t, uint64_t*, uint64_t*);
__declspec(dllimport) void* XMemMapPhysicalPages(void*, uint64_t, const uint64_t*);
typedef struct {
    void** vt;
} Obj;
typedef struct {
    uint32_t d1;
    uint16_t d2, d3;
    unsigned char d4[8];
} Guid;
static const Guid factory_id = {
    0x62959d11, 0xd45f, 0x4884, {0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae}};
static const Guid queue_id = {
    0xa3f6649a, 0x8c2c, 0x4b3a, {0x8b, 0x6e, 0x10, 0x18, 0x6a, 0x04, 0xb9, 0xbc}};
static const Guid status_id = {
    0xcd66d752, 0x2786, 0x44f7, {0x90, 0x70, 0xe2, 0xa6, 0xfd, 0xad, 0x3f, 0x1b}};
typedef struct {
    uint64_t source;
    uint16_t capacity;
    int8_t priority;
    const char* name;
    uint64_t options;
} Desc1;
typedef struct {
    uint64_t flags;
    const uint64_t* pages;
    uint64_t page_offset;
    uint32_t destination_size;
    const void* source;
    uint64_t offset;
    uint32_t source_size, intermediate;
    uint64_t tag;
    const char* name;
} Request;
_Static_assert(sizeof(Request) == 72 && offsetof(Request, source_size) == 48, "request ABI");
typedef int (*Factory)(const Guid*, Obj**);
typedef int (*CreateQueue)(Obj*, const Desc1*, const Guid*, Obj**);
typedef int (*CreateStatus)(Obj*, unsigned, const char*, const Guid*, Obj**);
typedef void (*Read)(Obj*, const Request*);
typedef void (*Mark)(Obj*, Obj*, unsigned);
typedef void (*Action)(Obj*);
typedef int (*Result)(Obj*, unsigned);
typedef _Bool (*Complete)(Obj*, unsigned);
#define METHOD(obj, slot, type) ((type)(obj)->vt[slot])
#define MEMORY (1ull << 22)
#ifdef CONTROL_PLAIN
#define PAGES 0ull
#else
#define PAGES (1ull << 21)
#endif
#define PAGE (64ull << 10)

static int batch(Obj* q, Obj* s, const Request* r) {
    METHOD(q, 3, Read)(q, r);
    METHOD(q, 4, Mark)(q, s, 0);
    METHOD(q, 6, Action)(q);
    const uint64_t t0 = GetTickCount64();
    while (!METHOD(s, 3, Complete)(s, 0)) {
        if (GetTickCount64() - t0 >= TIMEOUT_MS)
            finish(0, 0);
        Sleep(1);
    }
    return METHOD(s, 4, Result)(s, 0);
}
static int ok(const char* label, int condition) {
    return check(label, !!condition, 1);
}
/* Python zlib.compress(bytes(range(16))*16). */
static const unsigned char compressed[] = {0x78, 0x9c, 0x63, 0x60, 0x64, 0x62, 0x66, 0x61, 0x65,
                                           0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0xe1, 0xe5, 0xe3,
                                           0x67, 0x18, 0x61, 0x7c, 0x00, 0xaf, 0xad, 0x07, 0x81};

void start(void) {
    Obj *factory = 0, *q = 0, *s = 0;
    HANDLE dll = LoadLibraryW(L"XCRDAPI.dll");
    Factory get = dll ? (Factory)GetProcAddress(dll, "DStorageGetFactory") : 0;
    Desc1 desc = {1 /* memory source */, 128, 2 /* realtime: required for memory sources */, "pages fixture", 0};
    /* Page lists in 512-byte buffers: the control writes its bytes over them instead. */
    static uint64_t pages[64], bogus[64];
    uint64_t n = 2;
    unsigned char* base = XMemVirtualAlloc(0, 2 * PAGE, 0x20402000u, 0x21, 0x04);
    if (!get || get(&factory_id, &factory) != 0 || !base || !XMemAllocatePhysicalPages(0, &n, pages) ||
        METHOD(factory, 10, CreateQueue)(factory, &desc, &queue_id, &q) ||
        METHOD(factory, 5, CreateStatus)(factory, 1, 0, &status_id, &s))
        finish(0, 0);
    static unsigned char pattern[0x100];
    for (unsigned i = 0; i < sizeof pattern; i++)
        pattern[i] = (unsigned char)(i ^ 0x5a);

    /* Stored bytes across the page boundary, into pages that are mapped nowhere yet. */
    Request r = {0};
    r.flags = MEMORY | PAGES;
    r.pages = pages;
    r.page_offset = 0xabcd0000ff80ull; /* only the low 16 bits are the offset (the title's movw) */
    r.destination_size = r.source_size = sizeof pattern;
    r.source = pattern;
    uint64_t saved[2] = {pages[0], pages[1]};
    const int hr = batch(q, s, &r);
    int pass = ok("stored bytes into physical pages: request succeeds", hr == 0);
    if (XMemMapPhysicalPages(base, 2, saved) != base)
        finish(0, 0);
    int same = 1;
    for (unsigned i = 0; i < sizeof pattern; i++)
        same &= base[0xff80 + i] == pattern[i];
    pass &= ok("bytes in both pages, from offset 0xff80, before the pages were mapped", same);
    pass &= ok("bytes around them untouched", base[0xff7f] == 0 && base[0x10080] == 0);

    /* zlib (built-in decoder) at page offset 0x20. */
    r.flags = MEMORY | PAGES | 1;
    r.page_offset = 0x20;
    r.source = compressed;
    r.source_size = sizeof compressed;
    r.destination_size = 256;
    pass &= ok("zlib bytes into physical pages: request succeeds", batch(q, s, &r) == 0);
    same = 1;
    for (unsigned i = 0; i < 256; i++)
        same &= base[0x20 + i] == (i % 16);
    pass &= ok("decompressed bytes at page offset 0x20", same && base[0x1f] == 0 && base[0x120] == 0);

    /* A page number that is no allocated page. */
    bogus[0] = saved[1] + 0x100000;
    r.flags = MEMORY | PAGES;
    r.pages = bogus;
    r.page_offset = 0x400;
    r.source = pattern;
    r.destination_size = r.source_size = sizeof pattern;
    pass &= ok("unallocated page number fails with ERROR_INVALID_ADDRESS", batch(q, s, &r) == (int)0x800701E7);
    pass &= ok("page list and mapped pages unchanged",
               bogus[0] == saved[1] + 0x100000 && base[0x400] == 0);
    finish(1, pass);
}
