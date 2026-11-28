/* Test of our xg_xs.dll under Wine (own code, no CRT): the texture address computer's COM
 * ownership and argument checks. Exit 0 PASS, 1 FAIL.
 *
 * x1-x5: QueryInterface must take a reference (COM rule). The computer is heap-allocated with a
 *   real count, and the shared rt::com QueryInterface returned `self` without AddRef, so
 *   Release(original) after a successful query freed an object the queried pointer still owned
 *   (it returned 0; with the fix it returns 1). Checks stop at the first mismatch: past it the
 *   object may already be freed.
 * x6: multisampled textures are refused (E_INVALIDARG): the linear layout has no sample dimension. */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);

typedef struct object { void** vtable; } object;
typedef struct { unsigned dim; unsigned long long align, width; unsigned height; unsigned short depth, mips;
                 unsigned format, count, quality, layout, flags; } res_desc;
typedef int (*create_fn)(const res_desc*, object**);
typedef int (*qi_fn)(object*, const void*, void**);
typedef unsigned (*ref_fn)(object*);

static const unsigned char iunknown[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};

void start(void) {
    static const unsigned short name[] = {'x', 'g', '_', 'x', 's', '.', 'd', 'l', 'l', 0};
    void* dll = LoadLibraryW(name);
    create_fn create = dll ? (create_fn)GetProcAddress(dll, "XGCreateTextureComputer") : 0;
    if (!create) { put("xg_xs.dll or XGCreateTextureComputer missing\n"); finish(0, 0); }
    res_desc d = {3, 0, 64, 64, 1, 1, 28, 1, 0, 0, 0}; /* 2D 64x64 R8G8B8A8_UNORM */
    object* c = 0;
    int pass = check("x1 computer created", create(&d, &c) == 0 && c != 0, 1);
    if (!pass) finish(1, 0);
    object* q = 0;
    pass &= check("x2 QueryInterface(IUnknown) -> same object", ((qi_fn)c->vtable[0])(c, iunknown, (void**)&q) == 0 && q == c, 1);
    if (pass) pass &= check("x3 Release(original) leaves the queried reference", (long)((ref_fn)c->vtable[2])(c), 1);
    if (pass) pass &= check("x4 AddRef(queried)", (long)((ref_fn)q->vtable[1])(q), 2);
    if (pass) {
        ((ref_fn)q->vtable[2])(q);
        pass &= check("x5 last Release frees", (long)((ref_fn)q->vtable[2])(q), 0);
    }
    res_desc ms = d;
    ms.count = 4;
    object* m = 0;
    pass &= check("x6 multisampled texture refused (E_INVALIDARG)", create(&ms, &m) == (int)0x80070057 && m == 0, 1);
    finish(1, pass);
}
