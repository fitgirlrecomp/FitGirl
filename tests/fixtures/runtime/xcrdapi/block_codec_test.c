/* XCRDAPI.dll requests with a block codec (BCPack) mode, options bits 1..4 (the title's pack
 * chunks with codec values 1..7; boot t2-pages refused 126 of them). No decoder is linked yet
 * (RAI-16), so the production answer is ERROR_NOT_SUPPORTED with nothing written; with
 * XCRDAPI_TEST_BLOCK_CODEC=identity the DLL's test codec copies its input, which checks the path a
 * real decoder will use: physical-page delivery, zlib to an intermediate buffer first, refusal of
 * swizzle modes and of an intermediate size without zlib. Expected: exit 0, "result PASS" in both
 * modes (expected-block-codec-{refused,identity}.txt). Independent C caller, no game inputs. */
#include <stddef.h>
#include <stdint.h>

#include "../tls/common.h"
__declspec(dllimport) HANDLE LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(HANDLE, const char*);
__declspec(dllimport) void Sleep(DWORD);
__declspec(dllimport) uint64_t GetTickCount64(void);
__declspec(dllimport) DWORD GetEnvironmentVariableA(const char*, char*, DWORD);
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
    const void* destination;
    uint64_t page_offset;
    uint32_t destination_size;
    const void* source;
    uint64_t offset;
    uint32_t source_size, intermediate_size;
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
#define ZLIB 1ull
#define MODE(m) ((uint64_t)(m) << 1)
#define SWIZZLE(s) ((uint64_t)(s) << 5)
#define PAGES (1ull << 21)
#define MEMORY (1ull << 22)
#define PAGE (64ull << 10)
#define UNSUPPORTED ((int)0x80070032)
#define INVALID ((int)0x80070057)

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
    char v[16] = {0};
    const int identity = GetEnvironmentVariableA("XCRDAPI_TEST_BLOCK_CODEC", v, sizeof v) == 8;
    Obj *factory = 0, *q = 0, *s = 0;
    HANDLE dll = LoadLibraryW(L"XCRDAPI.dll");
    Factory get = dll ? (Factory)GetProcAddress(dll, "DStorageGetFactory") : 0;
    Desc1 desc = {1 /* memory source */, 128, 2 /* realtime: required for memory sources */, "block codec", 0};
    static uint64_t pages[64];
    uint64_t n = 1;
    unsigned char* base = XMemVirtualAlloc(0, PAGE, 0x20402000u, 0x21, 0x04);
    if (!get || get(&factory_id, &factory) != 0 || !base || !XMemAllocatePhysicalPages(0, &n, pages) ||
        XMemMapPhysicalPages(base, 1, pages) != base ||
        METHOD(factory, 10, CreateQueue)(factory, &desc, &queue_id, &q) ||
        METHOD(factory, 5, CreateStatus)(factory, 1, 0, &status_id, &s))
        finish(0, 0);
    static unsigned char blocks[0x200];
    for (unsigned i = 0; i < sizeof blocks; i++)
        blocks[i] = (unsigned char)(i * 5 + 3);

    /* BCPack mode 1 (BC1) into a physical page at offset 0x100. */
    Request r = {0};
    r.flags = MEMORY | PAGES | MODE(1);
    r.destination = pages;
    r.page_offset = 0x100;
    r.source = blocks;
    r.destination_size = r.source_size = sizeof blocks;
    int hr = batch(q, s, &r);
    int same = 1;
    for (unsigned i = 0; i < sizeof blocks; i++)
        same &= base[0x100 + i] == blocks[i];
    int pass;
    if (identity)
        pass = ok("mode 1 into physical pages: delivered (identity codec)", hr == 0 && same);
    else
        pass = ok("mode 1 refused (no decoder linked), page untouched", hr == UNSUPPORTED && base[0x100] == 0);

    /* zlib in front of mode 7 (BC7): 27 bytes -> 256 intermediate -> 256 out. */
    r.flags = MEMORY | PAGES | ZLIB | MODE(7);
    r.page_offset = 0x400;
    r.source = compressed;
    r.source_size = sizeof compressed;
    r.intermediate_size = 256;
    r.destination_size = 256;
    hr = batch(q, s, &r);
    same = 1;
    for (unsigned i = 0; i < 256; i++)
        same &= base[0x400 + i] == (i % 16);
    if (identity)
        pass &= ok("zlib then mode 7: inflated, decoded, delivered", hr == 0 && same && base[0x500] == 0);
    else
        pass &= ok("zlib then mode 7 refused, page untouched", hr == UNSUPPORTED && base[0x401] == 0);

    /* Refused in both modes: a swizzle mode; an intermediate size without zlib. */
    r.flags = MEMORY | PAGES | MODE(1) | SWIZZLE(3);
    r.source = blocks;
    r.source_size = r.destination_size = sizeof blocks;
    r.intermediate_size = 0;
    r.page_offset = 0x800;
    pass &= ok("swizzle mode refused, nothing written", batch(q, s, &r) == UNSUPPORTED && base[0x800] == 0);
    r.flags = MEMORY | PAGES | MODE(1);
    r.intermediate_size = 64;
    pass &= ok("intermediate size without zlib is invalid", batch(q, s, &r) == INVALID && base[0x800] == 0);
    finish(1, pass);
}
