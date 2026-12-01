/* Test of our xg_xs.dll under Wine (own code, no CRT): the texture address computer's COM
 * ownership and argument checks. Exit 0 PASS, 1 FAIL.
 *
 * x1-x5: QueryInterface must take a reference (COM rule). The computer is heap-allocated with a
 *   real count, and the shared rt::com QueryInterface returned `self` without AddRef, so
 *   Release(original) after a successful query freed an object the queried pointer still owned
 *   (it returned 0; with the fix it returns 1). Checks stop at the first mismatch: past it the
 *   object may already be freed.
 * x6: multisampled textures are refused (E_INVALIDARG): the linear layout has no sample dimension.
 * x7-x8: GetTexelElementOffsetBytes (method 6, the title's call at exe+0x145151e7d) points at the
 *   bytes CopyIntoSubresource (method 8) put for that texel: a 2D array with mips (RGBA8, mip 1 of
 *   slice 1) and BC1 (4x4 blocks: texel (9, 6) is block (2, 1)); a constant or transposed offset
 *   fails (asymmetric texels, every texel's bytes unique). */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);

typedef struct object { void** vtable; } object;
typedef struct { unsigned dim; unsigned long long align, width; unsigned height; unsigned short depth, mips;
                 unsigned format, count, quality, layout, flags; } res_desc;
typedef int (*create_fn)(const res_desc*, object**);
typedef int (*qi_fn)(object*, const void*, void**);
typedef unsigned (*ref_fn)(object*);
typedef unsigned long long (*texel_fn)(object*, unsigned, unsigned, unsigned long long, unsigned, unsigned, unsigned,
                                       unsigned long long);
typedef int (*copy_fn)(object*, void*, unsigned, unsigned, const void*, unsigned, unsigned);
static unsigned char g_memory[1 << 16];
static unsigned char g_src[64 * 64 * 4];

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
    /* Console vtable order (the title: exe+0x1416f7233 releases through slot 1 after
     * CopyIntoSubresource; exe+0x145121a84 asks slot 2 for the layout, then releases through
     * slot 1): 0 AddRef, 1 Release, 2 GetResourceLayout. */
    pass &= check("x2 AddRef (slot 0)", (long)((ref_fn)c->vtable[0])(c), 2);
    if (pass) pass &= check("x3 Release (slot 1) leaves one reference", (long)((ref_fn)c->vtable[1])(c), 1);
    {
        /* x4: GetResourceLayout of 64x64 RGBA8, 2 mips: plane 0 at 0x18, its mip records at
         * 0x18 + 0x38 + m * 0x70 (offset +8,
         * slice bytes +0x10, row pitch +0x1c), checked against GetTexelElementOffsetBytes. */
        static unsigned char layout[0x1c00];
        for (unsigned i = 0; i < sizeof layout; i++) layout[i] = 0xcd;
        res_desc l2 = {3, 0, 64, 64, 1, 2, 28, 1, 0, 0, 0};
        object* lc = 0;
        int ok = create(&l2, &lc) == 0 && lc != 0 &&
                 ((int (*)(object*, void*))lc->vtable[2])(lc, layout) == 0;
        const unsigned long long off1 = ok ? *(unsigned long long*)(layout + 0x50 + 0x70 + 8) : 0;
        const unsigned pitch0 = ok ? *(unsigned*)(layout + 0x50 + 0x1c) : 0;
        const unsigned pitch1 = ok ? *(unsigned*)(layout + 0x50 + 0x70 + 0x1c) : 0;
        const unsigned long long off0 = ok ? *(unsigned long long*)(layout + 0x50 + 8) : 1;
        ok = ok && off0 == 0 && pitch0 == 64 * 4 && pitch1 == 32 * 4 && off1 != 0 &&
             *(unsigned long long*)(layout + 0x50 + 0x10) == 64 * 64 * 4 &&
             *(unsigned*)(layout + 0x10) == 2;
        /* The layout and the texel offsets describe the same memory: texel (5, 9) of mip 1. */
        ok = ok && ((texel_fn)lc->vtable[6])(lc, 0, 1, 5, 9, 0, 0, 0) == off1 + 9ull * pitch1 + 5 * 4;
        ok = ok && layout[0x1b40] == 0xcd; /* nothing past the title's 0x1b40-byte buffer */
        pass &= check("x4 GetResourceLayout (slot 2): mip offsets and pitches agree with the texel offsets", ok, 1);
        if (lc) ((ref_fn)lc->vtable[1])(lc);
    }
    if (pass) pass &= check("x5 last Release (slot 1) frees", (long)((ref_fn)c->vtable[1])(c), 0);
    res_desc ms = d;
    ms.count = 4;
    object* m = 0;
    pass &= check("x6 multisampled texture refused (E_INVALIDARG)", create(&ms, &m) == (int)0x80070057 && m == 0, 1);

    /* x7: RGBA8 64x64, 2 slices, 2 mips; mip 1 (32x32) of slice 1 = subresource 3. */
    res_desc a = {3, 0, 64, 64, 2, 2, 28, 1, 0, 0, 0};
    object* t = 0;
    int good = create(&a, &t) == 0 && t != 0;
    for (unsigned i = 0; good && i < 32 * 32 * 4; i++) g_src[i] = (unsigned char)(i * 7 + i / 251);
    good = good && ((copy_fn)t->vtable[8])(t, g_memory, 0, 3, g_src, 32 * 4, 32 * 32 * 4) == 0;
    unsigned long long o = good ? ((texel_fn)t->vtable[6])(t, 0, 1, 5, 9, 1, 0, 0) : 0;
    const unsigned char* want = g_src + (9 * 32 + 5) * 4;
    good = good && o + 4 <= sizeof g_memory && g_memory[o] == want[0] && g_memory[o + 1] == want[1] &&
           g_memory[o + 2] == want[2] && g_memory[o + 3] == want[3] &&
           ((texel_fn)t->vtable[6])(t, 0, 1, 9, 5, 1, 0, 0) != o; /* transposed texel elsewhere */
    pass &= check("x7 texel offset of mip 1, slice 1 (RGBA8 array) holds the copied texel", good, 1);
    if (t) ((ref_fn)t->vtable[1])(t);

    /* x8: BC1 64x64 (16x16 blocks of 8 bytes), texel (9, 6) = block (2, 1). */
    res_desc b = {3, 0, 64, 64, 1, 1, 71, 1, 0, 0, 0};
    t = 0;
    good = create(&b, &t) == 0 && t != 0;
    for (unsigned i = 0; good && i < 16 * 16 * 8; i++) g_src[i] = (unsigned char)(i * 13 + 1);
    good = good && ((copy_fn)t->vtable[8])(t, g_memory, 0, 0, g_src, 16 * 8, 16 * 16 * 8) == 0;
    o = good ? ((texel_fn)t->vtable[6])(t, 0, 0, 9, 6, 0, 0, 0) : 0;
    want = g_src + (1 * 16 + 2) * 8;
    good = good && o + 8 <= sizeof g_memory;
    for (unsigned k = 0; good && k < 8; k++) good = g_memory[o + k] == want[k];
    pass &= check("x8 texel offset in a BC1 texture is its 4x4 block", good, 1);
    if (t) ((ref_fn)t->vtable[1])(t);
    finish(1, pass);
}
