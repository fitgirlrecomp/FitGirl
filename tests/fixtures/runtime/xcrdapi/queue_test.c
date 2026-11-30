/* Independent C caller of the public DirectStorage layouts, no game inputs. */
#include <stddef.h>
#include <stdint.h>

#include "../tls/common.h"
__declspec(dllimport) HANDLE LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(HANDLE, const char*);
__declspec(dllimport) HANDLE CreateFileW(const unsigned short*, DWORD, DWORD, void*, DWORD, DWORD,
                                         HANDLE);
__declspec(dllimport) void Sleep(DWORD);
__declspec(dllimport) void* VirtualAlloc(void*, unsigned long long, DWORD, DWORD);
__declspec(dllimport) uint64_t GetTickCount64(void);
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
/* The queue IID the title passes to CreateQueue1 (exe 0x1462fc7f8); regression for
   boot2-20261128T015612Z-dbgout1 (E_NOINTERFACE, then the title's int3). */
static const Guid title_queue_id = {
    0x3c02cb0c, 0xc050, 0x4195, {0x99, 0xa1, 0xa1, 0xce, 0x94, 0xba, 0x33, 0xc5}};
static const Guid status_id = {
    0xcd66d752, 0x2786, 0x44f7, {0x90, 0x70, 0xe2, 0xa6, 0xfd, 0xad, 0x3f, 0x1b}};
static const Guid file_id = {
    0x43704f9f, 0x27c6, 0x4a9f, {0x88, 0x15, 0xd1, 0x65, 0x27, 0x89, 0x4d, 0xf4}};

typedef struct {
    uint64_t source;
    uint16_t capacity;
    int8_t priority;
    const char* name;
    uint64_t options;
} Desc1;
typedef struct {
    uint64_t flags;
    union {
        void* destination;
        struct {
            void* pages;
            uint16_t page_offset;
        } physical;
    };
    uint32_t destination_size;
    union {
        struct {
            Obj* file;
            uint64_t offset;
        };
        const void* source;
    };
    uint32_t source_size, intermediate;
    uint64_t tag;
    const char* name;
} Request;
_Static_assert(sizeof(Request) == 72 && offsetof(Request, source_size) == 48, "request ABI");
typedef int (*Staging)(Obj*, unsigned);
typedef int (*Factory)(const Guid*, Obj**);
typedef int (*CreateQueue)(Obj*, const Desc1*, const Guid*, Obj**);
typedef int (*CreateStatus)(Obj*, unsigned, const char*, const Guid*, Obj**);
typedef int (*Open)(Obj*, const unsigned short*, const Guid*, Obj**);
typedef void (*Read)(Obj*, const Request*);
typedef void (*Mark)(Obj*, Obj*, unsigned);
typedef void (*Action)(Obj*);
typedef void (*Cancel)(Obj*, uint64_t, uint64_t);
typedef unsigned (*Release)(Obj*);
typedef int (*Result)(Obj*, unsigned);
typedef _Bool (*Complete)(Obj*, unsigned);
#define METHOD(obj, slot, type) ((type)(obj)->vt[slot])
#define MEMORY (1ull << 22)
#define PENDING ((int)0x8000000a)
#define INVALID ((int)0x80070057)
#define UNSUPPORTED ((int)0x80070032)
static void read_request(Obj* q, Request* r) {
    METHOD(q, 3, Read)(q, r);
}
static void mark(Obj* q, Obj* s, unsigned i) {
    METHOD(q, 4, Mark)(q, s, i);
}
static void submit(Obj* q) {
    METHOD(q, 6, Action)(q);
}
static unsigned release(Obj* obj) {
    return METHOD(obj, 2, Release)(obj);
}
static int wait_result(Obj* s, unsigned i) {
    uint64_t start = GetTickCount64();
    while (!METHOD(s, 3, Complete)(s, i)) {
        if (GetTickCount64() - start >= TIMEOUT_MS)
            finish(0, 0);
        Sleep(1);
    }
    return METHOD(s, 4, Result)(s, i);
}
static int batch(Obj* q, Obj* s, Request* r) {
    read_request(q, r);
    mark(q, s, 0);
    submit(q);
    return wait_result(s, 0);
}
static int all(const unsigned char* data, unsigned n, unsigned char value) {
    for (unsigned i = 0; i < n; i++)
        if (data[i] != value)
            return 0;
    return 1;
}
static int ok(const char* label, int condition) {
    return check(label, !!condition, 1);
}

/* Python zlib.compress(bytes(range(16))*16). */
static const unsigned char compressed[] = {0x78, 0x9c, 0x63, 0x60, 0x64, 0x62, 0x66, 0x61, 0x65,
                                           0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0xe1, 0xe5, 0xe3,
                                           0x67, 0x18, 0x61, 0x7c, 0x00, 0xaf, 0xad, 0x07, 0x81};
static const unsigned short path[] = L"storage-synthetic.bin";

typedef struct {
    Obj* q;
    Obj* s;
    HANDLE started;
} Producer;
static DWORD producer(void* arg) {
    Producer* p = arg;
    SetEvent(p->started);
    mark(p->q, p->s, 1);
    return 0;
}

void start(void) {
    Obj *factory = 0, *q = 0, *s = 0, *file = 0;
    HANDLE dll = LoadLibraryW(L"XCRDAPI.dll");
    Factory get = dll ? (Factory)GetProcAddress(dll, "DStorageGetFactory") : 0;
    if (!get || get(&factory_id, &factory) != 0)
        finish(0, 0);
    Desc1 desc = {0, 128, 0, "fixture", 0};
    CreateQueue create = METHOD(factory, 10, CreateQueue);
    Obj* bad = (Obj*)1;
    int pass = ok("unknown queue IID cleared",
                  create(factory, &desc, &file_id, &bad) == (int)0x80004002 && !bad);
    desc.capacity = 2;
    pass &=
        ok("invalid queue capacity", create(factory, &desc, &queue_id, &bad) == INVALID && !bad);
    desc.capacity = 128;
    {
        typedef int (*Query)(Obj*, const Guid*, Obj**);
        Obj *t = 0, *other = 0;
        desc.options = 1; /* the title's descriptor: options 1 */
        const int made = create(factory, &desc, &title_queue_id, &t) == 0 && t;
        pass &= ok("title queue IID accepted by CreateQueue1", made);
        if (made) {
            pass &= ok("title queue answers the emulation queue IID",
                       METHOD(t, 0, Query)(t, &queue_id, &other) == 0 && other == t);
            pass &= ok("queried queue reference counted", release(t) == 1 && release(other) == 0);
        }
        desc.options = 0;
    }
    if (create(factory, &desc, &queue_id, &q) ||
        METHOD(factory, 5, CreateStatus)(factory, 2, 0, &status_id, &s))
        finish(0, 0);
    HANDLE h = CreateFileW(path, 0x40000000, 0, 0, 2, 0x80, 0);
    DWORD bytes = 0;
    if (h == (HANDLE)-1 || !WriteFile(h, compressed, sizeof compressed, &bytes, 0) ||
        bytes != sizeof compressed || !CloseHandle(h))
        finish(0, 0);
    if (METHOD(factory, 4, Open)(factory, path, &file_id, &file))
        finish(0, 0);
    unsigned char dst[258];
    memset(dst, 0xa5, sizeof dst);
    Request r = {0};
    r.destination = dst + 1;
    r.destination_size = r.source_size = 4;
    r.file = file;
    r.offset = 1;
    read_request(q, &r);
    r.offset = 0x100000001ull;
    mark(q, s, 0);
    pass &= ok("pending before submit with destination untouched",
               METHOD(s, 4, Result)(s, 0) == PENDING && !METHOD(s, 3, Complete)(s, 0) &&
                   all(dst, sizeof dst, 0xa5));
    submit(q);
    pass &= ok("descriptor snapshot and exact unaligned read",
               wait_result(s, 0) == 0 && dst[0] == 0xa5 && dst[1] == compressed[1] &&
                   dst[2] == compressed[2] && dst[3] == compressed[3] && dst[4] == compressed[4] &&
                   dst[5] == 0xa5);
    pass &= ok("64-bit offset beyond EOF", batch(q, s, &r) == (int)0x80070026);
    r.offset = sizeof compressed - 2;
    read_request(q, &r);
    r.destination_size = 1; // later failure in the same batch
    read_request(q, &r);
    mark(q, s, 0);
    submit(q);
    pass &= ok("short read is first error; guards intact",
               wait_result(s, 0) == (int)0x80070026 && dst[0] == 0xa5 && dst[5] == 0xa5);
    memset(dst, 0xa5, sizeof dst);
    pass &= ok("size mismatch leaves destination unchanged",
               batch(q, s, &r) == INVALID && all(dst, sizeof dst, 0xa5));
    r.flags = 2;
    r.destination_size = 4;
    pass &= ok("unsupported BCPack reported",
               batch(q, s, &r) == UNSUPPORTED && all(dst, sizeof dst, 0xa5));
    r.flags = 0;
    r.offset = 1;
    r.destination_size = r.source_size = 4;
    read_request(q, &r);
    mark(q, s, 0);
    submit(q);
    METHOD(file, 3, Action)(file);
    pass &= ok("explicit close drains submitted reads",
               dst[1] == compressed[1] && wait_result(s, 0) == 0);
    pass &= ok("closed file request reports invalid handle", batch(q, s, &r) == (int)0x80070006);
    release(file);
    if (METHOD(factory, 4, Open)(factory, path, &file_id, &file))
        finish(0, 0);
    memset(dst, 0xa5, sizeof dst);
    r.file = file;
    r.offset = 0;
    r.tag = 0x12;
    read_request(q, &r);
    METHOD(q, 7, Cancel)(q, 0xf0, 0x10);
    r.offset = 4;
    r.destination = dst + 5;
    r.tag = 0x22;
    read_request(q, &r);
    mark(q, s, 0);
    release(file); // queue owns both outstanding reads
    submit(q);
    pass &= ok("tag cancellation preserves other read and retains file",
               wait_result(s, 0) == 0 && all(dst, 5, 0xa5) && dst[5] == compressed[4] &&
                   dst[8] == compressed[7] && dst[9] == 0xa5);
#ifdef WITH_ZLIB
    if (METHOD(factory, 4, Open)(factory, path, &file_id, &file))
        finish(0, 0);
    r = (Request){0};
    r.flags = 1;
    r.file = file;
    r.source_size = sizeof compressed;
    r.destination = dst + 1;
    r.destination_size = 256;
    int good = batch(q, s, &r) == 0;
    for (unsigned i = 0; i < 256; i++)
        good &= dst[1 + i] == (i % 16);
    pass &=
        ok("file zlib reference bytes and canaries", good && dst[0] == 0xa5 && dst[257] == 0xa5);
    release(file);
#endif
    release(q);
    pass &= ok("zero staging excludes file queues",
               METHOD(factory, 8, Staging)(factory, 0) == 0 &&
                   create(factory, &desc, &queue_id, &bad) == INVALID && !bad);
    desc.source = 1;
    desc.priority = 2;
    if (create(factory, &desc, &queue_id, &q))
        finish(0, 0);
    unsigned char src = 42;
    r = (Request){0};
    r.flags = MEMORY;
    r.source = &src;
    r.destination = dst + 1;
    r.destination_size = r.source_size = 1;
    for (unsigned i = 0; i < 62; i++)
        read_request(q, &r);
    mark(q, s, 0);
    pass &= ok("63 entries below automatic submission threshold",
               METHOD(s, 4, Result)(s, 0) == PENDING);
    mark(q, s, 1);
    pass &= ok("64th entry automatically submits both markers",
               wait_result(s, 1) == 0 && wait_result(s, 0) == 0 && dst[1] == 42);
    {
        /* A destination that is reserved but not committed (the title evicted its pages): the
           request fails with ERROR_INVALID_ADDRESS; the worker does not fault. */
        unsigned char* reserved = VirtualAlloc(0, 0x10000, 0x2000 /* MEM_RESERVE */, 0x04);
        Request u = r;
        u.destination = reserved + 0x100;
        pass &= ok("unmapped destination fails the request, no fault",
                   reserved != 0 && batch(q, s, &u) == (int)0x800701E7);
        pass &= ok("queue still works after it", batch(q, s, &r) == 0 && dst[1] == 42);
    }
#ifdef WITH_ZLIB
    memset(dst, 0xa5, sizeof dst);
    r.flags |= 1;
    r.source = compressed;
    r.source_size = sizeof compressed - 1;
    r.destination_size = 256;
    pass &= ok("truncated zlib fails before publishing output",
               batch(q, s, &r) == (int)0x8007000d && all(dst, sizeof dst, 0xa5));
    unsigned char malformed[sizeof compressed + 1];
    for (unsigned i = 0; i < sizeof compressed; i++)
        malformed[i] = compressed[i];
    r.source = malformed;
    r.source_size++;
    malformed[sizeof compressed - 1] ^= 1;
    pass &=
        ok("bad zlib checksum", batch(q, s, &r) == (int)0x8007000d && all(dst, sizeof dst, 0xa5));
    malformed[sizeof compressed - 1] ^= 1;
    malformed[sizeof compressed] = 42;
    r.source_size++;
    pass &=
        ok("trailing zlib data", batch(q, s, &r) == (int)0x8007000d && all(dst, sizeof dst, 0xa5));
    r.source = compressed;
    r.source_size = sizeof compressed;
    r.destination_size = 255;
    pass &= ok("zlib output too large",
               batch(q, s, &r) == (int)0x8007000d && all(dst, sizeof dst, 0xa5));
    r.destination_size = 257;
    pass &= ok("zlib output too short",
               batch(q, s, &r) == (int)0x8007000d && all(dst, sizeof dst, 0xa5));
#endif
    release(q);
    desc.options = 1;
    if (create(factory, &desc, &queue_id, &q))
        finish(0, 0);
    r = (Request){0};
    r.flags = MEMORY;
    r.source = &src;
    r.destination = dst + 1;
    r.destination_size = r.source_size = 1;
    for (unsigned i = 0; i < 127; i++)
        read_request(q, &r);
    Producer p = {q, s, event()};
    HANDLE t = CreateThread(0, 0, producer, &p, 0, 0);
    if (!t || WaitForSingleObject(p.started, TIMEOUT_MS) != 0)
        finish(0, 0);
    pass &= ok("full queue holds producer", WaitForSingleObject(t, 50) == 258);
    submit(q);
    if (!join(t))
        finish(0, 0);
    submit(q);
    pass &= ok("submit wakes producer and marker completes", wait_result(s, 1) == 0);
    CloseHandle(p.started);
    mark(q, s, 0);
    METHOD(q, 8, Action)(q);
    pass &= ok("close resolves unsubmitted marker", wait_result(s, 0) == (int)0x80004004);
    pass &= ok("all queued status references released", release(q) == 0 && release(s) == 0);
    finish(1, pass);
}
