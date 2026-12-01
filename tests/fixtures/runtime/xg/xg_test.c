/* Test of our xg_xs.dll under Wine (own code, no CRT): the texture address computer's
 * ownership, layout and argument checks. Exit 0 PASS, 1 FAIL.
 *
 * x1-x5: the title's vtable (not COM): slot 0 AddRef, slot 1 Release (every title site releases
 *   through vtable +0x8), slot 2 GetResourceLayout, which must not release (it was our Release:
 *   the lock at exe+0x145121a84 freed the computer and kept an uninitialized layout, boot t11;
 *   Bink got pitch 0, Vulkan's boots c11/c21). x4: the video player's mip records (Vulkan);
 *   x4b: the same computer is not released by the call.
 *   Checks stop at the first mismatch: past it the object may already be freed.
 * x6: multisampled textures are refused (E_INVALIDARG): the linear layout has no sample dimension.
 * x7-x8: GetTexelElementOffsetBytes (method 6, the title's call at exe+0x145151e7d) points at the
 *   bytes CopyIntoSubresource (method 8) put for that texel: a 2D array with mips (RGBA8, mip 1 of
 *   slice 1) and BC1 (4x4 blocks: texel (9, 6) is block (2, 1)); a constant or transposed offset
 *   fails (asymmetric texels, every texel's bytes unique).
 * x9-x11: GetResourceLayout (slot 2) fills the 0x1b40-byte XG_RESOURCE_LAYOUT the title passes
 *   (stack garbage before: the buffer is pre-filled with 0xcd and must come back zeroed outside
 *   the fields, with a canary past its end untouched): RGBA8 array with mips (row pitch, the
 *   array-slice stride, and mip offset + slice * stride + row * pitch = GetTexelElementOffsetBytes
 *   of x7's texel), BC1 (pitch of a 4x4 block row) and a 3D texture (one depth slice).
 * x12: CopyFromSubresource (slot 9) is CopyIntoSubresource's inverse. */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);

typedef struct object { void** vtable; } object;
typedef struct { unsigned dim; unsigned long long align, width; unsigned height; unsigned short depth, mips;
                 unsigned format, count, quality, layout, flags; } res_desc;
typedef int (*create_fn)(const res_desc*, object**);
typedef unsigned (*ref_fn)(object*);
typedef unsigned long long (*texel_fn)(object*, unsigned, unsigned, unsigned long long, unsigned, unsigned, unsigned,
                                       unsigned long long);
typedef int (*copy_fn)(object*, void*, unsigned, unsigned, const void*, unsigned, unsigned);
typedef int (*layout_fn)(object*, void*);
typedef int (*copy_from_fn)(object*, void*, unsigned, unsigned, unsigned, const void*, unsigned, unsigned);
static unsigned char g_memory[1 << 16];
static unsigned char g_src[64 * 64 * 4];

/* XG_RESOURCE_LAYOUT (0x1b40 bytes): header 0x18, plane[4] of 0x6c8 (header 0x38, mip[15] of 0x70). */
#define LAYOUT_BYTES 0x1b40
static unsigned char g_layout[LAYOUT_BYTES + 64];
static unsigned long long u64_at(unsigned off) {
    unsigned long long v = 0;
    for (int k = 7; k >= 0; k--) v = (v << 8) | g_layout[off + k];
    return v;
}
static unsigned u32_at(unsigned off) { return (unsigned)u64_at(off) & 0xffffffffu; }
#define PLANE0 0x18
#define MIP(m, field) (PLANE0 + 0x38 + (m) * 0x70 + (field)) /* 0 size, 8 offset, 0x10 slice 2D, 0x1c pitch */

/* Calls GetResourceLayout into a buffer full of 0xcd; 1 when the call succeeded, the canary past
   the layout is intact and the bytes the layer does not describe (planes 1..3) are zero. */
static int get_layout(object* t) {
    for (unsigned i = 0; i < sizeof g_layout; i++) g_layout[i] = 0xcd;
    if (((layout_fn)t->vtable[2])(t, g_layout) != 0) return 0;
    for (unsigned i = LAYOUT_BYTES; i < sizeof g_layout; i++)
        if (g_layout[i] != 0xcd) return 0;
    for (unsigned i = PLANE0 + 0x6c8; i < PLANE0 + 4 * 0x6c8; i++)
        if (g_layout[i] != 0) return 0;
    return 1;
}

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
    if (pass) pass &= check("x4b GetResourceLayout (slot 2) succeeds and does not release", get_layout(c), 1);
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

    /* x9: the same texture's layout. Linear: mip 0 256-byte rows x 64 (16384), mip 1 128 x 32
       (4096) at 16384; slice 1 at 20480 (512-aligned); 40960 bytes in all. */
    good = good && get_layout(t) && u64_at(0) == 40960 && u32_at(0x10) == 2 && u32_at(0x14) == 1 &&
           u64_at(PLANE0 + 0x10) == 20480 && u32_at(MIP(0, 0x1c)) == 256 && u64_at(MIP(0, 0)) == 16384 &&
           u64_at(MIP(1, 8)) == 16384 && u32_at(MIP(1, 0x1c)) == 128 && u32_at(MIP(1, 0x18)) == 32 &&
           u64_at(MIP(1, 0)) == 4096 && u64_at(MIP(1, 0x10)) == 4096 && u64_at(MIP(2, 0)) == 0 &&
           u64_at(MIP(1, 8)) + 1 * u64_at(PLANE0 + 0x10) + 9 * u32_at(MIP(1, 0x1c)) + 5 * 4 == o;
    pass &= check("x9 GetResourceLayout of the RGBA8 array: pitches, slice stride, texel of x7", good, 1);

    /* x12: CopyFromSubresource (slot 9, the title's readback object exe+0x140979e30: dst, plane 0,
       subresource, 0, memory, row pitch, slice pitch) gives back x7's rows of subresource 3 at a
       wider pitch (160 bytes) and leaves the row padding alone; a non-zero fifth argument is
       refused. */
    {
        static unsigned char back[32 * 160];
        for (unsigned i = 0; i < sizeof back; i++) back[i] = 0xee;
        int same = t && ((copy_from_fn)t->vtable[9])(t, back, 0, 3, 0, g_memory, 160, 0) == 0;
        for (unsigned y = 0; same && y < 32; y++)
            for (unsigned i = 0; same && i < 160; i++)
                same = back[y * 160 + i] == (i < 128 ? g_src[y * 128 + i] : 0xee);
        pass &= check("x12 CopyFromSubresource returns subresource 3's rows at the caller's pitch", same, 1);
        pass &= check("x12 a non-zero fifth argument is refused",
                      t && ((copy_from_fn)t->vtable[9])(t, back, 0, 3, 1, g_memory, 160, 0) == (int)0x80070057, 1);
    }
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

    /* x10: BC1 64x64: rows of 16 blocks x 8 bytes = 128, pitch in pixels 64, 16 block rows. */
    good = good && get_layout(t) && u32_at(MIP(0, 0x1c)) == 128 && u32_at(MIP(0, 0x18)) == 64 &&
           u64_at(MIP(0, 0)) == 2048 && u64_at(0) == 2048 && u32_at(0x10) == 1 &&
           u64_at(MIP(0, 8)) + 1 * u32_at(MIP(0, 0x1c)) + 2 * 8 == o;
    pass &= check("x10 GetResourceLayout of BC1: block-row pitch, texel of x8", good, 1);
    if (t) ((ref_fn)t->vtable[1])(t);

    /* x11: 3D R32_FLOAT 16x8x4, 1 mip: rows of 64 bytes, a depth slice 512, the mip 2048. */
    res_desc v = {4, 0, 16, 8, 4, 1, 41, 1, 0, 0, 0};
    t = 0;
    good = create(&v, &t) == 0 && t != 0 && get_layout(t) && u32_at(MIP(0, 0x1c)) == 64 &&
           u64_at(MIP(0, 0x10)) == 512 && u64_at(MIP(0, 0)) == 2048 && u64_at(0) == 2048 &&
           u32_at(0x1b38) == 4;
    pass &= check("x11 GetResourceLayout of a 3D texture: depth slice and mip sizes", good, 1);
    if (t) ((ref_fn)t->vtable[1])(t);
    finish(1, pass);
}
